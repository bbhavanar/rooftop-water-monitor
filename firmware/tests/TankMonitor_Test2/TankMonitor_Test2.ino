// =====================================================================
//  Tank Monitor - FIRMWARE TEST 2b  (runs on the BATTERY, no USB)
//  2b = adds a WiFi fix for the ESP32-C3 SuperMini (lower transmit power)
//       and prints WHY the WiFi fails, in plain words.
//  Every 60 s: measures both ultrasonic sensors + temperature + battery,
//  joins your WiFi and sends everything to ThingSpeak channel 3625390.
//
//  >>> BEFORE UPLOADING: fill in the 3 lines marked "FILL IN" below.
//  >>> Do NOT share this file with anyone after filling them in.
//
//  Blue LED after each send:  3 slow blinks = sent OK
//                            10 fast blinks = WiFi failed
//                             5 blinks      = ThingSpeak failed
// =====================================================================
#include <WiFi.h>
#include <HTTPClient.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include "driver/gpio.h"
#include "esp_sleep.h"

// ---------------- FILL IN (only on your laptop) ----------------
const char* WIFI_NAME = "YOUR_WIFI_NAME";        // 2.4 GHz network name
const char* WIFI_PASS = "YOUR_WIFI_PASSWORD";
const char* TS_WRITE_KEY = "YOUR_TANK_MONITOR_WRITE_KEY";  // channel 3625390
// ----------------------------------------------------------------

const uint32_t SLEEP_SECONDS = 60;   // test interval

// Pin plan (same as the board)
const int PIN_BAT = 3, PIN_DS = 4, PIN_SW_L = 0, PIN_SW_R = 1;
const int PIN_TRIG_L = 5, PIN_ECHO_L = 6, PIN_TRIG_R = 7, PIN_ECHO_R = 10;
const int PIN_LED = 8;   // LOW = on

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

// Measure one sensor: power on, 7 pings, keep the middle value, power off.
// Returns distance in cm (or -1 if no good reading). good = how many of 7 were valid.
float measure(int swPin, int trigPin, int echoPin, float tempC, int &good) {
  float speed_cm_us = (331.3f + 0.606f * tempC) / 10000.0f;   // speed of sound, temperature-corrected
  pinMode(trigPin, OUTPUT); digitalWrite(trigPin, LOW);
  digitalWrite(swPin, HIGH);               // sensor ON (BC548 conducts)
  delay(400);                              // let it wake up
  float v[7]; good = 0;
  for (int i = 0; i < 7; i++) {
    digitalWrite(trigPin, HIGH); delayMicroseconds(20); digitalWrite(trigPin, LOW);
    unsigned long us = pulseIn(echoPin, HIGH, 30000UL);     // max ~5 m
    float d = us * speed_cm_us / 2.0f;
    if (us > 0 && d >= 20.0f && d <= 450.0f) v[good++] = d;  // AJ-SR04M works from ~20 cm
    delay(70);
  }
  digitalWrite(swPin, LOW);                // sensor OFF
  pinMode(trigPin, INPUT);                 // no voltage into an unpowered sensor
  if (good < 3) return -1;
  for (int i = 0; i < good; i++) for (int j = i + 1; j < good; j++) if (v[j] < v[i]) { float t = v[i]; v[i] = v[j]; v[j] = t; }
  return v[good / 2];                      // median
}

void goToSleep() {
  digitalWrite(PIN_SW_L, LOW); digitalWrite(PIN_SW_R, LOW);
  gpio_hold_en((gpio_num_t)PIN_SW_L);      // keep both sensors OFF while sleeping
  gpio_hold_en((gpio_num_t)PIN_SW_R);
  gpio_deep_sleep_hold_en();
  esp_sleep_enable_timer_wakeup((uint64_t)SLEEP_SECONDS * 1000000ULL);
  esp_deep_sleep_start();
}

