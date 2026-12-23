// =====================================================================
//  ROOFTOP TANK MONITOR  -  firmware v1.4
//  ESP32-C3 SuperMini, 2x AJ-SR04M, DS18B20, 18650 + TP4056 + solar
//
//  NO passwords in this file. On first start (or when you press BOOT within
//  4 seconds after switching ON / pressing RST) the box opens a WiFi hotspot
//  "TankMonitor-Setup". Join it from your phone and enter: home WiFi +
//  ThingSpeak Write key (channel Tank Monitor).
//
//  Each wake-up: measure both tanks (7 pings, median), temperature,
//  battery -> send to ThingSpeak (fields 1-5 + health "status") ->
//  read the interval chosen on the website -> deep sleep.
//
//  New in v1.2 (handles a weak / busy WiFi by itself):
//   - finds the strongest access point with your WiFi name (router or an
//     extender with the same name) and connects straight to it
//   - if joining fails, retries with a little more transmit power, and
//     remembers which power worked last time
//   - if it still fails after a timer wake-up: one clean restart, then
//     tries again later (2 min, 5 min, then the normal interval). It never
//     opens the setup hotspot by itself on a timer wake-up.
//   - readings taken while WiFi was down are kept (up to 40) and uploaded
//     with their real times as soon as WiFi works again
//   - watchdog: if anything hangs for 2 minutes the box restarts itself
//   - checks the website for a firmware update on every switch-on and about
//     every 6 wake-ups, and installs it by itself
//   - status reports why it last restarted (rst=), the transmit power that
//     worked (tx=), how many tries it needed (try=) and backlog sent (q=)
//
//  New in v1.3 (for WiFi at the very edge of range, where the box can join
//  but the data gets lost):
//   - sends each reading up to 3 times, each time with a different transmit
//     power (13, 15, then 8.5 dBm), and remembers which power got through
//   - after a failed upload, the next connection uses the slower but
//     longer-range WiFi modes (802.11b/g) first
//   - waits for the connection to settle and re-joins if it dropped
//   - status also reports up= (upload tries) and txu= (power that sent it)
//
//  New in v1.4: the clock is corrected on every connection from the time the
//  server sends back (the chip's sleep clock drifts a few minutes a day), so
//  readings saved while WiFi was down get the right times.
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
#include <time.h>
#include <sys/time.h>
#include <vector>
#include "driver/gpio.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "esp_task_wdt.h"
#include "esp_attr.h"
#include "esp_arduino_version.h"

#define FW_VERSION "1.4"

// ---- Fixed project settings ----
const char* DATA_CHANNEL_ID   = "3625390";   // Tank Monitor
const char* TIMING_CHANNEL_ID = "3625391";   // Tank Monitor Timing (read only)
const char* DEFAULT_OTA_URL   = "https://bbhavanar.github.io/rooftop-water-monitor/ota";
const uint32_t DEFAULT_INTERVAL_S = 600;     // 10 min until the website sets one
const uint32_t FAST_INTERVAL_S    = 30;      // while a tank is filling
const uint32_t MIN_INTERVAL_S     = 20;      // ThingSpeak free limit is 15 s
const float    FILL_RISE_CM       = 2.0f;    // level rose this much -> filling
const uint32_t OTA_EVERY_WAKES    = 6;       // also check for updates every 6 wakes
const uint32_t WDT_SECONDS        = 180;     // restart if one cycle hangs this long
const uint32_t JOIN_TIMEOUT_MS    = 10000;   // per join attempt

// Transmit powers to try (SuperMini boards join best at low power, so start there)
const wifi_power_t TX_STEPS[] = { WIFI_POWER_8_5dBm, WIFI_POWER_11dBm, WIFI_POWER_13dBm, WIFI_POWER_15dBm };
const float        TX_DBM[]   = { 8.5f, 11.0f, 13.0f, 15.0f };
const uint8_t      TX_COUNT   = 4;
// Transmit powers tried for sending (index into TX_STEPS): 13, 15, then 8.5 dBm
const uint8_t      UP_STEPS[] = { 2, 3, 0 };
const uint8_t      UP_COUNT   = 3;

