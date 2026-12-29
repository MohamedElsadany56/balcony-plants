# Diagnostic sketches

**[العربية](README.ar.md)**

Upload these to the **Arduino Uno** and open the Serial Monitor at **9600 baud**. When you finish, upload `firmware/uno_sensors` again.

| Sketch | Purpose |
|---|---|
| `address_scan` | Power-cycles each sensor and scans all 127 I2C addresses during start-up. This is how I found a sensor whose address had silently changed to `0x07`. |
| `wiring_check` | Checks the line levels with each sensor off and on, looks for shorts between A4, A5, D6 and D7, and tests whether a sensor answers with its lines in the normal or the swapped order. |
