// =====================================================================
//  ROOFTOP TANK MONITOR  -  firmware v1.1
//  ESP32-C3 SuperMini, 2x AJ-SR04M, DS18B20, 18650 + TP4056 + solar
//
//  NO passwords in this file. On first start (or when you press BOOT within
//  4 seconds after switching ON / pressing RST) the box opens a WiFi hotspot
//  "TankMonitor-Setup".
//  Join it from your phone and enter: home WiFi + ThingSpeak Write key.
//
//  Each wake-up: measure both tanks (7 pings, median), temperature,
//  battery -> send to ThingSpeak (fields 1-5 + health "status") ->
//  read the interval you chose on the landing page -> deep sleep.
//
//  Blue LED after each send:  3 slow = OK | 10 fast = WiFi failed |
//                             5 = ThingSpeak failed | 2 long = setup hotspot open
// =====================================================================
#include <WiFi.h>
#include <WiFiManager.h>        // library "WiFiManager" by tzapu
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <HTTPUpdate.h>
#include <Preferences.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include "driver/gpio.h"
#include "esp_sleep.h"

#define FW_VERSION "1.1"

// ---- Fixed project settings ----
const char* DATA_CHANNEL_ID   = "3625390";   // Tank Monitor
const char* TIMING_CHANNEL_ID = "3625391";   // Tank Monitor Timing (read only)
const uint32_t DEFAULT_INTERVAL_S = 600;     // 10 min until the page sets one
const uint32_t FAST_INTERVAL_S    = 30;      // while a tank is filling
const uint32_t MIN_INTERVAL_S     = 20;      // ThingSpeak free limit is 15 s
const float    FILL_RISE_CM       = 2.0f;    // level rose this much -> filling
const uint32_t OTA_EVERY_WAKES    = 36;      // check for updates every ~36 wakes

// ---- Pin plan (same as the board) ----
const int PIN_BAT = 3, PIN_DS = 4, PIN_SW_L = 0, PIN_SW_R = 1;
const int PIN_TRIG_L = 5, PIN_ECHO_L = 6, PIN_TRIG_R = 7, PIN_ECHO_R = 10;
const int PIN_LED = 8;    // LOW = on
const int PIN_BOOT = 9;   // BOOT button (LOW when pressed)

// ---- Kept in RTC memory across deep sleep ----
RTC_DATA_ATTR uint32_t wakeCount = 0;
RTC_DATA_ATTR uint8_t  wifiFails = 0;
RTC_DATA_ATTR bool     portalJustRan = false;   // true right after the setup hotspot closed
RTC_DATA_ATTR float    lastL = -1, lastR = -1;
RTC_DATA_ATTR uint8_t  fastLeft = 0;          // fast readings left
RTC_DATA_ATTR uint32_t lastInterval = DEFAULT_INTERVAL_S;

Preferences prefs;
OneWire oneWire(PIN_DS);
DallasTemperature probe(&oneWire);

void led(int times, int onMs, int offMs) {
  for (int i = 0; i < times; i++) { digitalWrite(PIN_LED, LOW); delay(onMs); digitalWrite(PIN_LED, HIGH); delay(offMs); }
}

float readLineVolts() {
  uint32_t s = 0;
  for (int i = 0; i < 16; i++) { s += analogReadMilliVolts(PIN_BAT); delay(2); }
  return (s / 16.0f) * 2.0f / 1000.0f;
}

float readTempC() {
  probe.begin();
  for (int tries = 0; tries < 3; tries++) {
    probe.requestTemperatures();
    float t = probe.getTempCByIndex(0);
    if (t != DEVICE_DISCONNECTED_C && t != 85.0f && t > -40 && t < 80) return t;
    delay(200);
  }
  return NAN;
}