// ---- Pin plan (same as the board) ----
const int PIN_BAT = 3, PIN_DS = 4, PIN_SW_L = 0, PIN_SW_R = 1;
const int PIN_TRIG_L = 5, PIN_ECHO_L = 6, PIN_TRIG_R = 7, PIN_ECHO_R = 10;
const int PIN_LED = 8;    // LOW = on
const int PIN_BOOT = 9;   // BOOT button (LOW when pressed)

// ---- Kept in RTC memory across deep sleep AND software restarts ----
// (RTC_NOINIT survives both; a magic number tells us it is valid after power-on)
const uint32_t KEEP_MAGIC = 0x54414E4B;   // "TANK"
const uint8_t  QMAX = 40;
struct Rec { uint32_t t; int16_t dL, dR, temp; uint16_t mv; };
struct Keep {
  uint32_t magic;
  uint32_t wakeCount;
  uint32_t lastInterval;
  float    lastL, lastR;
  uint8_t  wifiFails, fastLeft, goodTx, retried, retryQ, portalJustRan, qn, lastUpFail, upTx;
  uint32_t syncT;                          // clock time right after the last correction
  Rec      q[QMAX];
};
RTC_NOINIT_ATTR Keep K;

Preferences prefs;
OneWire oneWire(PIN_DS);
DallasTemperature probe(&oneWire);

// ---------- small helpers ----------
void led(int times, int onMs, int offMs) {
  for (int i = 0; i < times; i++) { digitalWrite(PIN_LED, LOW); delay(onMs); digitalWrite(PIN_LED, HIGH); delay(offMs); }
}

void wdtStart() {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  esp_task_wdt_config_t cfg = { .timeout_ms = WDT_SECONDS * 1000, .idle_core_mask = 0, .trigger_panic = true };
  if (esp_task_wdt_reconfigure(&cfg) != ESP_OK) esp_task_wdt_init(&cfg);
#else
  esp_task_wdt_init(WDT_SECONDS, true);
#endif
  esp_task_wdt_add(NULL);
}
void wdtFeed() { esp_task_wdt_reset(); }
void wdtStop() { esp_task_wdt_delete(NULL); }

const char* resetName(esp_reset_reason_t r) {
  switch (r) {
    case ESP_RST_POWERON:   return "power";     // switch ON
    case ESP_RST_EXT:       return "pin";       // RST button
    case ESP_RST_SW:        return "sw";        // restart by the program
    case ESP_RST_PANIC:     return "crash";
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:       return "watchdog";
    case ESP_RST_DEEPSLEEP: return "timer";     // normal wake-up
    case ESP_RST_BROWNOUT:  return "lowpower";  // supply dipped
    default:                return "other";
  }
}

bool timeValid() { return time(nullptr) > 1700000000; }

// Parse an HTTP Date header like "Wed, 23 Dec 2026 09:14:00 GMT" into Unix time (0 if not valid)
static uint32_t parseHttpDate(const char* s) {
  int d, y, h, mi, se; char mon[4] = {0};
  if (!s || sscanf(s, "%*3s, %d %3s %d %d:%d:%d", &d, mon, &y, &h, &mi, &se) != 6) return 0;
  const char* names = "JanFebMarAprMayJunJulAugSepOctNovDec";
  const char* p = strstr(names, mon);
  if (!p || (p - names) % 3) return 0;
  int m = (int)(p - names) / 3 + 1;
  if (y < 2024 || y > 2099 || d < 1 || d > 31 || h > 23 || mi > 59 || se > 60) return 0;
  // days from 1970-01-01 (civil calendar, Howard Hinnant's algorithm)
  int yy = y - (m <= 2); int era = yy / 400; int yoe = yy - era * 400;
  int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  long days = (long)era * 146097 + doe - 719468;
  return (uint32_t)(days * 86400L + h * 3600L + mi * 60L + se);
}

