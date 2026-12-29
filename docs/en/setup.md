# Installation and configuration

**[العربية](../ar/setup.md)** · [Back to README](../../README.md)

These are the steps I follow to bring the system up from scratch.

## 1. Development environment

1. Install **Arduino IDE 2**.
2. Add ESP8266 support. Under *File → Preferences → Additional boards manager URLs*, add
   `https://arduino.esp8266.com/stable/package_esp8266com_index.json`, then install **esp8266** from the Boards Manager.
3. Install these libraries from the Library Manager:
   - **UniversalTelegramBot** (Brian Lough)
   - **ArduinoJson** (Benoit Blanchon)

## 2. Arduino Uno firmware

1. Open `firmware/uno_sensors/uno_sensors.ino` and select **Arduino Uno**.
2. Upload, then open the Serial Monitor at **9600 baud**. The expected output is:
   ```
   === Uno sensor reader ===
   Plug 1: sensor awake at 0x20
   Plug 0: sensor awake at 0x7
   M,360,288
   ```
   Each sensor's address is discovered automatically, so it does not need to be `0x20`.

## 3. Telegram bot

1. Create a bot with **@BotFather** (`/newbot`) and keep the **token**.
2. Find your Telegram user ID (for example with **@userinfobot**). This account becomes the **administrator**.
3. Disable group privacy so that menu buttons work in groups: in @BotFather send `/setprivacy`, select the bot, then choose **Disable**.

## 4. Google Sheets logger

1. Create a spreadsheet at [sheets.new](https://sheets.new).
2. Open *Extensions → Apps Script*, replace the sample code with `google-sheets/Code.gs`, and save.
3. Set `SECRET` at the top of the script to a long random string.
4. Select `setup` and press **Run**, then grant the requested permissions. The script creates five tabs: Readings, Waterings, Alerts, Sensor Faults and Daily Summary.
5. Deploy it as a web app: *Deploy → New deployment →* *Web app*, with **Execute as: Me** and **Who has access: Anyone**. Keep the **Web app URL**.
6. Verify the deployment:
   - Opening the URL in a browser should return `"Balcony logger is running"`.
   - *Balcony → Add a test reading* should add a row that includes the temperature.

> When the script changes, update the existing deployment (*Manage deployments → Edit → New version*) so the URL stays the same.

## 5. NodeMCU firmware

1. Copy `firmware/balcony_bot/secrets.example.h` to `secrets.h` in the same folder and fill in every value:

   | Name | Value |
   |---|---|
   | `WIFI_SSID`, `WIFI_PASS` | WiFi network and password |
   | `BOT_TOKEN` | Token from @BotFather |
   | `CHAT_ID` | Administrator's Telegram user ID |
   | `OTA_PASS` | Password for over-the-air uploads |
   | `SHEET_URL` | Apps Script web app URL |
   | `SHEET_KEY` | Exactly the same string as `SECRET` in the script |

2. Select **NodeMCU 1.0 (ESP-12E Module)** and upload over USB the first time.
3. Open the Serial Monitor at **74880 baud**. A status line appears every minute:
   ```
   Uno 355 288 | heap 29496, biggest block 18536 | sheet queue 0
   ```
4. From then on, firmware can be uploaded over WiFi through the network port **balcony-bot**.

## 6. Family group

1. Create a Telegram group, then add the bot and the family members.
2. From the administrator account, send **`/setgroup`** inside the group. Reminders are then posted there.
3. Choose the interface language when prompted (العربية / English). It can be changed later in Settings.

## 7. Calibration

Moisture is shown as a percentage between two reference readings per zone, and every sensor has its own baseline, so I calibrate each zone separately:

1. **0 %:** hold the sensor in the air, then press Settings → the zone → **Sensor in the air now = 0%** (or send `/calair 1`).
2. **100 %:** right after a thorough watering, press **Just watered now = 100%** (or send `/calwet 1`).
3. **Alarm threshold:** set it with / in steps of 5 % (or send `/alarm 1 35`). The default is 35 %.

Every change is saved immediately. Zone `1` is the shelves and zone `2` the big pots.

> After redeploying the Apps Script, I confirm that *Who has access* is still **Anyone**. Otherwise the board receives HTTP 401, which `/debug` reports.

