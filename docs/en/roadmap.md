# Roadmap: automatic watering and a mobile app

**[العربي](../ar/roadmap.md)** · [Back to README](../../README.md)

## Done

- [x] Two HW-824 sensors on the Arduino Uno, each on its own I2C bus, restarted automatically
- [x] NodeMCU Telegram bot: buttons, Arabic/English, family group, who watered
- [x] Calm notifications: confirmation delay, spaced reminders, quiet hours, fault debounce
- [x] Google Sheets logging: hourly readings, waterings, reminders, faults, daily summary, weather
- [x] Over-the-air updates

## Next: statistics in the bot

- `/stats`: a weekly summary in Telegram (drying speed, waterings, who watered most)
- **Prediction:** "the big pots will need water tomorrow around 3 pm", from the drying speed and the temperature
- A weekly summary every Friday
- The sheet's Apps Script will return these numbers as JSON (`doGet`), so the bot and the app use the same calculation

## Phase 2: automatic watering 💧

### Hardware plan

```mermaid
flowchart LR
    N[NodeMCU] -- "P,zone,seconds<br/>D6 → Uno D2" --> U[Arduino Uno]
    U -- D4 --> M1[MOSFET / relay 1] --> P1[Pump 1: shelves]
    U -- D5 --> M2[MOSFET / relay 2] --> P2[Pump 2: big pots]
    T[Water tank<br/>float switch] -- D10 --> U
    PS[12 V supply] --> M1 & M2
```

| Part | Notes |
|---|---|
| 2 small DC pumps (or 12 V solenoid valves if there is a tap) | One per zone, with tubing and drippers |
| 2 logic-level MOSFET modules or a 2-channel relay module | Each with a **flyback diode** across the pump |
| 12 V power supply | Separate from the boards. **Its GND joins the Uno GND** |
| Water tank with a float switch | Stops the pumps when it is empty |

- **Control wire:** NodeMCU D6 (TX) → Uno D2. The Uno already has `SoftwareSerial link(2, 3)`, so D2 is free as its receive pin. 3.3 V is just above the Uno's HIGH threshold. Add a small level shifter if it is unreliable.
- **Free Uno pins:** D4, D5, D10–D13, A0–A3.

### Safety rules (on the Uno, not only in the bot)

1. **Maximum run time** per command (for example 60 s), enforced by the Uno even if the NodeMCU crashes.
2. **Cooldown:** no second run for the same zone within an hour.
3. **Daily water cap** per zone.
4. **Empty tank:** no pumping, and a Telegram alert.
5. **No rise = stop:** if the moisture does not rise after pumping, stop automatic watering for that zone and alert. The cause could be a blocked tube, an empty tank or a leak.
6. **Power loss:** all pumps start OFF.

### Modes (in ⚙️ Settings)

| Mode | Behaviour |
|---|---|
| **Off** | Reminders only (as today) |
| **Ask first** | "Big pots need water. Water now? ✅ / ❌" in the group |
| **Automatic** | Waters by itself, then reports: "💧 Watered big pots (2 glasses) automatically" |

Plus a manual **💧 Water now** button (5 s / 10 s / 20 s). The pumps are calibrated as **seconds per glass**, so the amounts stay "1 glass per pot" and "2 glasses per pot".

### Sheet changes

Waterings tab: new columns `Method` (manual / automatic / asked) and `Water (ml)`. A new `Pump Runs` tab will hold the zone, seconds, reason and the result.

## Phase 3: mobile app 📱

### Suggested stack

| Part | Choice | Why |
|---|---|---|
| App | **Flutter** | One code base for Android and iOS |
| Live data and commands | **Firebase** (Realtime Database or Firestore) | The NodeMCU writes the live status, the app reads it instantly, and commands ("water now") go back the same way |
| Push notifications | **Firebase Cloud Messaging** | Reminders on the phone even without Telegram |
| History and charts | **The existing Google Sheet** through an Apps Script JSON API (`doGet`) | No migration: all data collected so far stays useful |
| Sign-in | Firebase Authentication | Family members only, with admin and member roles like in the bot |

An alternative for live data is an **MQTT** broker, which is lighter on the ESP8266. Firebase is simpler for push notifications and sign-in.

### App screens

1. **Home:** both zones as gauges, the state (fine / needs water / watered), and when and by whom they were last watered.
2. **History:** moisture lines over days and months, watering markers, temperature.
3. **Water:** "I watered" (manual) and "Water now" (with pumps).
4. **Insights:** drying speed, prediction of the next watering, the effect of heat.
5. **Settings:** alarm levels, calibration, notification level, quiet hours, watering mode (admin only).

### ESP8266 notes

- Memory is tight: Telegram and Google already need careful TLS use. Adding Firebase may need the **ESP32** (about 4 times the RAM), or an MQTT bridge instead of direct Firebase.
- Moving the bot to an **ESP32** would also give more pins, so the Uno could later be dropped.

## Ideas for later

- Light sensor and a balcony temperature sensor
- Rain forecast: skip a reminder when rain is coming
- More zones (each extra sensor needs its own bus or a working address change)
- Battery and solar power