// Set the clock from a server's Date header if it is valid and differs by more than 2 s
int clockFix = 0;                          // seconds corrected (for the status line)
void setClockFrom(const String& date) {
  uint32_t t = parseHttpDate(date.c_str());
  if (!t) return;
  long diff = (long)t - (long)time(nullptr);
  bool wasValid = timeValid();
  if (!wasValid || diff > 2 || diff < -2) {
    // Saved readings were stamped by the drifting clock: spread the correction over the time since the last sync
    uint32_t nowBox = (uint32_t)time(nullptr);
    if (wasValid && K.syncT > 0 && nowBox > K.syncT)
      for (uint8_t i = 0; i < K.qn; i++) if (K.q[i].t > K.syncT)
        K.q[i].t += (int32_t)((int64_t)diff * (int64_t)(K.q[i].t - K.syncT) / (int64_t)(nowBox - K.syncT));
    struct timeval tv = { (time_t)t, 0 }; settimeofday(&tv, nullptr);
    clockFix = wasValid ? (int)diff : 0;
  }
  K.syncT = (uint32_t)time(nullptr);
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
  wdtStop();                               // the portal may stay open 5 minutes
  Serial.println("Opening setup hotspot: TankMonitor-Setup");
  String key = prefs.getString("tskey", "");
  String ota = prefs.getString("ota", "");
  WiFiManager wm;
  WiFiManagerParameter pKey("tskey", "ThingSpeak Write API Key (channel Tank Monitor 3625390)", key.c_str(), 17);
  WiFiManagerParameter pOta("ota", "Update folder URL (leave empty for the default)", ota.c_str(), 120);
  wm.addParameter(&pKey);
  wm.addParameter(&pOta);
  wm.setTitle("Tank Monitor setup");
  std::vector<const char*> menu = {"wifi", "info", "sep", "update", "restart", "exit"};   // "update" = install firmware from the phone
  wm.setMenu(menu);
  wm.setConfigPortalTimeout(300);          // 5 minutes, then carry on to save battery
  wm.setConnectTimeout(20);
  wm.setBreakAfterConfig(true);            // leave the portal after Save, even if the test-connect fails
  wm.setAPCallback([](WiFiManager*) { WiFi.setTxPower(WIFI_POWER_8_5dBm); });   // SuperMini antenna fix
  led(2, 600, 300);
  bool ok = wm.startConfigPortal("TankMonitor-Setup");
  String newKey = String(pKey.getValue()); newKey.trim();
  String newOta = String(pOta.getValue()); newOta.trim();
  if (newKey.length() == 16) prefs.putString("tskey", newKey);
  prefs.putString("ota", newOta);
  K.wifiFails = 0; K.goodTx = 0;
  Serial.printf("Setup finished (%s)\n", ok ? "WiFi saved" : "timeout");
  bool haveKey = prefs.getString("tskey", "").length() == 16;
  K.portalJustRan = 1;
  if (!ok && !haveKey) sleepFor(30 * 60);  // nobody filled it in: try again in 30 min
  ESP.restart();                           // start fresh with the saved settings
}

