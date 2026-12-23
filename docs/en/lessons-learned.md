# Problems we faced and how we solved them

**[العربي](../ar/lessons-learned.md)** · [Back to README](../../README.md)

These are the real problems we hit while building the system, in the order we hit them. Most of them took hours to find, so they are written down here.

## The sensor (HW-824 / Chirp clone)

### 1. The sensor ignores I2C unless it is "woken up" at power-on
**Symptom:** the sensor did not answer at all, or answered once and then stopped.
**Cause:** the firmware only enters I2C mode if it sees bus traffic during its start-up (about the first 1–9 seconds). Otherwise it stays in its stand-alone "chirp" mode.
**Fix:** the Uno powers each sensor **from a digital pin** (D8, D9). To restart a sensor it pulls the power pin and both bus lines low for 1 second, powers it again, and keeps sending traffic until the sensor answers.

### 2. Reading too soon after power-on gives `-1`
**Cause:** the sensor acknowledges its address early but only gives readings after start-up is finished (about 10 s).
**Fix:** keep knocking with register `0x07` (firmware version, which does not start a measurement) until 10 s after power-on, then read.

### 3. The bus breaks during a measurement
**Symptom:** false acknowledgements, and an I2C scan that "found" every address.
**Cause:** writing register `0x00` starts a measurement that takes about 1 s, and any traffic during it confuses the sensor. Our first "keep-alive" used register `0x00`, which made it worse.
**Fix:** after starting a measurement, leave the bus **completely idle for 1.5 s**. Knock with `0x07` instead of `0x00`.

### 4. Clock stretching vs. the Uno's I2C timeout
**Symptom:** `write error 5` and `-1` readings.
**Cause:** the sensor holds the clock line low while it works. The Uno's `Wire` library times out after 25 ms.
**Fix:** `Wire.setWireTimeout(1000000, true)` (1 s) on the hardware bus, and a software I2C that waits up to 2 s for the clock on the second bus.

### 5. Both sensors have the same address, and changing it did not work
**Cause:** both sensors come at `0x20`. Writing a new address (register `0x01`, then reset `0x06`) did not stick after a power cycle.
**Fix:** **one I2C bus per sensor**: hardware I2C on A4/A5 and software I2C on D6/D7.

### 6. One sensor "died", but had really moved to address `0x07`
**Symptom:** the second sensor never answered, in any wiring arrangement. Wiring, power and short-circuit tests all passed.
**Cause:** our earlier address-change attempts had silently changed that sensor's address to `0x07`. The code only looked at `0x20`.
**How we found it:** a sketch that scans **all 127 addresses** right after power-on ([address_scan.ino](../../firmware/tools/address_scan/address_scan.ino)).
**Fix:** the Uno now **finds each sensor's address by itself** at every restart.

### 7. Every sensor has its own baseline
**Symptom:** both sensors in the air read differently (about 356 and 287).
**Cause:** component tolerances and different firmware. This is normal.
**Fix:** a separate alarm level and "wet" level for each zone, plus calibration buttons in the bot (📏 dry now / wet now).

## Wiring and power

### 8. The NodeMCU's USB kept the sensors powered
**Symptom:** the Uno "switched off" a sensor, but it kept running, so the restart trick did not work.
**Cause:** the NodeMCU's USB power was reaching the shared 5 V rail through Vin, which backfed the sensors.
**Fix:** separate USB power for each board, and **NodeMCU Vin/3V3 not connected** to the rail. Only GND is shared.

### 9. 5 V into a 3.3 V input
**Fix:** a voltage divider (4.7k on top, 2 × 4.7k below) on the Uno D3 → NodeMCU D5 data wire.

### 10. Shorts on the soldered perfboard
**Symptom:** the multimeter beeped between 5 V and GND, then between a sensor's VCC and GND.
**Cause:** solder bridges between neighbouring pads.
**Fix:** check continuity of every rail **with the power off** before you power the board. Use the beep test only with the power disconnected, or the readings are wrong.

### 11. SDA and SCL swapped on one sensor
**Symptom:** one sensor answered only when the code swapped the two lines.
**Cause:** the jumpers behind the terminal block were in a different color order for each sensor.
**Fix:** **one color code** for both sensors: green = SDA, yellow = SCL, orange = power. Map each CAT5 wire to the same pin role.

### 12. Pull-up resistors that were not connected
**Causes:** on long breadboards, the **power rails are split in the middle**. Some resistors also sat across the centre gap, in a different half from their wire.
**Fix:** bridge the rail halves, and keep each resistor leg in the same column and the same half as its wire. A useful check: with pull-ups to 5 V, the lines stay HIGH even when the sensor is off.

## Software

### 13. The NodeMCU kept rebooting (out of memory)
**Symptom:** the bot was slow and never showed readings. The Serial Monitor showed `last failed alloc call ... (3080)` and a stack dump.
**Cause:** a TLS connection (about 23 KB) plus 4 KB Telegram buffers, the JSON documents and the sheet queue did not fit in the ESP8266's RAM.
**Fix:** smaller TLS buffers where the server allows them (`probeMaxFragmentLength` + `setBufferSizes`), only one TLS connection at a time, a smaller queue (20 rows), and a free-memory printout every minute.

### 14. `'Item' does not name a type`
**Cause:** the Arduino IDE adds function declarations at the top of the sketch, **before** the `struct` definitions they use.
**Fix:** put all `struct`/`enum` definitions before the first function in the file.

### 15. Menu buttons in a Telegram group did nothing
**Cause:** bots in groups have "privacy mode" on by default, so they do not receive plain messages, including menu button presses.
**Fix:** @BotFather → `/setprivacy` → **Disable**, then remove the bot from the group and add it again. Inline buttons work either way.

### 16. Google Apps Script answers with a redirect
**Cause:** a successful POST to an Apps Script web app returns **302**. Following the redirect with POST can run the script twice.
**Fix:** do not follow redirects, and count 302 as delivered. Waterings, alerts and faults carry an ID, so a repeat updates the same row.

### 17. Passwords in the code
**Fix:** all secrets live in `secrets.h`, which is in `.gitignore`. Only `secrets.example.h` is committed. Check the quotes in that file: a missing `"` breaks the build.

## Weather protection

### 18. Silicone can corrode the sensor
Common silicone that smells of vinegar releases acetic acid. Use **neutral-cure** silicone, conformal coating, or hot glue, only on the electronics. Seal the cut edges of the probe, and recalibrate after coating.
