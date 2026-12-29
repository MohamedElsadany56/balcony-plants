# Roadmap

**[العربية](../ar/roadmap.md)** · [Back to README](../../README.md)

## Completed

- [x] Two HW-824 sensors on independent I2C buses, with automatic recovery
- [x] Telegram bot with buttons, Arabic and English, family group and watering attribution
- [x] Notification policy: confirmation window, spaced reminders, quiet hours, fault debouncing
- [x] Google Sheets logging: readings, waterings, reminders, faults, daily summary and weather
- [x] Over-the-air firmware updates
- [x] Moisture in percent with per-zone calibration, strict watering detection and outlier filtering
- [x] Watering forecast with a heads-up 1 or 2 days before
- [x] A typed command for every button, registered in Telegram's "/" menu
- [x] Self-recovery: WiFi reconnection, memory checks, queue kept across restarts

## Next: statistics in the bot

- A `/stats` command with a weekly summary: drying rate, watering frequency and attribution.
- Taking the temperature into account in the forecast.
- An optional weekly summary.
- The Apps Script will expose these figures as JSON (`doGet`), so the bot and the mobile app use the same calculation.

## Phase 2: automatic watering

### Hardware

```mermaid
flowchart LR
    N[NodeMCU] -- "P,zone,seconds<br/>D6 → Uno D2" --> U[Arduino Uno]
    U -- D4 --> M1[MOSFET / relay 1] --> P1[Pump 1: shelves]
    U -- D5 --> M2[MOSFET / relay 2] --> P2[Pump 2: big pots]
    T[Water tank<br/>float switch] -- D10 --> U
    PS[12 V supply] --> M1 & M2
```

| Component | Purpose |
|---|---|
| Two small DC pumps, or 12 V solenoid valves where mains water is available | One per zone, with tubing and drippers |
| Two logic-level MOSFET modules or a two-channel relay module | Switching the pumps. Each pump has a **flyback diode** |
| 12 V power supply | Kept separate from the logic supplies, with its GND joined to the Uno's |
| Tank with a float switch | Prevents dry running |

- **Command link:** NodeMCU D6 (TX) → Uno D2. The Uno already defines `SoftwareSerial link(2, 3)`, so D2 is available as its receive pin. A 3.3 V high level is just above the Uno's input threshold, and a level shifter can be added if the link proves unreliable.
- **Available Uno pins:** D4, D5, D10–D13, A0–A3.

### Safety, enforced on the Uno

1. A hard **maximum run time** per command (for example 60 s), which holds even if the NodeMCU crashes.
2. A **cooldown** of one hour per zone.
3. A **daily volume limit** per zone.
4. **No pumping when the tank is empty**, with an alert.
5. **Stop on no response:** if moisture does not rise after pumping, the zone's automatic mode is suspended and an alert is sent. This catches a blocked line, an empty tank or a leak.
6. All outputs **default to off** at power-up.

### Operating modes (Settings)

| Mode | Behaviour |
|---|---|
| **Off** | Reminders only, as today |
| **Ask first** | The bot asks the group for confirmation before watering |
| **Automatic** | The bot waters and reports, for example "Big pots watered automatically (2 glasses)" |

A manual **Water now** button (5, 10 or 20 s) will be available in every mode. Pumps are calibrated in **seconds per glass**, so the watering amounts stay in glasses per pot.

### Data model changes

- The Waterings tab gains two columns: `Method` (manual, automatic or confirmed) and `Water (ml)`.
- A new `Pump Runs` tab records the zone, duration, reason and result of every run.

## Phase 3: mobile app

### Proposed stack

| Layer | Choice | Reason |
|---|---|---|
| App | **Flutter** | A single code base for Android and iOS |
| Live state and commands | **Firebase** (Realtime Database or Firestore) | Low-latency status, and a return channel for commands such as "water now" |
| Push notifications | **Firebase Cloud Messaging** | Reminders on the phone without Telegram |
| History and analytics | **The existing Google Sheet**, through an Apps Script JSON API | All the data collected so far stays usable, with no migration |
| Authentication | Firebase Authentication | Family accounts with administrator and member roles |

**MQTT** is an alternative for the live channel and is lighter on the ESP8266. Firebase gives push notifications and authentication with less custom work.

### Screens

1. **Dashboard:** a gauge per zone, its state, and the time and person of the last watering.
2. **History:** moisture over days and months, watering events, temperature.
3. **Watering:** manual confirmation, and "water now" once the pumps are installed.
4. **Insights:** drying rate, next-watering prediction, the effect of temperature.
5. **Settings:** thresholds, calibration, notifications, quiet hours and watering mode (administrator only).

### Platform considerations

- The ESP8266 is already close to its memory limit with two TLS services. Adding Firebase would likely mean moving to an **ESP32** (about four times the RAM), or using an MQTT bridge.
- An ESP32 would also provide enough GPIO to drop the Uno in a later revision.

## Future ideas

- A light sensor and an air temperature sensor on the balcony
- Rain forecasts, to skip reminders when rain is expected
- More zones, each on its own bus
- Battery and solar power
