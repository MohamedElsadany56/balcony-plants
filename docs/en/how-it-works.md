# How the software works

**[العربي](../ar/how-it-works.md)** · [Back to README](../../README.md)

## Arduino Uno: `firmware/uno_sensors`

- **Two buses.** The big pots sensor is on the Uno's built-in I2C (A4/A5). The shelves sensor is on a software I2C (D6/D7) that waits while the sensor holds the clock line ("clock stretching").
- **Restart = I2C mode.** The sensor only enters I2C mode if it sees bus traffic while it starts up. So the Uno switches the sensor off (power pin and both lines low) for 1 second, switches it on, and looks for it on every address until it answers. Then it keeps "knocking" (writing register `0x07`, the firmware version, which does not start a measurement) until 10 seconds after power-on.
- **Reading.** Write register `0x00` to start a measurement, leave the bus **completely idle for 1.5 s**, then read 2 bytes. Up to 3 tries. If a sensor still fails, the Uno restarts it once.
- **Output.** Every 10 s: `M,<shelves>,<big pots>` on D3 (to the NodeMCU) and on USB. `-1` means no answer.

## NodeMCU: `firmware/balcony_bot`

### Watering logic (checked every minute)

```mermaid
stateDiagram-v2
    [*] --> OK
    OK --> NEED: below alarm level for 30 min
    NEED --> OK: back above alarm + 5
    OK --> WATERED: rise of 30 in 10 min, or the I watered button
    NEED --> WATERED: same
    WATERED --> OK: after 15 min, "after" reading is logged
```

- **Watering is detected** when the reading rises by at least 30 compared with the lowest value of the last 10 minutes. There is one event per zone per hour.
- **Who watered:** if the sensor noticed it, the bot asks in the group and shows **🙋 I watered it**. The first person to press it is recorded. If someone pressed **💧 I watered** first, their name is used. The question closes after 2 hours, and then the sheet says `Unknown`.
- **Too little water:** 15 minutes after watering, if the reading is still below the "wet" level, the message says to add half the amount again.

### Notification rules

| Rule | Value |
|---|---|
| Below the alarm level before the first reminder | 30 minutes |
| Repeats | after 1 hour, then after 3 hours |
| Reminders per zone per day | at most 3 |
| Quiet hours (no messages) | 23:00 to 07:00 (changeable) |
| Sensor down before a fault message | 30 minutes |
| Uno link down before a fault message | 15 minutes |
| Fault messages per sensor | at most one every 6 hours |
| Automatic messages per hour | at most 6 |

Levels (⚙️ Settings → 🔔 Notifications):
- **All:** reminders, faults, recovery messages and a daily summary at 21:00.
- **Important:** reminders and long faults.
- **Quiet:** only the first reminder.

When both zones need water around the same time, they share one message. Messages are **edited in place**: when a zone is watered, its line changes to "✅ watered at 16:15 — by Ahmed" instead of the bot sending a new message.

### Telegram interface

- **Menu keyboard:** 📊 Status · 💧 I watered · ⏰ Snooze · ⚙️ Settings · ❓ Help
- **Settings (admin only):** 🎚 Alarm levels (±10/±50 and 💾 Save) · 📏 Calibrate (dry now / wet now) · 🔔 Notifications · 🌐 Language
- **Snooze:** 30 min · 1 h · 3 h · tomorrow morning · cancel
- **Typed commands** still work: `/status /snooze /settings /menu /help`, and for the admin `/setgroup /unsetgroup /alarm 1 330 /wet 1 420 /test`.
- Settings are saved in flash (EEPROM), so they survive restarts.

### Google Sheets logging

The NodeMCU POSTs JSON to the Apps Script web app: `{"key": SHEET_KEY, "items": [...]}`.

| Item type | When | Sheet tab |
|---|---|---|
| `reading` | every hour, on the hour | Readings |
| `watering` / `watering_update` | at watering, then "after" 15 min later, and the name | Waterings |
| `alert` / `alert_update` | each reminder, then minutes until watered | Alerts |
| `fault_start` / `fault_end` | outages of 30 min or more | Sensor Faults |

- Rows wait in memory (up to 20) while the internet is down, and are sent 6 at a time.
- Google answers a successful POST with a **302 redirect**, which the board counts as delivered.
- The script adds the **temperature and humidity in Sadat City** from Open-Meteo, and builds the **Daily Summary** (min, max, average, drying per day, waterings, who watered, temperature, sensor uptime) when the first reading of a new day arrives.

### Memory

The ESP8266 has about 80 KB of RAM. To stay safe, the code:
- asks Telegram for smaller TLS buffers (`probeMaxFragmentLength`), which saves about 12 KB;
- closes the Telegram connection before it opens the Google one, so only one TLS connection is open at a time;
- keeps all texts in flash (`F()`).

It prints free memory every minute (`heap`, `biggest block`).
