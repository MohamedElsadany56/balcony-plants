# Hardware

**[العربية](../ar/hardware.md)** · [Back to README](../../README.md)

This document lists the components I used, the reason behind each choice, and the complete wiring.

## Bill of materials

| Component | Qty | Role |
|---|---|---|
| Arduino Uno | 1 | Sensor acquisition and power control |
| NodeMCU ESP8266 (ESP-12E) | 1 | WiFi, Telegram, data logging |
| HW-824 capacitive soil moisture sensor | 2 | Soil moisture, one per zone |
| 4.7 kΩ resistor | 7 | Four I2C pull-ups (R1, R2, R6, R7) and a three-resistor voltage divider (R3, R4, R5) |
| 8-position pluggable screw terminal | 1 | Detachable connection for the two sensor cables |
| CAT5 cable | 2 runs | Carries the four sensor signals over a distance |
| 830-point breadboard, then 7 × 9 cm perfboard | 1 | Prototype first, then the soldered build |
| 5 V USB power supplies | 2 | Independent power for each board |

## Why I chose each component

### Arduino Uno: sensor side
- **5 V logic**, which matches the sensors and the pull-ups directly.
- **Deterministic timing.** The sensors stretch the I2C clock for long periods, and the second bus is bit-banged in software. On the Uno nothing interrupts this, while on the ESP8266 the WiFi stack and the watchdog would interfere with long blocking waits.
- **Plenty of GPIO.** I power each sensor from its own pin (D8, D9) so the firmware can switch it off and on. This turned out to be essential (see [technical findings](lessons-learned.md)).
- **Separation of concerns.** If the network side crashes or reboots, sensor acquisition keeps running.

### NodeMCU ESP8266: connectivity side
- Built-in WiFi with enough flash for TLS (Telegram and Google both require HTTPS).
- Support for **over-the-air updates**, so I can update the firmware without unplugging anything.
- Low cost, and well supported by the Arduino ecosystem.

### HW-824 capacitive sensor
- **Capacitive, not resistive.** There is no exposed metal in the soil, so the probe does not corrode the way two-prong resistive probes do.
- **Digital I2C output.** The reading is produced on the sensor board and sent as a number. Unlike an analog voltage, it is not degraded by the length of the cable.
- It is a clone of the open-source *Chirp* plant watering alarm, so its protocol is documented.

### 4.7 kΩ pull-up resistors
I2C lines are **open-drain**: devices only pull a line low, and a resistor must pull it back high. The value is a trade-off:

| Consideration | Effect of a lower value | Effect of a higher value |
|---|---|---|
| Rise time (signal edges) | Faster, cleaner edges | Slower edges, which a long cable makes worse |
| Current when a line is low | More current through the sensor's output | Less current |

- **Current:** 5 V ÷ 4.7 kΩ ≈ **1.06 mA**, well below the **3 mA** limit that the I2C specification sets for standard mode.
- **Edges:** the CAT5 cable adds capacitance to each line. 4.7 kΩ keeps the edges clean at 100 kHz on the hardware bus and with a wide margin on the slower software bus (about 20 kHz).
- **Why not the Uno's internal pull-ups:** at roughly 20–50 kΩ they are too weak for a cable run, and the edges become too slow.

4.7 kΩ is the standard value for 100 kHz I2C at 5 V, so it was the natural choice.

### Voltage divider (three 4.7 kΩ resistors)
The Uno transmits at 5 V, but the ESP8266 inputs are rated for 3.3 V. The divider scales the signal by 2/3:

```
Uno D3 ──[R3 4.7k]──┬── NodeMCU D5
                    │
                 [R4 4.7k]
                    │
                 [R5 4.7k]
                    │
                   GND
```

V<sub>out</sub> = 5 V × 9.4 kΩ ÷ 14.1 kΩ ≈ **3.33 V**.

- Using **the same value** as the pull-ups means only one resistor type in the whole build.
- The total of 14.1 kΩ draws only about 0.35 mA and is still low enough for clean 9600-baud edges.
- The link is **one-way** (Uno → NodeMCU), so a resistive divider is enough and no level shifter is needed.

### CAT5 cable
- Eight conductors in **twisted pairs**, cheap and easy to find.
- I paired each signal with a supply line: **green / white-green = SDA / GND**, and **orange / white-orange = VCC / SCL**. Twisting SDA with ground reduces crosstalk between SDA and SCL over the cable run.

### Pluggable screw terminal
The sensors can be disconnected and replaced without soldering, and both cables land in one clearly labelled place.

### Separate power supplies
The Uno and the NodeMCU are powered independently, and **only GND is shared**. When the NodeMCU's Vin was tied to the 5 V rail, its USB supply back-fed the rail and kept the sensors powered even when the Uno switched them off.

## The HW-824 connector

The 6-pin header on the sensor is its ISP programming header, which the firmware also uses for I2C. **Pin 1 is the square pad.**

| Pin | Signal | Use |
|---|---|---|
| 1 | MISO | Not used |
| 2 | VCC | Power, from a Uno GPIO pin |
| 3 | SCK | **SCL** |
| 4 | MOSI | **SDA** |
| 5 | RESET | Not used |
| 6 | GND | Ground |

Only the section **below the printed line** goes into the soil.

## Wiring

### Sensors to the Arduino Uno

Each sensor has its own I2C bus (the reason is explained in [technical findings](lessons-learned.md)).

| CAT5 wire | Sensor pin | Big pots sensor (port 0) | Shelves sensor (port 1) |
|---|---|---|---|
| White-green | 6 · GND | GND | GND |
| Orange | 2 · VCC | **D8** | **D9** |
| Green | 4 · SDA | **A4** (hardware I2C) | **D6** (software I2C) |
| White-orange | 3 · SCL | **A5** (hardware I2C) | **D7** (software I2C) |

- Pull-ups: 4.7 kΩ from A4, A5, D6 and D7 to **5 V**.
- The zone-to-port mapping is set by `PLUG[]` in `firmware/uno_sensors/uno_sensors.ino`. The Uno always reports `M,<shelves>,<big pots>`.

### Arduino Uno to NodeMCU

| From | To | Through |
|---|---|---|
| Uno D3 (TX) | NodeMCU D5 (RX) | The voltage divider above |
| Uno GND | NodeMCU GND | Direct |

### Power

- Each board is powered from its own 5 V USB supply.
- NodeMCU **Vin** and **3V3** are **not** connected to the 5 V rail.

## Designs

The interactive 3D designs open in any browser and let you rotate, zoom and isolate a single net.

| Breadboard (current wiring) | Perfboard (soldered build) |
|---|---|
| ![](../../hardware/images/breadboard-top.png) | ![](../../hardware/images/perfboard-top.png) |
| [breadboard-3d.html](../../hardware/designs/breadboard-3d.html) | [perfboard-3d.html](../../hardware/designs/perfboard-3d.html) |

![Terminal block detail](../../hardware/images/breadboard-terminal.png)

Wire colour convention: **green = SDA, yellow = SCL, orange = sensor power, red = 5 V, black = GND, blue = Uno D3, grey = NodeMCU D5**.

## Environmental protection

- I protect the electronics at the top of each sensor with **conformal coating**, or clear varnish under **heat-shrink tubing**. Hot glue also works and can be removed later.
- If silicone is used, it must be **neutral-cure**. Acetoxy silicone (the kind that smells of vinegar) releases acetic acid that corrodes copper and solder.
- The sensing section stays uncoated, because coating it would change the readings. I only seal its **cut edges**, so the fibreglass does not absorb water over time.
- After coating, I recalibrate each zone from the bot (⚙️ Settings → 📏 Calibrate).