// ---- WiFi: strongest access point + stepped transmit power ----
uint8_t usedTx = 0, joinTries = 0;
bool connectWiFi(float &connectS) {
  unsigned long t0 = millis();
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  wifi_config_t conf; memset(&conf, 0, sizeof(conf));
  esp_wifi_get_config(WIFI_IF_STA, &conf);
  String ssid = String((char*)conf.sta.ssid), pass = String((char*)conf.sta.password);
  if (ssid.length() == 0) { connectS = 0; return false; }

  // Find the strongest access point with our WiFi name (router or same-name extender)
  WiFi.setTxPower(TX_STEPS[0]);
  int n = WiFi.scanNetworks();
  int best = -1, bestRssi = -200;
  for (int i = 0; i < n; i++) if (WiFi.SSID(i) == ssid && WiFi.RSSI(i) > bestRssi) { best = i; bestRssi = WiFi.RSSI(i); }
  uint8_t bssid[6]; int32_t chan = 0;
  if (best >= 0) { memcpy(bssid, WiFi.BSSID(best), 6); chan = WiFi.channel(best); }
  WiFi.scanDelete();
  Serial.printf("Scan: %d networks, ours %s (%d dBm, ch %ld)\n", n, best >= 0 ? "found" : "NOT seen", bestRssi, (long)chan);
  wdtFeed();

  // Try the power that worked last time first, then the others from low to high
  uint8_t order[TX_COUNT]; uint8_t k = 0;
  uint8_t first = K.goodTx < TX_COUNT ? K.goodTx : 0;
  order[k++] = first;
  for (uint8_t i = 0; i < TX_COUNT; i++) if (i != first) order[k++] = i;
  for (uint8_t a = 0; a < TX_COUNT; a++) {
    uint8_t p = order[a]; joinTries = a + 1;
    // After a failed upload, try the slower long-range modes (b/g) first; later attempts allow b/g/n again
    uint8_t proto = (K.lastUpFail && a < 2) ? (WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G) : (WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G | WIFI_PROTOCOL_11N);
    esp_wifi_set_protocol(WIFI_IF_STA, proto);
    if (best >= 0) WiFi.begin(ssid.c_str(), pass.c_str(), chan, bssid);
    else           WiFi.begin(ssid.c_str(), pass.c_str());
    WiFi.setTxPower(TX_STEPS[p]);
    unsigned long ta = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - ta < JOIN_TIMEOUT_MS) delay(150);
    wdtFeed();
    if (WiFi.status() == WL_CONNECTED) { usedTx = p; K.goodTx = p; break; }
    Serial.printf("Join failed at %.1f dBm\n", TX_DBM[p]);
    WiFi.disconnect(); delay(300);
  }
  connectS = (millis() - t0) / 1000.0f;
  return WiFi.status() == WL_CONNECTED;
}

// Read the interval chosen on the website (timing channel, public)
void readTiming(uint32_t &intervalS, bool &autoFast) {
  intervalS = K.lastInterval; autoFast = true;
  HTTPClient http; http.setTimeout(6000);
  http.begin(String("http://api.thingspeak.com/channels/") + TIMING_CHANNEL_ID + "/feeds/last.json");
  const char* hdr[] = { "Date" }; http.collectHeaders(hdr, 1);
  int c = http.GET();
  if (c > 0) setClockFrom(http.header("Date"));   // correct the sleep-clock drift
  if (c == 200) {
    String b = http.getString();
    int i1 = b.indexOf("\"field1\":\""), i2 = b.indexOf("\"field2\":\"");
    if (i1 >= 0) { long v = b.substring(i1 + 10).toInt(); if (v >= MIN_INTERVAL_S && v <= 86400) intervalS = v; }
    if (i2 >= 0) autoFast = b.substring(i2 + 10).toInt() != 0;
  }
  http.end();
}

String otaResult = "none";
void maybeUpdate(bool coldStart) {
  String base = prefs.getString("ota", ""); base.trim();
  if (base.length() < 10) base = DEFAULT_OTA_URL;
  if (!coldStart && K.wakeCount % OTA_EVERY_WAKES != 1) return;
  WiFiClientSecure client; client.setInsecure();
  HTTPClient http; http.setTimeout(8000);
  http.begin(client, base + "/version.txt");
  if (http.GET() != 200) { http.end(); otaResult = "nocheck"; return; }
  String v = http.getString(); v.trim(); http.end();
  if (v.length() == 0 || v == FW_VERSION) { otaResult = "uptodate"; return; }
  Serial.printf("Updating %s -> %s\n", FW_VERSION, v.c_str());
  wdtStop();                               // a download can take a while
  httpUpdate.rebootOnUpdate(true);
  t_httpUpdate_return r = httpUpdate.update(client, base + "/firmware.bin");
  otaResult = (r == HTTP_UPDATE_OK) ? "ok" : "failed";     // on OK it reboots
}

