# Test sketches · أكواد الاختبار

Upload to the **Arduino Uno**, open the Serial Monitor at **9600**.
ارفعهم على **الأردوينو أونو** وافتح الـSerial Monitor على **9600**.

| Sketch | What it does | بيعمل إيه |
|---|---|---|
| `address_scan` | Power-cycles each sensor and scans all 127 I2C addresses. Finds a sensor whose address changed. | بيعمل restart لكل حساس ويدوّر على العناوين الـ127 كلها. بيلاقي الحساس اللي عنوانه اتغيّر. |
| `wiring_check` | Checks line levels with each sensor off/on, shorts between A4/A5/D6/D7, and whether a sensor answers with normal or swapped lines. | بيفحص الخطوط والحساس مقفول ومفتوح، والقصر بين A4/A5/D6/D7، والحساس بيرد بالخطين العاديين ولا معكوسين. |

After testing, upload `firmware/uno_sensors` again.
بعد الاختبار ارفع `firmware/uno_sensors` تاني.
