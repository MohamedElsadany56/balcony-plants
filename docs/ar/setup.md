<div dir="rtl">

# التركيب خطوة بخطوة

**[English](../en/setup.md)** · [رجوع للـREADME](../../README.ar.md)

## 1. Arduino IDE

1. نزّل **Arduino IDE 2**.
2. ضيف بوردات الـESP8266: من *File ← Preferences ← Additional boards manager URLs* حط اللينك ده:
   `https://arduino.esp8266.com/stable/package_esp8266com_index.json`، وبعدين نزّل **esp8266** من الـBoards Manager.
3. من الـLibrary Manager نزّل **UniversalTelegramBot** (Brian Lough) و**ArduinoJson** (Benoit Blanchon).

## 2. الأردوينو أونو

1. افتح `firmware/uno_sensors/uno_sensors.ino`.
2. اختار البوردة **Arduino Uno**، وارفع الكود.
3. افتح الـSerial Monitor على **9600**. المفروض تشوف حاجة زي كده:

```
=== Uno sensor reader ===
Plug 1: sensor awake at 0x20
Plug 0: sensor awake at 0x7
M,360,288
```

الحساس ممكن يرد على أي عنوان، والأونو بيلاقيه لوحده.

## 3. بوت تليجرام

1. في تليجرام كلّم **@BotFather**: ابعت `/newbot`، واختار اسم، وانسخ الـ**توكن**.
2. هات الـid بتاعك (مثلاً من **@userinfobot**). ده رقم **الأدمن**.
3. علشان زراير القايمة تشتغل في الجروب: في @BotFather ابعت `/setprivacy`، واختار البوت، وبعدين **Disable**.

## 4. شيت جوجل

1. اعمل شيت جديد من [sheets.new](https://sheets.new)، وسمّيه مثلاً `Balcony Plants`.
2. ادخل على *Extensions ← Apps Script*، وامسح الكود اللي موجود، والزق `google-sheets/Code.gs`.
3. غيّر `SECRET` اللي فوق لكلمة سر طويلة من اختيارك، واعمل Save.
4. اختار `setup` من القايمة اللي جنب **Run**، ودوس **Run**، ووافق على الصلاحيات. لو ظهرلك "Google hasn't verified this app"، دوس *Advanced ← Go to … (unsafe)*، لأن السكريبت بتاعك انت.
5. دوس *Deploy ← New deployment*، ومن ⚙️ اختار *Web app*. **Execute as: Me**، و**Who has access: Anyone**. دوس Deploy وانسخ الـ**Web app URL**.
6. اختبره: افتح اللينك في المتصفح، والمفروض تشوف `"Balcony logger is running"`. وفي الشيت اعمل Reload، وبعدين *Balcony ← Add a test reading*.

> لو غيّرت السكريبت بعدين، ادخل على *Deploy ← Manage deployments ← ✏️ ← New version*، علشان اللينك يفضل زي ما هو.

## 5. الـNodeMCU

1. انسخ `firmware/balcony_bot/secrets.example.h` باسم `firmware/balcony_bot/secrets.h` واملاه:

```cpp
const char* WIFI_SSID = "اسم الواي فاي";
const char* WIFI_PASS = "باسورد الواي فاي";
#define BOT_TOKEN "التوكن من BotFather"
#define CHAT_ID   "رقم حسابك في تليجرام (الأدمن)"
const char* OTA_PASS  = "باسورد الرفع من الواي فاي";
const char* SHEET_URL = "لينك الـWeb app";
const char* SHEET_KEY = "نفس الـSECRET اللي في Code.gs";
```

   اتأكد من علامات التنصيص: كل قيمة بتبدأ وبتخلص بـ`"`.

2. اختار البوردة **NodeMCU 1.0 (ESP-12E Module)**، وارفع الكود بسلك الـUSB أول مرة.
3. افتح الـSerial Monitor على **74880**. كل دقيقة هيكتب حاجة زي كده:

```
Uno 355 288 | heap 29496, biggest block 18536 | sheet queue 0
```

4. المرات الجاية تقدر ترفع من الواي فاي: اختار البورت **balcony-bot**، واكتب `OTA_PASS`.

## 6. جروب العيلة

1. اعمل جروب في تليجرام، وضيف فيه البوت والعيلة.
2. من حسابك انت (الأدمن)، ابعت **`/setgroup`** جوه الجروب. كده التنبيهات هتيجي فيه.
3. اختار اللغة لما البوت يسألك (🇪🇬 عربي / 🇬🇧 English). وتقدر تغيّرها بعدين من ⚙️ الإعدادات.

## 7. المعايرة

الرقم **بيزيد** كل ما التربة تبقى مبلولة أكتر، وكل حساس ليه رقم أساسي خاص بيه. اعمل معايرة لكل منطقة لوحدها:

1. لما التربة تبقى ناشفة ومحتاجة مية فعلاً: ⚙️ الإعدادات ← 📏 المعايرة ← **دي ناشفة**.
2. اسقي، واستنى ربع ساعة، ودوس **دي مبلولة**.

وتقدر تظبط بدقة من 🎚 حدود التنبيه (±10 أو ±50، وبعدين 💾 حفظ).

</div>
