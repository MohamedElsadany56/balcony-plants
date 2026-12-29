# Technical findings

**[العربية](../ar/lessons-learned.md)** · [Back to README](../../README.md)

This document records the non-obvious behaviour I discovered while building the system. None of it is in the sensor's product listing, and most of it took careful measurement to pin down. Each entry gives the observation, the cause I identified, and the design decision that followed.

## The HW-824 sensor

### 1. The sensor is a Chirp clone, and its ISP header is also its I2C port
**Observation:** the board has no labelled I2C pins, only a 6-pin header.
**Finding:** the HW-824 is a clone of the open-source *Chirp* plant watering alarm. Its ATtiny firmware reuses the ISP programming header for I2C: **MOSI = SDA** (pin 4) and **SCK = SCL** (pin 3), with VCC on pin 2 and GND on pin 6.
**Decision:** I connect to the ISP header, and I documented the pinout in [hardware.md](hardware.md).

### 2. I2C mode is chosen only at power-on
**Observation:** a sensor that was powered before the Uno started never answered, while a freshly powered one sometimes did.
**Finding:** the firmware decides its operating mode during start-up. It enters I2C mode only if it sees bus activity in roughly the first 1–9 seconds. Otherwise it stays in its stand-alone "chirp" mode for good.
**Decision:** I power each sensor from a **GPIO pin** (D8, D9) instead of the 5 V rail. To restart a sensor, the Uno holds VCC, SDA and SCL low for one second, so no power reaches it through the bus lines. It then restores power and keeps generating bus traffic until the sensor responds. The same routine runs automatically whenever a sensor stops answering.

### 3. The address acknowledges before the sensor is ready
**Observation:** the sensor acknowledged its address almost immediately after power-on, but the first readings were invalid.
**Finding:** acknowledging its address and producing valid data are two separate stages. Valid measurements are available only about **10 seconds** after power-on.
**Decision:** after the first acknowledgement I keep the sensor in I2C mode by "knocking" until the 10-second mark, and only then read.

### 4. Not every register is safe as a keep-alive
**Observation:** using register `0x00` as the keep-alive produced false acknowledgements, and a bus scan reported a device on every address.
**Finding:** writing register `0x00` **starts a measurement** that takes about one second, and any bus traffic during that time corrupts the sensor's I2C state machine.
**Decision:**
- The keep-alive writes register `0x07` (firmware version), which does **not** trigger a measurement.
- After starting a measurement, the bus stays **completely idle for 1.5 s** before the result is read.

### 5. Clock stretching exceeds the AVR `Wire` timeout
**Observation:** intermittent `endTransmission` error 5 (timeout) and `-1` readings.
**Finding:** the sensor holds SCL low (clock stretching) for longer than the default timeout of the AVR `Wire` library (25 ms).
**Decision:** `Wire.setWireTimeout(1000000, true)` (1 s) on the hardware bus. The software bus waits up to 2 s for SCL to be released.

### 6. Changing the I2C address is unreliable and can fail silently
**Observation:** both sensors ship at address `0x20`. Writing a new address (register `0x01`, then reset with `0x06`) appeared to have no effect after a power cycle. Later, one sensor stopped answering altogether, even though power, continuity and short-circuit tests all passed.
**Finding:** a scan of **all 127 addresses** right after a power cycle showed that the "dead" sensor was answering at `0x07`. One of the earlier address writes had taken effect, at an address I had not expected. Writing it back to `0x20` did not take effect.
**Decisions:**
- I abandoned address changes and gave **each sensor its own bus**: the Uno's hardware I2C on A4/A5, and a software I2C with clock-stretching support on D6/D7.
- The Uno now **discovers each sensor's address** on every restart, so the system works whichever address a sensor reports.
- The scan is kept as a diagnostic tool: [address_scan.ino](../../firmware/tools/address_scan/address_scan.ino).

### 7. Raw readings are not comparable between sensors
**Observation:** two sensors in the same air read about 356 and 287.
**Finding:** every unit has its own baseline, because of component tolerances and possibly different firmware builds. The raw value only means something relative to the same sensor.
**Decision:** each zone has its own alarm threshold and "wet" threshold, and I added one-tap calibration to the bot (*dry now* / *wet now*).

## Power

### 8. One sensor produces long, reversible dips
**Observation:** in the logged data, the shelves sensor repeatedly dropped by 20–60 points for one to three hours and then returned to exactly its previous level. The big pots sensor did not. Every real watering was preceded by a slow decline, never by a step.
**Finding:** these dips are not changes in soil moisture. Soil dries at a few points per hour at most, while the dips appear within minutes. The most likely cause is temperature or sun acting on that sensor's electronics. The return from a dip looked exactly like a watering, and it produced a false watering event.
**Decisions:**
- **Outlier handling:** a sudden change (more than max(15, 8 % of the range)) holds the last trusted value. If the reading returns, the episode is counted as an outlier and never reaches the alarms, the forecast or the sheet.
- **Watering rule:** a rise must also exceed the highest level of the previous 4 hours, so a recovery from a dip cannot count as a watering.
- With this protection in place, I lowered the threshold from 40 to max(25, 12 %), because a real watering of the big pots raised the reading by only 30.