void setup() {
  gpio_hold_dis((gpio_num_t)PIN_SW_L);
  gpio_hold_dis((gpio_num_t)PIN_SW_R);
  pinMode(PIN_SW_L, OUTPUT); digitalWrite(PIN_SW_L, LOW);
  pinMode(PIN_SW_R, OUTPUT); digitalWrite(PIN_SW_R, LOW);
  pinMode(PIN_TRIG_L, INPUT); pinMode(PIN_TRIG_R, INPUT);
  pinMode(PIN_ECHO_L, INPUT); pinMode(PIN_ECHO_R, INPUT);
  pinMode(PIN_LED, OUTPUT); digitalWrite(PIN_LED, HIGH);
  Serial.begin(115200); delay(300);
  Serial.println("\n=== Tank Monitor - TEST 2b ===");

  float volts = readLineVolts();
  bool onUSB = volts > 4.4f;

  probe.begin(); probe.requestTemperatures();
  float tempC = probe.getTempCByIndex(0);
  bool tempOK = tempC != DEVICE_DISCONNECTED_C;
  float tForSound = tempOK ? tempC : 25.0f;

  float dL = -1, dR = -1; int gL = 0, gR = 0;
  if (onUSB) {
    Serial.println("USB power detected -> sensors skipped (safety). Run on battery for the real test.");
  } else {
    dL = measure(PIN_SW_L, PIN_TRIG_L, PIN_ECHO_L, tForSound, gL);
    dR = measure(PIN_SW_R, PIN_TRIG_R, PIN_ECHO_R, tForSound, gR);
  }
  Serial.printf("Tank1 %.1f cm (%d/7)  Tank2 %.1f cm (%d/7)  Temp %.1f C  Battery %.2f V\n", dL, gL, dR, gR, tempC, volts);

  // ---- WiFi ----
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  delay(100);
  // 1) Is our network visible at all?
  int n = WiFi.scanNetworks();
  int seen = 0; int seenRssi = 0;
  for (int i = 0; i < n; i++) if (WiFi.SSID(i) == WIFI_NAME) { seen = 1; seenRssi = WiFi.RSSI(i); }
  WiFi.scanDelete();
  if (seen) Serial.printf("WiFi '%s' found, signal %d dBm\n", WIFI_NAME, seenRssi);
  else      Serial.printf("WiFi '%s' NOT FOUND in the scan (name typed wrong? or a 5 GHz network?)\n", WIFI_NAME);

  // 2) Connect (lower TX power fixes the known SuperMini antenna problem)
  unsigned long t0 = millis();
  WiFi.begin(WIFI_NAME, WIFI_PASS);
  WiFi.setTxPower(WIFI_POWER_8_5dBm);
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) delay(200);
  if (WiFi.status() != WL_CONNECTED) {
    int st = WiFi.status();
    const char* why = st == WL_NO_SSID_AVAIL ? "network name not found" :
                      st == WL_CONNECT_FAILED ? "wrong password (most likely)" :
                      st == WL_DISCONNECTED ? "could not join (wrong password, or signal too weak)" :
                      "unknown";
    Serial.printf("WiFi FAILED: status %d = %s\n", st, why);
    led(10, 80, 80);
    goToSleep();
  }
  float connectS = (millis() - t0) / 1000.0f;
  int rssi = WiFi.RSSI();
  Serial.printf("WiFi OK in %.1f s, signal %d dBm\n", connectS, rssi);

  // ---- ThingSpeak ----
  String status = String("test2b L=") + gL + "/7 R=" + gR + "/7 conn=" + String(connectS, 1) + "s" + (onUSB ? " USB" : "");
  status.replace(" ", "%20"); status.replace("/", "%2F"); status.replace("=", "%3D");
  String url = String("http://api.thingspeak.com/update?api_key=") + TS_WRITE_KEY;
  if (dL > 0) url += "&field1=" + String(dL, 1);
  if (dR > 0) url += "&field2=" + String(dR, 1);
  url += "&field3=" + String(volts, 2);
  url += "&field4=" + String(rssi);
  if (tempOK) url += "&field5=" + String(tempC, 1);
  url += "&status=" + status;

  HTTPClient http;
  http.setTimeout(8000);
  http.begin(url);
  int code = http.GET();
  String body = http.getString();
  http.end();
  bool ok = (code == 200 && body.toInt() > 0);
  Serial.printf("ThingSpeak: HTTP %d, entry %s -> %s\n", code, body.c_str(), ok ? "OK" : "FAILED");
  if (ok) led(3, 400, 300); else led(5, 150, 150);

  WiFi.disconnect(true); WiFi.mode(WIFI_OFF);
  goToSleep();
}

void loop() {}
