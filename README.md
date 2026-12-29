# Balcony Plants: Smart Watering Reminder

**[النسخة العربية](README.ar.md)**

I built this system to monitor the soil moisture of the plants on my balcony and to remind my family on **Telegram** when they need water. It records **who** watered each zone, logs every reading to **Google Sheets** together with the local weather, and is designed to grow into **automatic watering** and a **mobile app**.

![Balcony layout](hardware/images/balcony-layout.png)

## The installation

| Sensor in a big pot | Control box on the wall | Inside the box | Inside the box, at night |
|:---:|:---:|:---:|:---:|
| <img src="hardware/photos/sensor-in-pot.jpg" width="200"> | <img src="hardware/photos/control-box-mounted.jpg" width="200"> | <img src="hardware/photos/control-box-inside.jpg" width="200"> | <img src="hardware/photos/control-box-inside-night.jpg" width="200"> |

The sensors connect over CAT5 cables (yellow) to a sealed junction box that holds the Arduino Uno, the NodeMCU and the screw terminals. A single 5 V adapter powers the box from the outlet next to it.

## Features

| Feature | Description |
|---|---|
| Two zones | Shelves (small pots) and big pots, each monitored by an HW-824 capacitive sensor |
| Telegram bot | Button-driven interface in Arabic and English, with a typed command for every button |
| Family group | Reminders are posted to a shared group, and the bot records who watered ("I watered it") |
| Moisture in percent | Each zone is calibrated between "in the air" (0 %) and "just watered" (100 %), with its own alarm threshold |
| Forecast | The drying rate since the last watering predicts when water will be needed, with a heads-up 1 or 2 days before |
| Strict watering rule | A watering is recorded only when the sensor confirms a clear rise; a button press alone is not enough |
| Outlier filtering | Sudden changes that come back are counted as outliers and ignored |
| Notification policy | A 30-minute confirmation window, reminders spaced at 1 h and 3 h (at most 3 per day), and quiet hours |
| Fault reporting | A sensor must be unavailable for 30 minutes before a fault is reported, with at most one report every 6 hours |
| Data logging | Hourly readings, watering events (who, before and after), reminders, sensor faults and a daily summary, with weather data for Sadat City |
| OTA updates | Firmware updates over WiFi |
| Self-recovery | WiFi reconnection, memory checks, and safe restarts that keep queued data |

## Architecture

```mermaid
flowchart LR
    S1[HW-824 sensor<br/>Shelves] -- software I2C<br/>D6/D7, power D9 --> U[Arduino Uno]
    S2[HW-824 sensor<br/>Big pots] -- hardware I2C<br/>A4/A5, power D8 --> U
    U -- "M,shelves,big pots<br/>every 10 s<br/>D3 → divider → D5" --> N[NodeMCU ESP8266]
    N -- WiFi --> T[Telegram bot<br/>family group]
    N -- HTTPS --> G[Google Apps Script]
    G --> GS[(Google Sheets)]
    G -- weather --> W[Open-Meteo]
```

I split the work between two boards on purpose:

- The **Arduino Uno** handles everything time-critical on the sensor side. Each sensor has its own I2C bus and is powered from a GPIO pin, so the Uno can power-cycle a sensor that stops responding.
- The **NodeMCU** handles connectivity only: Telegram, network time, and logging to the spreadsheet.
- A **Google Apps Script** web app writes the rows to the spreadsheet and enriches them with weather data.

## Repository structure

```
firmware/
  uno_sensors/ Arduino Uno: sensor acquisition
  balcony_bot/ NodeMCU: Telegram bot, notifications, data logging
  tools/ Diagnostic sketches: I2C address scan, wiring check
google-sheets/ Apps Script for the logging spreadsheet
hardware/
  images/ Balcony layout (SVG and PNG)
  photos/ Photos of the installation
docs/
  *.md English documentation (default)
  ar/ Arabic documentation
```

## Documentation

| Topic | English | العربية |
|---|---|---|
| Hardware, wiring and component choices | [hardware.md](docs/hardware.md) | [hardware.md](docs/ar/hardware.md) |
| Installation and configuration | [setup.md](docs/setup.md) | [setup.md](docs/ar/setup.md) |
| Software design | [how-it-works.md](docs/how-it-works.md) | [how-it-works.md](docs/ar/how-it-works.md) |
| Technical findings | [lessons-learned.md](docs/lessons-learned.md) | [lessons-learned.md](docs/ar/lessons-learned.md) |
| Roadmap: automatic watering and mobile app | [roadmap.md](docs/roadmap.md) | [roadmap.md](docs/ar/roadmap.md) |

## Quick start

1. Assemble the circuit as described in [hardware.md](docs/hardware.md).
2. Upload `firmware/uno_sensors` to the Arduino Uno.
3. Copy `firmware/balcony_bot/secrets.example.h` to `secrets.h`, fill in your values, and upload `firmware/balcony_bot` to the NodeMCU.
4. Configure the spreadsheet and the Telegram group by following [setup.md](docs/setup.md).

> `secrets.h` contains the WiFi password, the bot token and the spreadsheet key. It is excluded by `.gitignore` and must never be committed.

## Roadmap

- [x] Two-zone monitoring with Telegram reminders
- [x] Button interface, Arabic/English, family group, watering attribution
- [x] Google Sheets logging with weather data
- [x] Watering forecast with a heads-up, outlier filtering, typed commands
- [ ] Statistics in the bot
- [ ] **Automatic watering** with pumps or valves
- [ ] **Mobile app**

Details: [roadmap.md](docs/roadmap.md)

## License

Released under the MIT License. See [LICENSE](LICENSE).