// 7 pings, keep the median. good = valid pings out of 7. Returns -1 if < 3 good.
float measure(int swPin, int trigPin, int echoPin, float tempC, int &good) {
  float speed_cm_us = (331.3f + 0.606f * tempC) / 10000.0f;
  pinMode(trigPin, OUTPUT); digitalWrite(trigPin, LOW);
  digitalWrite(swPin, HIGH);  delay(400);
  float v[7]; good = 0;
  for (int i = 0; i < 7; i++) {
    digitalWrite(trigPin, HIGH); delayMicroseconds(20); digitalWrite(trigPin, LOW);
    unsigned long us = pulseIn(echoPin, HIGH, 30000UL);
    float d = us * speed_cm_us / 2.0f;
    if (us > 0 && d >= 20.0f && d <= 450.0f) v[good++] = d;
    delay(70);
  }
  digitalWrite(swPin, LOW);
  pinMode(trigPin, INPUT);
  if (good < 3) return -1;
  for (int i = 0; i < good; i++) for (int j = i + 1; j < good; j++) if (v[j] < v[i]) { float t = v[i]; v[i] = v[j]; v[j] = t; }
  return v[good / 2];
}

void sleepFor(uint32_t seconds) {
  digitalWrite(PIN_SW_L, LOW); digitalWrite(PIN_SW_R, LOW);
  gpio_hold_en((gpio_num_t)PIN_SW_L);
  gpio_hold_en((gpio_num_t)PIN_SW_R);
  gpio_deep_sleep_hold_en();
  WiFi.disconnect(true); WiFi.mode(WIFI_OFF);
  Serial.printf("Sleeping %lu s\n", (unsigned long)seconds); Serial.flush();
  esp_sleep_enable_timer_wakeup((uint64_t)seconds * 1000000ULL);
  esp_deep_sleep_start();
}

// ---- Setup hotspot (phone) ----
void runSetupPortal() {
  Serial.println("Opening setup hotspot: TankMonitor-Setup");
  String key = prefs.getString("tskey", "");
  String ota = prefs.getString("ota", "");
  WiFiManager wm;
  WiFiManagerParameter pKey("tskey", "ThingSpeak Write API Key (channel Tank Monitor 3625390)", key.c_str(), 17);
  WiFiManagerParameter pOta("ota", "Update folder URL (optional, leave empty)", ota.c_str(), 120);
  wm.addParameter(&pKey);
  wm.addParameter(&pOta);
  wm.setTitle("Tank Monitor setup");
  wm.setConfigPortalTimeout(300);          // 5 minutes, then sleep to save battery
  wm.setConnectTimeout(20);
  wm.setBreakAfterConfig(true);            // leave the portal after Save, even if the test-connect fails
  wm.setAPCallback([](WiFiManager*) { WiFi.setTxPower(WIFI_POWER_8_5dBm); });   // SuperMini antenna fix
  led(2, 600, 300);
  bool ok = wm.startConfigPortal("TankMonitor-Setup");
  String newKey = String(pKey.getValue()); newKey.trim();
  String newOta = String(pOta.getValue()); newOta.trim();
  if (newKey.length() == 16) prefs.putString("tskey", newKey);
  prefs.putString("ota", newOta);
  wifiFails = 0;
  Serial.printf("Setup finished (%s)\n", ok ? "WiFi saved" : "timeout");
  bool haveKey = prefs.getString("tskey", "").length() == 16;
  portalJustRan = true;
  if (!ok && !haveKey) sleepFor(30 * 60);  // nobody filled it in: try again in 30 min
  ESP.restart();                           // start fresh with the saved settings
}

bool connectWiFi(float &connectS) {
  unsigned long t0 = millis();
  WiFi.mode(WIFI_STA);
  WiFi.begin();                               // uses the saved WiFi
  WiFi.setTxPower(WIFI_POWER_8_5dBm);         // SuperMini antenna fix
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 15000) delay(150);
  connectS = (millis() - t0) / 1000.0f;
  return WiFi.status() == WL_CONNECTED;
}

