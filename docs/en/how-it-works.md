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

Each read is attempted up to three times, and a sensor that still fails is restarted once. Every 10 s the Uno sends `M,<shelves>,<big pots>` on D3 (SoftwareSerial, 9600 baud) and on USB. `-1` means the sensor did not answer.

## NodeMCU: `firmware/balcony_bot`

### Data pipeline

```mermaid
flowchart LR
    A["Uno line<br/>every 10 s"] --> B["Minute value<br/>median of ~6 samples"]
    B --> C["Smooth value<br/>median of last 5 minutes"]
    C --> D{"Sudden change?"}
    D -- "no" --> E["Trusted value"]
    D -- "yes, came back" --> F["Outlier<br/>counted, ignored"]
    D -- "yes, persisted" --> E
    E --> G["Hourly median<br/>→ Google Sheets"]
    C --> H["Watering detection"]
    E --> I["Alarms and forecast"]
```

| Stage | Rate | Purpose |
|---|---|---|
| Raw line from the Uno | every 10 s | |
| Minute value | every minute | The median of about 6 samples removes single bad readings |
| Smooth value | every minute | The median of the last 5 minute values removes short spikes |
| Trusted value | every minute | The value after outliers are removed. All alarms, percentages and forecasts use it |
| Sheet row | every hour | The median of the hour's trusted values, plus the number of outliers in that hour |

### Outliers
Soil dries slowly, at most a few points per hour, so a sudden change is suspicious. A change is sudden when it exceeds max(15, 8 % of the zone's range) relative to the trusted value.

- **It comes back** to the previous level: the episode is recorded as an outlier. The trusted value was held throughout, so the outlier never reaches the alarms, the forecast or the sheet.
- **A sudden rise persists** for 45 minutes, or the watering detector confirms it: it is accepted.
- **A sudden drop persists** for 6 hours: it is accepted as a new level, for example after a sensor was moved.

### Moisture percentage and calibration
Each zone has two reference points:

- **0 %:** the reading with the sensor in the air (`/calair`).
- **100 %:** the reading right after a thorough watering (`/calwet`).

The moisture percentage is linear between them. The alarm threshold is set as a percentage (35 % by default).

### Watering detection (strict)
A watering is recorded only when the sensor confirms it, and all of these must hold:

1. The smooth value rises at least **max(25, 12 % of the zone's range)** above the median of the hour that ended 20 minutes earlier.
2. It ends at least half of that above the **highest level of the previous 4 hours**. A value returning after a dip is therefore not a watering.
3. It stays up for **10 minutes**.

After a confirmed watering, the zone is locked for 3 hours, and the "after" reading is taken 30 minutes later.

### Attribution
- **I watered** (button or `/watered`) opens a claim. The name is recorded only if the sensor confirms a watering **within 60 minutes** of the press. A rise that began up to 30 minutes before the press also counts. Otherwise the message changes to "not recorded".
- **I watered it** (button or `/me`) is accepted for **2 hours** after a confirmed watering.
- **`/addwater`** lets the administrator record a watering by hand (for example `/addwater both 16:05`). It is logged as `manual` and resets the forecast.

### Forecast
After each watering, the drying rate is estimated from the median of the first and last six hourly values (at least 12 hours of data). The bot then works out when the zone will reach its alarm threshold, and sends a heads-up **one or two days before** (configurable). One heads-up is sent per drying cycle.

### Notification policy

| Rule | Value |
|---|---|
| Time below the threshold before the first reminder | 30 min |
| Follow-up reminders | after 1 h, then after 3 h |
| Reminders per zone per day | 3 |
| Forecast heads-up | off, 1 day or 2 days before |
| Quiet hours | 22–08, 23–07, 00–09 or none |
| Sensor outage before a fault is reported | 30 min |
| Uno link outage before a fault is reported | 15 min |
| Fault reports per sensor | 1 every 6 h |
| Automatic messages per hour | 6 |

There is no automatic daily summary. Messages are **edited in place**: once a zone is watered, its line changes to "watered at about 16:15 — by Ahmed".

### Telegram interface
Every button has a typed equivalent, and the commands are registered in Telegram's "/" menu. Zones are `1` (shelves) and `2` (big pots).

| Button | Command |
|---|---|
| Status | `/status` |
| I watered | `/watered 1`, `/watered 2`, `/watered both` |
| I watered it | `/me` |
| Snooze | `/snooze 30`, `60`, `180`, `tomorrow`, `off` |
| Settings | `/settings` |
| Alarm level / | `/alarm 1 35` |
| Sensor in the air = 0 % | `/calair 1` |
| Just watered = 100 % | `/calwet 1` |
| Heads-up | `/forecast 0`, `1`, `2` |
| Dry reminder | `/remind on`, `/remind off` |
| Fault messages | `/faults on`, `/faults off` |
| Quiet hours | `/quiet 1` … `/quiet 4` |
| Language | `/lang ar`, `/lang en` |
| (administrator) | `/debug`, `/addwater`, `/setgroup`, `/unsetgroup` |

Settings are administrator-only and take effect immediately. They are stored in flash, together with the time and person of the last watering in each zone.

### Data logging

| Item type | Sent | Tab |
|---|---|---|
| `reading` | every hour, on the hour | Readings (with outlier counts) |
| `watering`, `watering_update` | at the event, then the "after" value and the name | Waterings |
| `alert`, `alert_update` | each reminder or heads-up, then minutes until watering | Alerts |
| `fault_start`, `fault_end` | outages of 30 min or longer | Sensor Faults |

- After a restart, the bot asks the sheet for the **last 72 hourly readings** (`want: "history"`). The forecast therefore does not start from zero.
- Rows wait in RAM (up to 12) while the network is down, and are sent 4 per request, but only while nobody is using the bot.

### Reliability
- **Memory:** every text is stored in flash, the EEPROM buffer is released after each write, and Google is contacted only when at least 18 KB of contiguous memory is free.
- **Safe restart:** after repeated low memory or repeated sheet failures, the queue is saved to flash, the board restarts, and the queue is sent first, before Telegram connects.
- **Maintenance restart:** every 3 days at 04:30, only when nothing is pending.
- **WiFi:** if the connection drops, readings keep being processed and queued, the board reconnects every minute, and it restarts after 30 minutes offline.
- `/debug` shows uptime, free memory, WiFi, history status, raw, smooth and trusted values, outliers and the sheet queue.
