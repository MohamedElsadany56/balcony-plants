# Diagnostic sketches

Upload these to the **Arduino Uno** and open the Serial Monitor at **9600 baud**. When you finish, upload `firmware/uno_sensors` again.

| Sketch | Purpose |
|---|---|
| `address_scan` | Power-cycles each sensor and scans all 127 I2C addresses during start-up. This is how I found a sensor whose address had silently changed to `0x07`. |
| `wiring_check` | Checks the line levels with each sensor off and on, looks for shorts between A4, A5, D6 and D7, and tests whether a sensor answers with its lines in the normal or the swapped order. |

---

<div dir="rtl">

# برامج التشخيص

ارفع هذه البرامج إلى **Arduino Uno** وافتح Serial Monitor على سرعة **9600 باود**. وبعد الانتهاء، ارفع `firmware/uno_sensors` مرة أخرى.

| البرنامج | الغرض |
|---|---|
| `address_scan` | يعيد تشغيل كل حساس ويفحص عناوين I2C الـ127 كلها أثناء الإقلاع. وبهذه الطريقة اكتشفتُ حساسًا تغيّر عنوانه إلى `0x07` دون أن ألاحظ. |
| `wiring_check` | يفحص مستويات الخطوط والحساس مطفأ ثم مشغَّل، ويكشف القِصر بين A4 وA5 وD6 وD7، ويختبر هل يستجيب الحساس والخطوط بترتيبها الطبيعي أم معكوسة. |

</div>
