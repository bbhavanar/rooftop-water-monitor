# 💧 Rooftop Water Level Monitor

**Know how much water is in your rooftop tanks without climbing up to check.** A solar-powered IoT box on the roof measures two 1000 L tanks with ultrasonic sensors and sends the levels over WiFi to a live 3D dashboard that works on any phone or laptop.

🔗 **Live dashboard:** https://bbhavanar.github.io/rooftop-water-monitor/

![Dashboard on a laptop](screenshots/dashboard-desktop.png)

| On a phone | The electronics inside the box |
|---|---|
| ![Dashboard on a phone](screenshots/dashboard-phone.png) | ![Inside the rooftop box](screenshots/build-inside-box.jpg) |

## ✨ Features

- **📏 Live level of both tanks** in %, usable litres and a 3D model of the real roof (three.js)
- **🚿 Filling detection:** litres per minute and "full in about X min" while the motor runs; the box automatically measures every 30 s while a tank is filling
- **🚨 Alerts:** low (start the motor), almost full (stop soon) and overflow level (stop now)
- **🩺 System health:** online/offline, WiFi signal, battery %, charging state with a 24 h trend, days left without sun, each sensor's echo quality, firmware version, and the most likely reasons when something is wrong
- **⏱️ Remote timing control:** choose the update interval (20 s to 1 h) from the phone; the box picks it up at its next wake-up
- **☀️ Runs on the sun:** 6 V panel + 18650 battery; deep sleep between readings, so a full battery lasts months without sun
- **📱 No passwords in the code:** WiFi and the cloud key are set from a phone through a setup hotspot
- **🔄 Over-the-air updates:** new firmware can be installed over WiFi, no roof climbing

## 🛠️ How it works

```
 ┌──────────────── Rooftop box (solar + battery) ───────────────┐
 │  AJ-SR04M ×2 ─┐                                               │
 │  DS18B20  ────┼──► ESP32-C3 ──► WiFi ──► ThingSpeak (cloud) ──┼──► Dashboard (GitHub Pages)
 │  battery  ────┘   deep sleep        readings + health status  │      reads the public channel,
 │                   between readings                            │      writes the update interval
 └───────────────────────────────────────────────────────────────┘
```

**Every wake-up, the firmware:**
1. Powers the two ultrasonic sensors through BC548 transistor switches (they use no power while it sleeps)
2. Fires **7 pings per tank**, throws away impossible echoes (under 20 cm or over 4.5 m) and keeps the **median**, so splashes and drops can't produce a wrong level
3. Corrects the speed of sound with the **air temperature inside the tank** (DS18B20), which keeps readings accurate between winter mornings and summer afternoons
4. Reads the battery through a voltage divider
5. Joins WiFi, sends the levels, battery, signal and temperature, plus a **status string** (sensor echo quality, connect time, interval, firmware) that powers the health panel
6. Reads the update interval chosen on the dashboard, then **deep-sleeps** until the next reading (faster while a tank is filling, slower when the battery is low)

## 🧰 Hardware

| Part | Used for |
|---|---|
| ESP32-C3 SuperMini | WiFi microcontroller, deep sleep |
| 2 × AJ-SR04M waterproof ultrasonic sensors | Distance from the lid to the water |
| DS18B20 temperature probe | Air temperature in the tank (sound-speed correction) |
| TP4056 Type-C charger with protection | Charges the battery from the solar panel |
| 18650 Li-ion battery | Power between sunny days |
| 6 V 250 mA solar panel + 1N4007 diode | Charging; the diode stops night-time back-flow |
| 2 × BC548 transistors | Switch the sensors fully off between readings |
| Resistor dividers | Battery measurement and 5 V → 3.3 V echo signals |
| Junction box, PG7 cable gland, M-seal | Weatherproof enclosure |

**Pin map:** battery divider GPIO3 · DS18B20 GPIO4 · sensor power GPIO0 / GPIO1 · trigger/echo GPIO5/6 and GPIO7/10 · LED GPIO8.

Everything was hand-soldered on an 18 × 28 hole prototype board and tested in stages (power, sensors, WiFi, cloud, solar charging) before going on the roof.

## ☁️ Software

| Part | Tool |
|---|---|
| Firmware | Arduino (C++) on ESP32-C3 |
| WiFi setup | WiFiManager (captive portal hotspot) |
| Sensors | OneWire, DallasTemperature |
| Cloud | ThingSpeak (two channels: readings, and timing settings) |
| Dashboard | Single-file HTML/CSS/JavaScript, three.js 3D model |
| Hosting | GitHub Pages |

## 📐 Installation and calibration

![Hole positions on the tank lids](screenshots/install-lid-positions.jpg)

- Each sensor sits in its own hole on the front of the lid, pointing straight down, away from the inlet
- The temperature probe hangs 10 cm inside Tank 1, outside the sensor's sound beam
- Measured on the real tanks: sensor to bottom 130 cm, outlet (lowest usable water) 15 cm, almost-full warning 107 cm, overflow 110 cm
- The dashboard converts the distance to **real water left**: 0% = tank bottom (130 cm), 100% = overflow level (20 cm), about 1000 L per tank; the low alert at 20% fires before the water drops to the outlet

## 📁 Project structure

| File | What it does |
|---|---|
| `index.html` | The dashboard: live data, 3D view, health panel, settings (served by GitHub Pages) |
| `firmware/TankMonitor/TankMonitor.ino` | The rooftop box firmware |
| `firmware/tests/TankMonitor_Test1` | Bench test: temperature probe, battery line, WiFi scan (USB) |
| `firmware/tests/TankMonitor_Test2` | Battery test: both sensors, WiFi, cloud upload, deep sleep |

## 🗺️ Roadmap

- [ ] Phone notification when a tank is low or about to overflow
- [ ] Motor control relay so the box can stop the pump by itself
- [ ] Daily water-usage history and charts

## 👤 Author

**K. Nishanth Reddy** · [GitHub](https://github.com/bbhavanar)
