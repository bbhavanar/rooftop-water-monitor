// =====================================================================
//  Tank Monitor - FIRMWARE TEST 1   (run on USB, battery switch OFF)
//  Checks: ESP32 runs, temperature probe (DS18B20), battery-line reading,
//          WiFi networks visible, blue LED.
//  The two ultrasonic sensors stay OFF in this test (they get too much
//  voltage while USB is plugged in), so they are tested in Test 2.
// =====================================================================
#include <WiFi.h>
#include <OneWire.h>
#include <DallasTemperature.h>

// ---- Pin plan (same as the board) ----
const int PIN_BAT    = 3;   // battery divider 100K/100K
const int PIN_DS     = 4;   // DS18B20 data (4K7 pull-up)
const int PIN_SW_L   = 0;   // BC548 #1 -> sensor L power
const int PIN_SW_R   = 1;   // BC548 #2 -> sensor R power
const int PIN_TRIG_L = 5, PIN_ECHO_L = 6;
const int PIN_TRIG_R = 7, PIN_ECHO_R = 10;
const int PIN_LED    = 8;   // on-board blue LED (LOW = on)

OneWire oneWire(PIN_DS);
DallasTemperature probe(&oneWire);

float readLineVolts() {
  uint32_t sum = 0;
  for (int i = 0; i < 16; i++) { sum += analogReadMilliVolts(PIN_BAT); delay(2); }
  return (sum / 16.0f) * 2.0f / 1000.0f;   // x2 because of the 100K/100K divider
}

void setup() {
  // Keep both ultrasonic sensors OFF and their pins quiet
  pinMode(PIN_SW_L, OUTPUT); digitalWrite(PIN_SW_L, LOW);
  pinMode(PIN_SW_R, OUTPUT); digitalWrite(PIN_SW_R, LOW);
  pinMode(PIN_TRIG_L, INPUT); pinMode(PIN_TRIG_R, INPUT);
  pinMode(PIN_ECHO_L, INPUT); pinMode(PIN_ECHO_R, INPUT);
  pinMode(PIN_LED, OUTPUT);   digitalWrite(PIN_LED, HIGH);

  Serial.begin(115200);
  unsigned long t0 = millis();
  while (!Serial && millis() - t0 < 4000) delay(10);
  delay(500);

  Serial.println();
  Serial.println("==============================");
  Serial.println("  Tank Monitor - TEST 1");
  Serial.println("==============================");

  probe.begin();
  int n = probe.getDeviceCount();
  Serial.printf("Temperature probes found: %d  %s\n", n, n == 1 ? "(OK)" : "(PROBLEM: expected 1)");

  Serial.println("Scanning WiFi (2.4 GHz)...");
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  int nets = WiFi.scanNetworks();
  if (nets <= 0) {
    Serial.println("  No WiFi networks found");
  } else {
    for (int i = 0; i < nets && i < 10; i++) {
      int r = WiFi.RSSI(i);
      const char* q = r > -60 ? "Excellent" : r > -70 ? "Good" : r > -80 ? "Weak" : "Very weak";
      Serial.printf("  %2d. %-28s %4d dBm  %s\n", i + 1, WiFi.SSID(i).c_str(), r, q);
    }
  }
  WiFi.scanDelete();
  WiFi.mode(WIFI_OFF);
  Serial.println("------------------------------");
}

void loop() {
  digitalWrite(PIN_LED, LOW); delay(80); digitalWrite(PIN_LED, HIGH);   // blue blink

  probe.requestTemperatures();
  float tc = probe.getTempCByIndex(0);
  float v  = readLineVolts();

  if (tc == DEVICE_DISCONNECTED_C) Serial.print("Temperature: NOT FOUND   ");
  else                             Serial.printf("Temperature: %.1f C   ", tc);

  Serial.printf("Battery line: %.2f V", v);
  if (v > 4.4f)      Serial.println("  (USB power - normal in this test)");
  else if (v > 3.0f) Serial.println("  (battery)");
  else               Serial.println("  (LOW / check)");

  delay(2000);
}
