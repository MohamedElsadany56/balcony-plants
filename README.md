# 🌿 Balcony Plants: Smart Watering Reminder

**[اقرأ بالعربي](README.ar.md)**

A home-built system that watches the soil moisture of balcony plants and reminds the family on **Telegram** when they need water. It records **who** watered, logs every reading to **Google Sheets** with the local weather, and is designed to grow into **automatic watering** and a **mobile app**.

![Breadboard design](hardware/images/breadboard-angle.png)

## What it does today

| Feature | Details |
|---|---|
| 🌱 Two zones | Shelves (small pots) and big pots, one HW-824 capacitive sensor each |
| 💬 Telegram bot | Buttons instead of typed commands, Arabic and English |
| 👨‍👩‍👧 Family group | Reminders go to a group, and the bot records who watered ("🙋 I watered it") |
| 🔕 Calm notifications | Waits 30 min before the first reminder, then repeats after 1 h and 3 h (max 3 a day), with quiet hours |
| ⚠️ Fault alerts | Only after a sensor has been down for 30 minutes, at most once every 6 hours |
| 📊 Google Sheets | Hourly readings, waterings (who, before and after), reminders, sensor faults and a daily summary, plus the weather in Sadat City |
| 📶 Over-the-air updates | New code can be uploaded over WiFi |

## How it works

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

- The **Arduino Uno** reads both sensors. Each sensor has its own I2C bus, and the Uno powers each one from a pin so it can restart a stuck sensor by itself.
- The **NodeMCU** does WiFi only: Telegram, the time, and logging to the sheet.
- The **Google Apps Script** writes the rows and adds the weather.

## Repository layout

```
firmware/
  uno_sensors/       Arduino Uno: reads the two sensors
  balcony_bot/       NodeMCU: Telegram bot, notifications, Google Sheets
  tools/             Test sketches: address scan and wiring check
google-sheets/       Apps Script for the logging spreadsheet
hardware/
  designs/           Interactive 3D designs (open in a browser)
  images/            Pictures of the designs
docs/
  en/                English documentation
  ar/                Arabic documentation
```

## Documentation

| | English | العربي |
|---|---|---|
| Parts and wiring | [hardware.md](docs/en/hardware.md) | [hardware.md](docs/ar/hardware.md) |
| Setup step by step | [setup.md](docs/en/setup.md) | [setup.md](docs/ar/setup.md) |
| How the software works | [how-it-works.md](docs/en/how-it-works.md) | [how-it-works.md](docs/ar/how-it-works.md) |
| Problems we faced and how we solved them | [lessons-learned.md](docs/en/lessons-learned.md) | [lessons-learned.md](docs/ar/lessons-learned.md) |
| Coming next: automatic watering and a mobile app | [roadmap.md](docs/en/roadmap.md) | [roadmap.md](docs/ar/roadmap.md) |

## Quick start

1. Wire it up as shown in [hardware.md](docs/en/hardware.md).
2. Upload `firmware/uno_sensors` to the Uno.
3. Copy `firmware/balcony_bot/secrets.example.h` to `secrets.h`, fill in your own values, and upload `firmware/balcony_bot` to the NodeMCU.
4. Set up the sheet and the Telegram group with [setup.md](docs/en/setup.md).

> 🔒 `secrets.h` holds your WiFi password, bot token and sheet key. It is listed in `.gitignore`. Never commit it.

## Roadmap

- [x] Two sensors, Telegram reminders
- [x] Buttons, Arabic/English, family group, who watered
- [x] Google Sheets logging with weather
- [ ] Statistics and watering prediction in the bot
- [ ] **Automatic watering** with pumps or valves
- [ ] **Mobile app**

Details: [roadmap.md](docs/en/roadmap.md)

## License

MIT, see [LICENSE](LICENSE).
