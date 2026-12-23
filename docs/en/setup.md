# Setup, step by step

**[العربي](../ar/setup.md)** · [Back to README](../../README.md)

## 1. Arduino IDE

1. Install **Arduino IDE 2**.
2. Add the ESP8266 boards: *File → Preferences → Additional boards manager URLs*:
   `https://arduino.esp8266.com/stable/package_esp8266com_index.json`, then install **esp8266** from the Boards Manager.
3. From the Library Manager install **UniversalTelegramBot** (Brian Lough) and **ArduinoJson** (Benoit Blanchon).

## 2. Arduino Uno

1. Open `firmware/uno_sensors/uno_sensors.ino`.
2. Board: **Arduino Uno**. Upload.
3. Open the Serial Monitor at **9600**. You should see:
   ```
   === Uno sensor reader ===
   Plug 1: sensor awake at 0x20
   Plug 0: sensor awake at 0x7
   M,360,288
   ```
   A sensor can answer on any address. The Uno finds it by itself.

## 3. Telegram bot

1. In Telegram, talk to **@BotFather**: `/newbot`, choose a name, and copy the **token**.
2. Get your own user id (for example from **@userinfobot**). This is the **admin** id.
3. So that the menu buttons also work in a group: in @BotFather send `/setprivacy`, choose the bot, then **Disable**.

## 4. Google Sheet

1. Create a new sheet at [sheets.new](https://sheets.new), for example `Balcony Plants`.
2. *Extensions → Apps Script*. Delete the sample code and paste `google-sheets/Code.gs`.
3. Change `SECRET` near the top to a long password of your own. Save.
4. Choose `setup` next to **Run** and press **Run**. Allow the permissions. If you see "Google hasn't verified this app", press *Advanced → Go to … (unsafe)*: it is your own script.
5. *Deploy → New deployment →* ⚙️ *Web app*. **Execute as: Me**, **Who has access: Anyone**. Press Deploy and copy the **Web app URL**.
6. Test: open the URL in a browser. You should see `"Balcony logger is running"`. In the sheet, reload, then *Balcony → Add a test reading*.

> When you change the script later, use *Deploy → Manage deployments → ✏️ → New version* so the URL stays the same.

## 5. NodeMCU

1. Copy `firmware/balcony_bot/secrets.example.h` to `firmware/balcony_bot/secrets.h` and fill it in:
   ```cpp
   const char* WIFI_SSID = "your WiFi name";
   const char* WIFI_PASS = "your WiFi password";
   #define BOT_TOKEN "token from BotFather"
   #define CHAT_ID   "your Telegram user id (admin)"
   const char* OTA_PASS  = "password for uploading over WiFi";
   const char* SHEET_URL = "Web app URL";
   const char* SHEET_KEY = "the same SECRET as in Code.gs";
   ```
   Check the quotes: every value starts and ends with `"`.
2. Board: **NodeMCU 1.0 (ESP-12E Module)**. Upload with the USB cable the first time.
3. Serial Monitor at **74880**. Every minute it prints something like:
   ```
   Uno 355 288 | heap 29496, biggest block 18536 | sheet queue 0
   ```
4. Later uploads can go over WiFi: choose the network port **balcony-bot** and type `OTA_PASS`.

## 6. Family group

1. Create a Telegram group, then add the bot and the family.
2. As the admin, send **`/setgroup`** inside the group. Reminders now go there.
3. Choose the language when the bot asks (🇪🇬 عربي / 🇬🇧 English). You can change it later in ⚙️ Settings.

## 7. Calibration

The raw number goes **up** as the soil gets wetter, and every sensor has its own baseline. Calibrate each zone separately:

1. When the soil is dry and really needs water: ⚙️ Settings → 📏 Calibrate → **dry now**.
2. Water, wait 15 minutes, then press **wet now**.

You can also fine-tune with 🎚 Alarm levels (±10 / ±50, then 💾 Save).
