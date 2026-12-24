<div dir="rtl">

# التثبيت والإعداد

**[English](../en/setup.md)** · [العودة إلى الصفحة الرئيسية](../../README.ar.md)

هذه هي الخطوات التي أتّبعها لتشغيل النظام من البداية.

## 1. بيئة التطوير

1. ثبّت **Arduino IDE 2**.
2. أضف دعم ESP8266: من *File ← Preferences ← Additional boards manager URLs* أضف الرابط
   `https://arduino.esp8266.com/stable/package_esp8266com_index.json`، ثم ثبّت **esp8266** من Boards Manager.
3. ثبّت المكتبتين التاليتين من Library Manager:
   - **UniversalTelegramBot** (Brian Lough)
   - **ArduinoJson** (Benoit Blanchon)

## 2. برنامج Arduino Uno

1. افتح `firmware/uno_sensors/uno_sensors.ino` واختر اللوحة **Arduino Uno**.
2. ارفع البرنامج، ثم افتح Serial Monitor على سرعة **9600 باود**. الناتج المتوقع:

```
=== Uno sensor reader ===
Plug 1: sensor awake at 0x20
Plug 0: sensor awake at 0x7
M,360,288
```

يُكتشَف عنوان كل حساس تلقائيًا، فلا يلزم أن يكون `0x20`.

## 3. بوت تيليجرام

1. أنشئ بوتًا عبر **@BotFather** (`/newbot`) واحتفظ بـ**الرمز (token)**.
2. اعرف معرّف حسابك في تيليجرام (مثلًا عبر **@userinfobot**). هذا الحساب سيكون **المسؤول**.
3. عطّل وضع الخصوصية في المجموعات لتعمل أزرار القائمة: أرسل `/setprivacy` إلى @BotFather، واختر البوت، ثم **Disable**.

## 4. سجلّ Google Sheets

1. أنشئ جدول بيانات من [sheets.new](https://sheets.new).
2. افتح *Extensions ← Apps Script*، واستبدل الشيفرة الافتراضية بمحتوى `google-sheets/Code.gs`، ثم احفظ.
3. اضبط `SECRET` في أعلى السكريبت على سلسلة عشوائية طويلة.
4. اختر الدالة `setup` واضغط **Run**، ثم امنح الأذونات المطلوبة. سينشئ السكريبت خمس علامات تبويب: Readings وWaterings وAlerts وSensor Faults وDaily Summary.
5. انشره كتطبيق ويب: *Deploy ← New deployment ←* ⚙️ *Web app*، مع **Execute as: Me** و**Who has access: Anyone**. احتفظ بـ**رابط تطبيق الويب**.
6. تحقّق من النشر:
   - فتح الرابط في المتصفح يجب أن يعرض `"Balcony logger is running"`.
   - الأمر *Balcony ← Add a test reading* يجب أن يضيف صفًّا يتضمن درجة الحرارة.

> عند تعديل السكريبت، حدّث النشر الحالي (*Manage deployments ← ✏️ ← New version*) ليبقى الرابط كما هو.

## 5. برنامج NodeMCU

1. انسخ `firmware/balcony_bot/secrets.example.h` باسم `secrets.h` في المجلد نفسه، واملأ كل القيم:

   | الاسم | القيمة |
   |---|---|
   | `WIFI_SSID` و`WIFI_PASS` | اسم شبكة الواي فاي وكلمة مرورها |
   | `BOT_TOKEN` | الرمز الذي حصلت عليه من @BotFather |
   | `CHAT_ID` | معرّف حساب المسؤول في تيليجرام |
   | `OTA_PASS` | كلمة مرور التحديث اللاسلكي |
   | `SHEET_URL` | رابط تطبيق الويب في Apps Script |
   | `SHEET_KEY` | السلسلة نفسها المستخدمة في `SECRET` داخل السكريبت، حرفًا بحرف |

2. اختر اللوحة **NodeMCU 1.0 (ESP-12E Module)** وارفع البرنامج عبر USB في المرة الأولى.
3. افتح Serial Monitor على سرعة **74880 باود**. يظهر سطر حالة كل دقيقة:

```
Uno 355 288 | heap 29496, biggest block 18536 | sheet queue 0
```

4. بعد ذلك يمكن رفع البرنامج لاسلكيًا عبر المنفذ الشبكي **balcony-bot**.

## 6. مجموعة الأسرة

1. أنشئ مجموعة في تيليجرام، ثم أضف إليها البوت وأفراد الأسرة.
2. من حساب المسؤول، أرسل **`/setgroup`** داخل المجموعة، فتصبح التذكيرات تُرسَل إليها.
3. اختر لغة الواجهة عند ظهور الطلب (🇪🇬 العربية / 🇬🇧 English). ويمكن تغييرها لاحقًا من ⚙️ الإعدادات.

## 7. المعايرة

تزداد القيمة الخام مع ازدياد رطوبة التربة، ولكل حساس خط أساس خاص به، لذلك أعاير كل منطقة على حدة:

1. عندما تجفّ التربة إلى حدّ يستدعي الري: ⚙️ الإعدادات ← 📏 المعايرة ← **«دي ناشفة»**. يضبط ذلك حد التنبيه.
2. اسقِ النبات، وانتظر 15 دقيقة، ثم اضغط **«دي مبلولة»**. يضبط ذلك حد "الرطوبة الكافية".

ويمكن أيضًا ضبط الحدود بخطوات ±10 أو ±50 من 🎚 حدود التنبيه، ثم الحفظ بـ💾 حفظ.

</div>
