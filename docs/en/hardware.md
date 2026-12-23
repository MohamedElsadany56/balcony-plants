# Hardware: parts and wiring

**[العربي](../ar/hardware.md)** · [Back to README](../../README.md)

## Parts

| Part | Qty | Notes |
|---|---|---|
| Arduino Uno | 1 | Reads the sensors |
| NodeMCU ESP8266 (ESP-12E) | 1 | WiFi, Telegram, Google Sheets |
| HW-824 capacitive soil moisture sensor | 2 | A clone of the "Chirp" plant watering alarm, read over I2C |
| 4.7 kΩ resistors | 7 | 4 I2C pull-ups (R1, R2, R6, R7) and 3 for the voltage divider (R3, R4, R5) |
| 8-position pluggable screw terminal | 1 | Where the two sensor cables connect |
| CAT5 network cable | 2 lengths | 4 wires used per sensor |
| Breadboard (830 points) or 7×9 cm perfboard | 1 | The perfboard is the final, soldered version |
| Jumper wires | | |
| USB power supplies (5 V) | 2 | One for the Uno, one for the NodeMCU |

## The HW-824 sensor

The 6-pin header on the sensor is its programming (ISP) header, which this sensor also uses for I2C. The **square pad is pin 1**.

| Pin | Name | Use |
|---|---|---|
| 1 | MISO | not used |
| 2 | VCC | power, from a Uno pin |
| 3 | SCK | **SCL** |
| 4 | MOSI | **SDA** |
| 5 | RESET | not used |
| 6 | GND | ground |

Only the part **below the line printed on the board** goes into the soil. Keep the electronics at the top dry.

## Wiring

### Sensors to the Uno

Each sensor has its **own I2C bus**, because the sensors cannot reliably share one address (see [lessons learned](lessons-learned.md)).

| CAT5 wire | Sensor pin | Big pots sensor (plug 0) | Shelves sensor (plug 1) |
|---|---|---|---|
| White-green | 6 GND | GND | GND |
| Orange | 2 VCC | **D8** | **D9** |
| Green | 4 SDA | **A4** | **D6** |
| White-orange | 3 SCL | **A5** | **D7** |

- Pull-ups: 4.7 kΩ from A4, A5, D6 and D7 to **5 V**.
- The Uno powers each sensor from D8 or D9, so it can switch a sensor off and on again. That restart is what puts the sensor into I2C mode.
- Which zone is on which plug is set in `firmware/uno_sensors/uno_sensors.ino` (`PLUG[]`). The Uno always sends `M,<shelves>,<big pots>`.

### Uno to NodeMCU (one data wire)

The Uno talks at 5 V and the NodeMCU input takes 3.3 V, so the wire goes through a divider:

```
Uno D3 ──[R3 4.7k]──┬── NodeMCU D5
                    │
                 [R4 4.7k]
                    │
                 [R5 4.7k]
                    │
                   GND
```

5 V × 9.4k / 14.1k ≈ 3.3 V. **Uno GND and NodeMCU GND must be connected.**

### Power

- The Uno and the NodeMCU each get **their own USB power**.
- **Do not connect** the NodeMCU's **Vin** or **3V3** to the 5 V rail. That backfeeds power and stops the Uno from switching the sensors off.

## Designs

Interactive 3D designs. Download the HTML file and open it in a browser: you can rotate, zoom and filter by connection.

| Breadboard (current wiring) | Perfboard (soldered version) |
|---|---|
| ![](../../hardware/images/breadboard-top.png) | ![](../../hardware/images/perfboard-top.png) |
| [breadboard-3d.html](../../hardware/designs/breadboard-3d.html) | [perfboard-3d.html](../../hardware/designs/perfboard-3d.html) |

![Terminal close-up](../../hardware/images/breadboard-terminal.png)

Color code used on the breadboard: **green = SDA, yellow = SCL, orange = sensor power, red = 5 V, black = GND, blue = Uno D3, grey = to NodeMCU D5**.

## Weather protection

- Cover the electronics at the top of each sensor with **conformal coating**, clear nail varnish under **heat-shrink tubing**, or hot glue.
- If you use silicone, use **neutral-cure** silicone. The common kind that smells of vinegar releases acid that corrodes copper and solder.
- **Do not cover the sensing part** (below the line), but seal its **cut edges** with a thin layer of varnish so the board does not soak up water.
- Recalibrate after coating (⚙️ Settings → 📏 Calibrate).