// Read the interval chosen on the landing page (timing channel, public)
void readTiming(uint32_t &intervalS, bool &autoFast) {
  intervalS = lastInterval; autoFast = true;
  HTTPClient http; http.setTimeout(6000);
  http.begin(String("http://api.thingspeak.com/channels/") + TIMING_CHANNEL_ID + "/feeds/last.json");
  if (http.GET() == 200) {
    String b = http.getString();
    int i1 = b.indexOf("\"field1\":\""), i2 = b.indexOf("\"field2\":\"");
    if (i1 >= 0) { long v = b.substring(i1 + 10).toInt(); if (v >= MIN_INTERVAL_S && v <= 86400) intervalS = v; }
    if (i2 >= 0) autoFast = b.substring(i2 + 10).toInt() != 0;
  }
  http.end();
}

String otaResult = "none";
void maybeUpdate(const String& base) {
  if (base.length() < 10 || wakeCount % OTA_EVERY_WAKES != 1) return;
  WiFiClientSecure client; client.setInsecure();
  HTTPClient http; http.setTimeout(8000);
  http.begin(client, base + "/version.txt");
  if (http.GET() != 200) { http.end(); otaResult = "nocheck"; return; }
  String v = http.getString(); v.trim(); http.end();
  if (v.length() == 0 || v == FW_VERSION) { otaResult = "uptodate"; return; }
  Serial.printf("Updating %s -> %s\n", FW_VERSION, v.c_str());
  httpUpdate.rebootOnUpdate(true);
  t_httpUpdate_return r = httpUpdate.update(client, base + "/firmware.bin");
  otaResult = (r == HTTP_UPDATE_OK) ? "ok" : "failed";     // on OK it reboots
}