### 9. A USB-powered board can back-feed the sensor rail
**Observation:** the Uno switched a sensor's power pin off, yet the sensor kept running, so the restart in finding 2 had no effect.
**Finding:** the NodeMCU's Vin pin was tied to the shared 5 V rail. Its own USB supply back-fed the rail and kept the sensors powered regardless of the Uno's pins.
**Decision:** each board has its own supply and **only GND is shared**. Any design that relies on power-cycling a peripheral has to check every path power can take to reach it.

## ESP8266 firmware

### 10. TLS memory is the limiting resource
**Observation:** after I added Google Sheets logging, the NodeMCU rebooted repeatedly, and the serial log showed `last failed alloc call ... (3080)`.
**Finding:** one BearSSL connection with default buffers needs more than 20 KB of heap. Together with the Telegram response buffer, the JSON documents and the logging queue, that is more than the ESP8266 has left once WiFi is running.
**Decisions:**
- I ask each server for **TLS Maximum Fragment Length** negotiation (`probeMaxFragmentLength`) and use smaller buffers when the server supports it. Telegram does, which saves about 12 KB.
- **Only one TLS connection is open at a time:** the Telegram connection is closed before the Google request.
- The logging queue was limited in size, and all texts are kept in flash (`F()`) (see finding 13).
- The firmware prints free heap and the largest free block every minute.

### 11. Arabic text doubles the buffer requirements
**Finding:** Arabic characters take 2 bytes each in UTF-8. Telegram updates for button presses also include the full text and keyboard of the message the button belongs to. With the library's default 1500-byte limit, such updates could fail to parse, and an update that is never parsed is never acknowledged.
**Decision:** I raised `maxMessageLength` to 3000 bytes, kept message texts short, and edit messages in place instead of sending long new ones.

### 12. Arduino's automatic prototypes break custom types
**Observation:** `'Item' does not name a type` in code that was correct.
**Finding:** the Arduino build inserts function prototypes before the first function definition. If a `struct` is declared after that point, the prototypes that use it come before the type exists.
**Decision:** all `struct` and `enum` declarations come before the first function in the sketch.

### 13. Constant strings and library buffers quietly consume RAM
**Observation:** after the typed commands were added, every request to Google failed with `HTTP -1`, while Telegram kept working.
**Finding:** the largest free block of heap had dropped from about 18 KB to 13.7 KB. The Google connection needs a single contiguous block of about 17 KB, because Google does not negotiate a smaller TLS fragment. Two sources of RAM use were invisible in the code: string literals stored in RAM (the Arabic command descriptions alone took 1.3 KB), and the `EEPROM` library, which keeps a RAM copy of the whole area for as long as it is open.
**Decisions:** all constant text in flash (`F()`), `EEPROM.end()` after every write, a shorter detection window and a smaller queue, a check of the largest free block before contacting Google, and a safe restart that preserves the queue in flash.

## Cloud services

### 14. Telegram privacy mode hides menu buttons in groups
**Finding:** in groups, bots run in *privacy mode* by default and do not receive ordinary messages. Reply-keyboard buttons send ordinary messages, so they silently did nothing. Inline buttons (callback queries) are always delivered.
**Decision:** disable privacy mode with @BotFather (`/setprivacy`), then re-add the bot to the group. Every important action is also available as an inline button.

### 15. Google Apps Script answers a successful POST with a redirect
**Finding:** a web app runs `doPost` and then answers **302** with a link to the result. Following that redirect with POST can run the script a second time.
**Decision:** the firmware does not follow redirects and treats 302 as delivered. Every watering, reminder and fault carries a unique ID, so the script updates the existing row if a request arrives twice.

### 16. Redeploying an Apps Script can silently require sign-in
**Observation:** the bot's request for past readings returned **HTTP 401**.
**Finding:** the web app answers 401 when its access is no longer *Anyone*, which can happen while a new version is being deployed. Writes from the board then fail in the same way.
**Decision:** after every redeploy I check *Who has access: Anyone*. `/debug` shows the result of the history request, which makes the problem visible immediately.

## Networking

### 17. The board does not always recover from a WiFi drop
**Observation:** the sheet received no readings for a whole day, and the board could not be reached for over-the-air updates. The signal at the balcony is weak (−75 to −78 dBm).
**Finding:** relying on auto-reconnect alone, the ESP8266 sometimes stays disconnected for good.
**Decision:** while offline, the board keeps processing and queueing readings, calls `WiFi.begin()` again every minute, and restarts after 30 minutes. At start-up, it restarts if WiFi does not connect within 2 minutes.

### 18. Arduino IDE 2 cannot add a network port by hand
**Finding:** the IDE lists only the network ports that it discovers over mDNS. When discovery fails, an upload ends with `option -p: invalid integer value: '{upload.port.properties.port}'`, even though the board is reachable.
**Workarounds:** allow `mdns-discovery.exe` through the firewall, reserve the board's IP address in the router, or upload the exported binary with `espota.py -i <ip> -p 8266 --auth=<password> -f <file.bin>`.