// ---- Offline readings ----
bool queueReading(float dL, float dR, float volts, float tempC) {
  if (!timeValid()) return false;                // no clock yet (fresh power-on): cannot time-stamp
  if (K.qn >= QMAX) { memmove(&K.q[0], &K.q[1], sizeof(Rec) * (QMAX - 1)); K.qn = QMAX - 1; }   // drop the oldest
  Rec &r = K.q[K.qn++];
  r.t = (uint32_t)time(nullptr);
  r.dL = dL > 0 ? (int16_t)lroundf(dL * 10) : -1;
  r.dR = dR > 0 ? (int16_t)lroundf(dR * 10) : -1;
  r.temp = isnan(tempC) ? INT16_MIN : (int16_t)lroundf(tempC * 10);
  r.mv = (uint16_t)lroundf(volts * 1000);
  return true;
}

String stamp(uint32_t t) {
  time_t tt = t; struct tm g; gmtime_r(&tt, &g);
  char b[32]; strftime(b, sizeof(b), "%Y-%m-%d %H:%M:%S +0000", &g); return String(b);
}

String recJson(uint32_t t, int16_t dL, int16_t dR, uint16_t mv, int16_t temp, int rssi, const String& status) {
  String j = "{\"created_at\":\"" + stamp(t) + "\"";
  if (dL > 0) j += ",\"field1\":" + String(dL / 10.0f, 1);
  if (dR > 0) j += ",\"field2\":" + String(dR / 10.0f, 1);
  j += ",\"field3\":" + String(mv / 1000.0f, 2);
  if (rssi != 0) j += ",\"field4\":" + String(rssi);
  if (temp != INT16_MIN) j += ",\"field5\":" + String(temp / 10.0f, 1);
  if (status.length()) j += ",\"status\":\"" + status + "\"";
  return j + "}";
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
  wdtStart();

  esp_reset_reason_t why = esp_reset_reason();
  if (K.magic != KEEP_MAGIC + sizeof(Keep) || K.qn > QMAX || K.goodTx >= TX_COUNT || K.upTx >= UP_COUNT) {   // first start after power-on
    memset(&K, 0, sizeof(K)); K.magic = KEEP_MAGIC + sizeof(Keep);
    K.lastInterval = DEFAULT_INTERVAL_S; K.lastL = -1; K.lastR = -1;
  }
  K.wakeCount++;
  bool fromTimer = esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_TIMER;
  bool autoRetry = (why == ESP_RST_SW && K.retried == 1);   // our own clean restart after a WiFi failure
  bool selfRestart = autoRetry || why == ESP_RST_TASK_WDT || why == ESP_RST_INT_WDT || why == ESP_RST_WDT ||
                     why == ESP_RST_PANIC || why == ESP_RST_BROWNOUT;   // not started by a person
  bool byHand = !fromTimer && !selfRestart;
  if (!autoRetry) { K.retried = 0; K.retryQ = 0; }
  Serial.printf("\n=== Tank Monitor v%s  wake #%lu  reset=%s ===\n", FW_VERSION, (unsigned long)K.wakeCount, resetName(why));

  prefs.begin("tank", false);
  bool bootPressed = false;
  if (byHand && !K.portalJustRan) {        // after switch-ON / RST: 4 s window to press BOOT
    unsigned long t0 = millis();
    while (millis() - t0 < 4000) {
      digitalWrite(PIN_LED, ((millis() / 100) % 2) ? LOW : HIGH);   // quick flicker = "press BOOT now for setup"
      if (digitalRead(PIN_BOOT) == LOW) { bootPressed = true; break; }
      delay(10);
    }
    digitalWrite(PIN_LED, HIGH);
  }
  if (prefs.getString("tskey", "").length() != 16 || bootPressed) runSetupPortal();
  wdtFeed();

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
  wdtFeed();

  // Very low battery: skip WiFi, sleep long, let the sun charge it
  if (!onUSB && volts < 3.30f) { Serial.println("Battery very low -> 2 h sleep"); sleepFor(2 * 3600); }

  // ---- WiFi ----
  float connectS = 0;
  if (!connectWiFi(connectS)) {
    Serial.println("WiFi FAILED");
    led(10, 80, 80);
    // Switched ON / RST by a person and WiFi failed -> open the setup hotspot so a
    // wrong password can be fixed from the phone (not straight after a setup).
    if (byHand && !K.portalJustRan) runSetupPortal();
    K.portalJustRan = 0;
    if (!autoRetry && !byHand) {           // timer wake-up: one clean restart and try again at once
      K.retryQ = queueReading(dL, dR, volts, tempC) ? 1 : 0;
      K.retried = 1; Serial.println("Clean restart and retry"); Serial.flush();
      ESP.restart();
    }
    if (!autoRetry || !K.retryQ) queueReading(dL, dR, volts, tempC);   // (a clean restart already queued it)
    K.retried = 0; K.retryQ = 0;
    K.wifiFails = K.wifiFails < 250 ? K.wifiFails + 1 : 250;
    uint32_t backoff = K.wifiFails <= 1 ? 120 : K.wifiFails == 2 ? 300 : max(K.lastInterval, (uint32_t)600);
    sleepFor(backoff);
  }
  K.wifiFails = 0; K.portalJustRan = 0; K.retried = 0;
  int rssi = WiFi.RSSI();
  wdtFeed();

  // ---- Clock (for time-stamping readings taken while WiFi is down) ----
  if (!timeValid() || byHand) {
    configTime(0, 0, "pool.ntp.org", "time.google.com");
    unsigned long tc = millis();
    while (!timeValid() && millis() - tc < 4000) delay(100);
  }

  // ---- Interval + filling detection ----
  uint32_t intervalS; bool autoFast;
  readTiming(intervalS, autoFast);
  bool rising = (dL > 0 && K.lastL > 0 && K.lastL - dL >= FILL_RISE_CM) || (dR > 0 && K.lastR > 0 && K.lastR - dR >= FILL_RISE_CM);
  if (autoFast && rising) K.fastLeft = 6;                   // stay fast for ~3 min after the last rise
  bool fast = autoFast && K.fastLeft > 0;
  if (K.fastLeft > 0) K.fastLeft--;
  uint32_t nextS = fast ? min(intervalS, FAST_INTERVAL_S) : intervalS;
  if (!onUSB && volts < 3.45f) nextS = max(nextS, (uint32_t)1800);   // save battery
  if (dL > 0) K.lastL = dL;
  if (dR > 0) K.lastR = dR;
  K.lastInterval = intervalS;
  wdtFeed();

  // ---- Send to ThingSpeak ----
  String key = prefs.getString("tskey", "");
  if (autoRetry && K.retryQ && K.qn > 0) K.qn--;   // drop the copy queued before the clean restart: this reading is newer
  K.retryQ = 0;
  String status = String("v=") + FW_VERSION + ";conn=" + String(connectS, 1) +
                  ";L=" + gL + ";R=" + gR + ";int=" + intervalS + ";next=" + nextS + ";fast=" + (fast ? 1 : 0) +
                  ";usb=" + (onUSB ? 1 : 0) + ";ota=" + otaResult + ";wake=" + K.wakeCount +
                  ";rst=" + resetName(why) + (autoRetry ? "+retry" : "") + ";tx=" + String(TX_DBM[usedTx], 1) +
                  ";try=" + joinTries + ";q=" + K.qn + ";clk=" + clockFix;
  bool ok = false; int code = 0; String body; uint8_t upTries = 0, upUsed = K.upTx; int prevCode = 1;
  delay(300);                              // let a weak connection settle
  for (uint8_t a = 0; a < UP_COUNT && !ok; a++) {
    uint8_t s = (K.upTx + a) % UP_COUNT; upTries = a + 1; upUsed = s;
    if (a > 0) {                           // ThingSpeak accepts one entry per 15 s, so wait before trying again
      for (int w = 0; w < 16; w++) { delay(1000); wdtFeed(); }
      if (WiFi.status() != WL_CONNECTED) { // dropped: re-join quickly
        WiFi.reconnect();
        unsigned long tr = millis();
        while (WiFi.status() != WL_CONNECTED && millis() - tr < 8000) delay(150);
        if (WiFi.status() != WL_CONNECTED) continue;
      }
    }
    WiFi.setTxPower(TX_STEPS[UP_STEPS[s]]);
    String st = status + ";up=" + (a + 1) + ";txu=" + String(TX_DBM[UP_STEPS[s]], 1);
    if (K.qn > 0 && timeValid()) {
      // Backlog + this reading in one bulk upload, each with its real time
      String j = String("{\"write_api_key\":\"") + key + "\",\"updates\":[";
      for (uint8_t i = 0; i < K.qn; i++) j += recJson(K.q[i].t, K.q[i].dL, K.q[i].dR, K.q[i].mv, K.q[i].temp, 0, "") + ",";
      j += recJson((uint32_t)time(nullptr), dL > 0 ? (int16_t)lroundf(dL * 10) : -1, dR > 0 ? (int16_t)lroundf(dR * 10) : -1,
                   (uint16_t)lroundf(volts * 1000), isnan(tempC) ? INT16_MIN : (int16_t)lroundf(tempC * 10), rssi, st) + "]}";
      HTTPClient http; http.setTimeout(15000); http.setReuse(false);
      http.begin(String("http://api.thingspeak.com/channels/") + DATA_CHANNEL_ID + "/bulk_update.json");
      http.addHeader("Content-Type", "application/json");
      code = http.POST(j); body = http.getString(); http.end();
      ok = (code == 200 || code == 202) && body.indexOf("true") >= 0;
      if (ok) K.qn = 0;
    } else {
      String enc = st; enc.replace("%", "%25"); enc.replace(" ", "%20"); enc.replace("=", "%3D"); enc.replace(";", "%3B"); enc.replace("&", "%26"); enc.replace("+", "%2B");
      String url = String("http://api.thingspeak.com/update?api_key=") + key;
      if (dL > 0) url += "&field1=" + String(dL, 1);
      if (dR > 0) url += "&field2=" + String(dR, 1);
      url += "&field3=" + String(volts, 2) + "&field4=" + String(rssi);
      if (!isnan(tempC)) url += "&field5=" + String(tempC, 1);
      url += "&status=" + enc;
      HTTPClient http; http.setTimeout(15000); http.setReuse(false); http.begin(url);
      code = http.GET(); body = http.getString(); http.end();
      ok = code == 200 && body.toInt() > 0;
      // "0" right after a try with no answer usually means that try did arrive (15 s rule): count it as sent
      if (!ok && a > 0 && prevCode <= 0 && code == 200 && body.toInt() == 0) ok = true;
    }
    Serial.printf("Upload try %u at %.1f dBm: HTTP %d %s\n", (unsigned)(a + 1), TX_DBM[UP_STEPS[s]], code, body.c_str());
    prevCode = code;
    wdtFeed();
  }
  K.lastUpFail = ok ? 0 : 1;
  if (ok) K.upTx = upUsed;                 // remember the power that got through
  if (!ok) queueReading(dL, dR, volts, tempC);   // keep it for next time
  Serial.printf("ThingSpeak after %u tries: HTTP %d %s -> %s | next %lu s%s\n", (unsigned)upTries, code, body.c_str(), ok ? "OK" : "FAILED", (unsigned long)nextS, fast ? " (filling)" : "");
  if (ok) led(3, 400, 300); else led(5, 150, 150);
  wdtFeed();

  // ---- Firmware update from the website ----
  maybeUpdate(byHand);

  sleepFor(nextS);
}

void loop() {}
