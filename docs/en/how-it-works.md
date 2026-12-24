# Software design

**[العربية](../ar/how-it-works.md)** · [Back to README](../../README.md)

## Arduino Uno: `firmware/uno_sensors`

### Buses
- **Port 0:** the hardware I2C on A4/A5 (big pots), with a 1-second timeout to allow for clock stretching.
- **Port 1:** a software I2C on D6/D7 (shelves). It is open-drain and waits up to 2 s while the sensor holds SCL low.

### Sensor restart
The restart is what puts a sensor into I2C mode:

1. Drive VCC, SDA and SCL low for 1 s, so the sensor is fully unpowered.
2. Restore power and scan addresses 1–127 until exactly one device answers. Its address is stored.
3. Keep knocking with register `0x07` (firmware version) until 10 s after power-on.

### Measurement
1. Write register `0x00` to start a measurement.
2. Leave the bus idle for 1.5 s.
3. Read 2 bytes. Invalid values (`0` or `0xFFFF`) are rejected.

Each read is attempted up to three times, and a sensor that still fails is restarted once.

### Output
Every 10 s the Uno sends `M,<shelves>,<big pots>` on D3 (SoftwareSerial, 9600 baud) and on USB. `-1` means the sensor did not answer.

## NodeMCU: `firmware/balcony_bot`

### State machine (evaluated every minute)

```mermaid
stateDiagram-v2
    [*] --> OK
    OK --> NEED: below alarm level for 30 min
    NEED --> OK: back above alarm + 5
    OK --> WATERED: rise of 30 in 10 min, or the I watered button
    NEED --> WATERED: same
    WATERED --> OK: after 15 min, "after" reading is logged
```

- **Watering detection:** the current value is compared with the lowest value of the last 10 minutes. A rise of 30 or more counts as watering. One event per zone per hour is recorded.
- **Attribution:** when the sensor detects watering, the bot asks the group with a **🙋 I watered it** button, and the first person to press it is recorded. If someone pressed **💧 I watered** beforehand, that name is used. The question closes after two hours, and otherwise the sheet records `Unknown`.
- **Adequacy check:** 15 minutes after watering, if the reading is still below the "wet" threshold, the message suggests adding half the amount again.

### Notification policy

I designed the notifications to be useful without being noisy:

| Rule | Value |
|---|---|
| Time below the threshold before the first reminder | 30 min |
| Follow-up reminders | after 1 h, then after 3 h |
| Reminders per zone per day | 3 |
| Quiet hours | 23:00–07:00 (configurable) |
| Sensor outage before a fault is reported | 30 min |
| Uno link outage before a fault is reported | 15 min |
| Fault reports per sensor | 1 every 6 h |
| Automatic messages per hour | 6 |

**Levels** (⚙️ Settings → 🔔 Notifications):
- **All:** reminders, faults, recoveries and a daily summary at 21:00.
- **Important:** reminders and long faults.
- **Quiet:** the first reminder only.

When both zones need water at about the same time, they share one message. Messages are **edited in place**: once a zone is watered, its line becomes "✅ watered at 16:15 — by Ahmed" instead of a new message being sent.

### Telegram interface

| Element | Contents |
|---|---|
| Menu keyboard | 📊 Status · 💧 I watered · ⏰ Snooze · ⚙️ Settings · ❓ Help |
| Settings (administrator only) | 🎚 Alarm levels · 📏 Calibrate · 🔔 Notifications · 🌐 Language |
| Snooze | 30 min · 1 h · 3 h · tomorrow morning · cancel |
| Text commands | `/status /snooze /settings /menu /help`, and for the administrator `/setgroup /unsetgroup /alarm /wet /test` |

Settings are stored in flash (EEPROM) and survive restarts. The language can be Arabic or English, and every text is kept in flash memory.

### Data logging

The NodeMCU sends JSON to the Apps Script web app: `{"key": SHEET_KEY, "items": [...]}`.

| Item type | Sent | Tab |
|---|---|---|
| `reading` | every hour, on the hour | Readings |
| `watering`, `watering_update` | at the event, then the "after" value 15 min later, and the name | Waterings |
| `alert`, `alert_update` | each reminder, then minutes until watering | Alerts |
| `fault_start`, `fault_end` | outages of 30 min or longer | Sensor Faults |

- Up to 20 items wait in RAM while the network is down. They are sent 6 per request.
- An HTTP **302** response counts as delivered (see [technical findings](lessons-learned.md)).
- The script adds the temperature and humidity in **Sadat City** from Open-Meteo. It builds the **Daily Summary** when the first reading of a new day arrives: minimum, maximum and average, drying rate per day, waterings, who watered, temperature, and sensor uptime.

### Memory management
- TLS Maximum Fragment Length is negotiated where the server supports it.
- Only one TLS connection is open at a time.
- All strings are in flash (`F()`).
- Free heap and the largest free block are printed every minute.