void setup() {
  gpio_hold_dis((gpio_num_t)PIN_SW_L);
  gpio_hold_dis((gpio_num_t)PIN_SW_R);
  pinMode(PIN_SW_L, OUTPUT); digitalWrite(PIN_SW_L, LOW);
  pinMode(PIN_SW_R, OUTPUT); digitalWrite(PIN_SW_R, LOW);
  pinMode(PIN_TRIG_L, INPUT); pinMode(PIN_TRIG_R, INPUT);
  pinMode(PIN_ECHO_L, INPUT); pinMode(PIN_ECHO_R, INPUT);
  pinMode(PIN_LED, OUTPUT); digitalWrite(PIN_LED, HIGH);
  pinMode(PIN_BOOT, INPUT_PULLUP);
  Serial.begin(115200); delay(200);
  wakeCount++;
  Serial.printf("\n=== Tank Monitor v%s  wake #%lu ===\n", FW_VERSION, (unsigned long)wakeCount);

  prefs.begin("tank", false);
  bool fromTimer = esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_TIMER;
  bool bootPressed = false;
  if (!fromTimer) {                        // after switch-ON / RST: 2 s window to press BOOT
    unsigned long t0 = millis();
    while (millis() - t0 < 4000) {
      digitalWrite(PIN_LED, ((millis() / 100) % 2) ? LOW : HIGH);   // quick flicker = "press BOOT now for setup"
      if (digitalRead(PIN_BOOT) == LOW) { bootPressed = true; break; }
      delay(10);
    }
    digitalWrite(PIN_LED, HIGH);
  }
  if (prefs.getString("tskey", "").length() != 16 || bootPressed || wifiFails >= 6) runSetupPortal();

  // ---- Measure ----
  float volts = readLineVolts();
  bool onUSB = volts > 4.4f;
  float tempC = readTempC();
  float tSound = isnan(tempC) ? 25.0f : tempC;
  int gL = 0, gR = 0; float dL = -1, dR = -1;
  if (!onUSB) {
    dL = measure(PIN_SW_L, PIN_TRIG_L, PIN_ECHO_L, tSound, gL);
    dR = measure(PIN_SW_R, PIN_TRIG_R, PIN_ECHO_R, tSound, gR);
  }
  Serial.printf("T1 %.1f cm (%d/7)  T2 %.1f cm (%d/7)  %.1f C  %.2f V%s\n", dL, gL, dR, gR, tempC, volts, onUSB ? "  [USB: sensors skipped]" : "");

  // Very low battery: skip WiFi, sleep long, let the sun charge it
  if (!onUSB && volts < 3.30f) { Serial.println("Battery very low -> 2 h sleep"); sleepFor(2 * 3600); }

  // ---- WiFi ----
  float connectS = 0;
  if (!connectWiFi(connectS)) {
    wifiFails++;
    Serial.printf("WiFi FAILED (%d in a row)\n", wifiFails);
    led(10, 80, 80);
    // Started by hand (switch ON / RST) and WiFi failed -> open the setup hotspot
    // so a wrong password can be fixed from the phone. Not straight after a
    // setup (avoids an endless loop if the router is simply off).
    if (!fromTimer && !portalJustRan) runSetupPortal();
    portalJustRan = false;
    sleepFor(wifiFails < 3 ? 60 : lastInterval);
  }
  wifiFails = 0;
  portalJustRan = false;
  int rssi = WiFi.RSSI();

  // ---- Interval + filling detection ----
  uint32_t intervalS; bool autoFast;
  readTiming(intervalS, autoFast);
  bool rising = (dL > 0 && lastL > 0 && lastL - dL >= FILL_RISE_CM) || (dR > 0 && lastR > 0 && lastR - dR >= FILL_RISE_CM);
  if (autoFast && rising) fastLeft = 6;                     // stay fast for ~3 min after the last rise
  bool fast = autoFast && fastLeft > 0;
  if (fastLeft > 0) fastLeft--;
  uint32_t nextS = fast ? min(intervalS, FAST_INTERVAL_S) : intervalS;
  if (!onUSB && volts < 3.45f) nextS = max(nextS, (uint32_t)1800);   // save battery
  if (dL > 0) lastL = dL;
  if (dR > 0) lastR = dR;
  lastInterval = intervalS;

  // ---- Send to ThingSpeak ----
  String key = prefs.getString("tskey", "");
  String status = String("v=") + FW_VERSION + ";ssid=" + WiFi.SSID() + ";conn=" + String(connectS, 1) +
                  ";L=" + gL + ";R=" + gR + ";int=" + intervalS + ";next=" + nextS + ";fast=" + (fast ? 1 : 0) +
                  ";usb=" + (onUSB ? 1 : 0) + ";ota=" + otaResult + ";wake=" + wakeCount;
  String enc = status; enc.replace("%", "%25"); enc.replace(" ", "%20"); enc.replace("=", "%3D"); enc.replace(";", "%3B"); enc.replace("&", "%26");
  String url = String("http://api.thingspeak.com/update?api_key=") + key;
  if (dL > 0) url += "&field1=" + String(dL, 1);
  if (dR > 0) url += "&field2=" + String(dR, 1);
  url += "&field3=" + String(volts, 2) + "&field4=" + String(rssi);
  if (!isnan(tempC)) url += "&field5=" + String(tempC, 1);
  url += "&status=" + enc;
  HTTPClient http; http.setTimeout(8000); http.begin(url);
  int code = http.GET(); String body = http.getString(); http.end();
  bool ok = code == 200 && body.toInt() > 0;
  Serial.printf("ThingSpeak: HTTP %d entry %s -> %s | next %lu s%s\n", code, body.c_str(), ok ? "OK" : "FAILED", (unsigned long)nextS, fast ? " (filling)" : "");
  if (ok) led(3, 400, 300); else led(5, 150, 150);

  // ---- Optional WiFi update ----
  maybeUpdate(prefs.getString("ota", ""));

  sleepFor(nextS);
}

void loop() {}
