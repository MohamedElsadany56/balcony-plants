/*
  balcony_bot.ino - Telegram watering reminder for a balcony, with buttons,
  Arabic/English, a family group, and logging to Google Sheets.

  Board: NodeMCU 1.0 (ESP-12E Module)
  Libraries: UniversalTelegramBot (Brian Lough), ArduinoJson (Benoit Blanchon)

  All passwords live in the secrets.h tab:
    WIFI_SSID, WIFI_PASS, BOT_TOKEN, CHAT_ID (your own Telegram id = admin),
    OTA_PASS, SHEET_URL, SHEET_KEY

  The Uno sends a line every 10 s over one wire:  M,<shelves>,<big pots>  (-1 = no answer)
    Uno D3 -> 4.7k -> NodeMCU D5 ; NodeMCU D5 -> 4.7k -> 4.7k -> GND ; GND to GND

  Family group: add the bot to the group, then the admin sends /setgroup inside
  the group. From then on reminders go to the group. Settings stay admin-only.

  Notifications:
    - A zone must stay below its alarm level for 30 minutes before the first reminder.
    - Reminders: first, then 1 hour later, then 3 hours later. At most 3 a day per zone.
    - Nothing between the quiet hours (default 23:00-07:00).
    - A sensor must be down 30 minutes (the Uno link 15 minutes) before a fault message,
      and at most one fault message per sensor every 6 hours.
    - At most 6 automatic messages per hour, whatever happens.

  Google Sheets: a reading row every hour, and watering, reminders and faults
  as they happen. Rows wait in memory (up to 40) while the internet is down.

  Upload over WiFi: choose the network port "balcony-bot" in Arduino IDE.
*/

#include <ESP8266WiFi.h>
#include <ESP8266HTTPClient.h>
#include <ArduinoOTA.h>
#include <WiFiClientSecure.h>
#include <UniversalTelegramBot.h>
#include <ArduinoJson.h>
#include <SoftwareSerial.h>
#include <EEPROM.h>
#include <time.h>
#include "secrets.h"

// ================== timing and limits ==================
const char* TZ_INFO = "EET-2EEST,M4.5.5/0,M10.5.4/24";   // Cairo
const int  RISE_RAW            = 30;    // rise in 10 minutes that counts as watering
const long LOW_CONFIRM_S       = 30 * 60;   // below alarm this long before the first reminder
const long REMIND_GAP_S[2]     = {60 * 60, 3 * 60 * 60};   // 2nd after 1 h, 3rd after 3 h
const int  MAX_ALERTS_PER_DAY  = 3;
const long SETTLE_S            = 15 * 60;   // wait after watering before reading "after"
const long ASK_WHO_S           = 2 * 60 * 60;   // how long "I watered it" stays open
const long WATER_COOLDOWN_S    = 60 * 60;   // one watering event per zone per hour
const long SENSOR_FAULT_S      = 30 * 60;
const long LINK_FAULT_S        = 15 * 60;
const long FAULT_MSG_GAP_S     = 6 * 60 * 60;
const int  MAX_AUTO_MSG_HOUR   = 6;
const int  SUMMARY_HOUR        = 21;
const unsigned long LOGIC_EVERY_MS = 60000;
const unsigned long POLL_EVERY_MS  = 2000;
const unsigned long LINK_TIMEOUT_MS = 60000;

// ================== settings (saved in flash) ==================
struct ZoneCfg { int alarmRaw; int wetRaw; };
struct Settings {
  uint32_t magic;
  ZoneCfg z[2];
  uint8_t lang;          // 0 = Arabic, 1 = English, 255 = not chosen yet
  uint8_t level;         // 0 = all, 1 = important, 2 = quiet
  uint8_t quietStart, quietEnd;
  uint8_t summary;       // daily summary on/off
  char group[24];        // family group chat id ("" = send to the admin)
};
const uint32_t MAGIC = 0xB41C0E10;
const uint32_t OLD_MAGIC = 0xB41C0E03;
Settings cfg = { MAGIC, { {330, 420}, {330, 420} }, 255, 0, 23, 7, 1, "" };
Settings draft;

// ================== state ==================
enum State { ST_OK, ST_NEED, ST_WATERED };

struct Zone {
  bool valid = false;
  int raw = -1;
  int hist[10];           // one value per minute, for watering detection
  int histN = 0;
  State state = ST_OK;
  time_t lowSince = 0;
  int alertsEpisode = 0;  // reminders sent in this dry spell
  time_t nextAlert = 0;
  char firstAlertId[16] = "";
  time_t firstAlertAt = 0;
  int alertsToday = 0;
  int wateredToday = 0;
  String whoToday;
  time_t lastWatered = 0;
  String lastBy;
  // faults
  time_t downSince = 0;
  bool faultOpen = false;
  char faultId[16] = "";
  time_t lastFaultMsg = 0;
  // hourly stats
  int validCnt = 0, recoveries = 0;
  bool wasValid = true;
  bool hadDown = false;
};
Zone zn[2];

struct Event {            // one watering
  bool active = false;
  char id[16] = "";
  time_t t = 0;
  int before = -1, after = -1;
  String by;
  bool byButton = false;
  bool settled = false;
  bool askClosed = false;
  int track = -1;         // index in tracks[]
};
Event ev[2];

struct Track {            // a Telegram message the bot keeps editing
  int msgId = 0;
  String chat;
  uint8_t mask = 0;       // zones it is about (bit 0 = shelves, bit 1 = big pots)
  uint8_t kind = 0;       // 0 = reminder, 1 = watering
  time_t t = 0;
};
Track tracks[4];
int trackNext = 0;

time_t snoozeUntil = 0;
int linkLines = 0;
time_t hourStart = 0;
int lastHourMark = -1, lastSummaryMark = -1, lastDayMark = -1;
int autoMsgHour = -1, autoMsgCount = 0;
time_t linkDownSince = 0;
bool linkFaultOpen = false;
char linkFaultId[16] = "";
time_t lastLinkFaultMsg = 0;

X509List cert(TELEGRAM_CERTIFICATE_ROOT);
WiFiClientSecure client;
UniversalTelegramBot bot(BOT_TOKEN, client);
const String ADMIN_ID = CHAT_ID;

SoftwareSerial unoLink(D5, D6);
String linkBuf;
int linkRaw[2] = {-1, -1};
unsigned long lastLinkMs = 0;
bool linkEver = false;
unsigned long lastLogic = 0, lastPoll = 0, lastSheetTry = 0;

// ================== Google Sheets queue types ==================
enum ItemType : uint8_t { IT_READING = 1, IT_WATER, IT_WUPDATE, IT_ALERT, IT_AUPDATE, IT_FSTART, IT_FEND };
struct Item {
  uint8_t type, zone;
  time_t ts;
  int16_t v[7];
  uint8_t c[5];
  char id[16];
  char by[33];
};
const int QMAX = 20;
Item q[QMAX];
int qHead = 0, qCount = 0;
unsigned long sheetBackoff = 20000;

// ================== texts ==================
#define L(ar, en) (cfg.lang == 1 ? F(en) : F(ar))
const __FlashStringHelper* zName(int z) {
  return z == 0 ? L("الرفوف (الأصص الصغيرة)", "Shelves (small pots)") : L("الأصص الكبيرة", "Big pots");
}
const __FlashStringHelper* zShort(int z) { return z == 0 ? L("الرفوف", "Shelves") : L("الأصص الكبيرة", "Big pots"); }
const __FlashStringHelper* zAmount(int z) {
  return z == 0 ? L("كوباية مية لكل أصيص", "1 glass of water per pot") : L("2 كوباية مية لكل أصيص", "2 glasses of water per pot");
}

// ================== helpers ==================
bool timeOk() { return time(nullptr) > 1700000000; }
time_t nowT() { return time(nullptr); }

struct tm localTm(time_t t) { struct tm v; localtime_r(&t, &v); return v; }

String hhmm(time_t t) {
  if (t == 0) return "-";
  struct tm v = localTm(t);
  char b[8]; snprintf(b, sizeof(b), "%02d:%02d", v.tm_hour, v.tm_min);
  return String(b);
}

String tsStr(time_t t) {
  struct tm v = localTm(t);
  char b[24];
  snprintf(b, sizeof(b), "%04d-%02d-%02d %02d:%02d:%02d", v.tm_year + 1900, v.tm_mon + 1, v.tm_mday,
           v.tm_hour, v.tm_min, v.tm_sec);
  return String(b);
}

void makeId(char *out, char prefix, int z) {
  snprintf(out, 16, "%c%lu%c", prefix, (unsigned long)nowT(), z < 0 ? 'L' : (char)('0' + z));
}

bool isQuiet(int hour) {
  if (cfg.quietStart == cfg.quietEnd) return false;
  if (cfg.quietStart > cfg.quietEnd) return hour >= cfg.quietStart || hour < cfg.quietEnd;
  return hour >= cfg.quietStart && hour < cfg.quietEnd;
}

String jsonEsc(const String &s) {
  String o;
  for (unsigned i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '"' || c == '\\') { o += '\\'; o += c; }
    else if ((uint8_t)c >= 0x20) o += c;
  }
  return o;
}

String target() { return cfg.group[0] ? String(cfg.group) : ADMIN_ID; }
bool linkOk() { return linkEver && millis() - lastLinkMs < LINK_TIMEOUT_MS; }
void readLink();
void serviceSheet();

void waitMs(unsigned long ms) {
  unsigned long t0 = millis();
  while (millis() - t0 < ms) { ArduinoOTA.handle(); readLink(); delay(10); }
}

// ================== settings in flash ==================
void loadSettings() {
  EEPROM.begin(256);
  uint32_t m; EEPROM.get(0, m);
  if (m == MAGIC) { EEPROM.get(0, cfg); }
  else if (m == OLD_MAGIC) {                     // keep the alarm levels from the old version
    struct { uint32_t magic; ZoneCfg z[2]; } old;
    EEPROM.get(0, old);
    cfg.z[0] = old.z[0]; cfg.z[1] = old.z[1];
  }
  if (cfg.level > 2) cfg.level = 0;
  if (cfg.quietStart > 23) cfg.quietStart = 23;
  if (cfg.quietEnd > 23) cfg.quietEnd = 7;
  cfg.group[sizeof(cfg.group) - 1] = 0;
}
void saveSettings() { cfg.magic = MAGIC; EEPROM.put(0, cfg); EEPROM.commit(); }

// ================== Google Sheets queue ==================


Item &qPush(uint8_t type) {
  if (qCount == QMAX) { qHead = (qHead + 1) % QMAX; qCount--; }   // full: drop the oldest
  Item &it = q[(qHead + qCount) % QMAX];
  memset(&it, 0, sizeof(it));
  it.type = type;
  it.ts = nowT();
  qCount++;
  return it;
}

const char* stateCode(uint8_t c) {
  static const char* S[] = {"OK", "NEEDS_WATER", "WATERED", "SNOOZED"};
  return S[c < 4 ? c : 0];
}
const char* sensCode(uint8_t c) {
  static const char* S[] = {"OK", "DOWN", "RECOVERED"};
  return S[c < 3 ? c : 0];
}
const char* faultName(uint8_t c) {
  static const char* S[] = {"Shelves", "Big pots", "Uno link"};
  return S[c < 3 ? c : 2];
}

String itemJson(const Item &it) {
  String j = "{\"type\":\"";
  switch (it.type) {
    case IT_READING:
      j += "reading\",\"ts\":\"" + tsStr(it.ts) + "\"";
      j += ",\"s1\":" + String(it.v[0]) + ",\"s2\":" + String(it.v[1]);
      j += ",\"up1\":" + String(it.v[2]) + ",\"up2\":" + String(it.v[3]);
      j += ",\"rs1\":" + String(it.v[4]) + ",\"rs2\":" + String(it.v[5]) + ",\"rssi\":" + String(it.v[6]);
      j += ",\"state1\":\"" + String(stateCode(it.c[0])) + "\",\"state2\":\"" + String(stateCode(it.c[1])) + "\"";
      j += ",\"sens1\":\"" + String(sensCode(it.c[2])) + "\",\"sens2\":\"" + String(sensCode(it.c[3])) + "\"";
      j += ",\"link\":\"" + String(it.c[4] ? "DOWN" : "OK") + "\"";
      break;
    case IT_WATER:
      j += "watering\",\"id\":\"" + String(it.id) + "\",\"ts\":\"" + tsStr(it.ts) + "\",\"zone\":" + String(it.zone);
      j += ",\"before\":" + String(it.v[0]) + ",\"detected\":\"" + String(it.c[0] ? "button" : "sensor") + "\"";
      if (it.by[0]) j += ",\"by\":\"" + jsonEsc(it.by) + "\"";
      break;
    case IT_WUPDATE:
      j += "watering_update\",\"id\":\"" + String(it.id) + "\"";
      if (it.v[0] >= 0) j += ",\"after\":" + String(it.v[0]);
      if (it.by[0]) j += ",\"by\":\"" + jsonEsc(it.by) + "\"";
      break;
    case IT_ALERT:
      j += "alert\",\"id\":\"" + String(it.id) + "\",\"ts\":\"" + tsStr(it.ts) + "\",\"zone\":" + String(it.zone);
      j += ",\"reading\":" + String(it.v[0]) + ",\"level\":" + String(it.v[1]);
      j += ",\"kind\":\"" + String(it.c[0] ? "reminder" : "first") + "\"";
      break;
    case IT_AUPDATE:
      j += "alert_update\",\"id\":\"" + String(it.id) + "\",\"minutes\":" + String(it.v[0]);
      break;
    case IT_FSTART:
      j += "fault_start\",\"id\":\"" + String(it.id) + "\",\"ts\":\"" + tsStr(it.ts) + "\",\"sensor\":\"" + String(faultName(it.c[0])) + "\"";
      break;
    case IT_FEND:
      j += "fault_end\",\"id\":\"" + String(it.id) + "\",\"ts\":\"" + tsStr(it.ts) + "\"";
      break;
  }
  return j + "}";
}

// Send up to 6 waiting rows in one request. Google answers a good request with
// a redirect (302), which counts as delivered.
void serviceSheet() {
  if (qCount == 0 || WiFi.status() != WL_CONNECTED || !timeOk()) return;
  if (millis() - lastSheetTry < sheetBackoff) return;
  lastSheetTry = millis();

  int n = qCount < 6 ? qCount : 6;
  String body = "{\"key\":\"" + jsonEsc(SHEET_KEY) + "\",\"items\":[";
  for (int i = 0; i < n; i++) {
    if (i) body += ",";
    body += itemJson(q[(qHead + i) % QMAX]);
  }
  body += "]}";

  client.stop();                       // free the Telegram connection's memory first
  WiFiClientSecure g;
  g.setInsecure();
  static int gSmall = -1;               // ask Google once whether small buffers are allowed
  if (gSmall < 0) gSmall = g.probeMaxFragmentLength("script.google.com", 443, 2048) ? 1 : 0;
  if (gSmall == 1) g.setBufferSizes(2048, 1024);
  HTTPClient http;
  http.setTimeout(15000);
  http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
  int code = -1;
  if (http.begin(g, SHEET_URL)) {
    http.addHeader("Content-Type", "application/json");
    code = http.POST(body);
    http.end();
  }
  g.stop();
  Serial.printf("Sheet: %d rows -> HTTP %d (heap %u)\n", n, code, ESP.getFreeHeap());
  if (code == 302 || code == 200) {
    qHead = (qHead + n) % QMAX; qCount -= n;
    sheetBackoff = qCount ? 3000 : 20000;
  } else {
    sheetBackoff = 120000;             // try again in 2 minutes
  }
}

// ================== Telegram output ==================
const String KB_EMPTY = "[]";

bool autoAllowed() {
  struct tm v = localTm(nowT());
  if (v.tm_hour != autoMsgHour) { autoMsgHour = v.tm_hour; autoMsgCount = 0; }
  if (autoMsgCount >= MAX_AUTO_MSG_HOUR) return false;
  autoMsgCount++;
  return true;
}

String mainKeyboard() {
  if (cfg.lang == 1)
    return F("[[\"📊 Status\",\"💧 I watered\"],[\"⏰ Snooze\",\"⚙️ Settings\"],[\"❓ Help\"]]");
  return F("[[\"📊 الحالة\",\"💧 سقيت\"],[\"⏰ تأجيل\",\"⚙️ الإعدادات\"],[\"❓ مساعدة\"]]");
}

void sendMenu(const String &chat, const String &text) {
  bot.sendMessageWithReplyKeyboard(chat, text, "", mainKeyboard(), true);
}

bool sendInline(const String &chat, const String &text, const String &kb, int editId = 0) {
  return bot.sendMessageWithInlineKeyboard(chat, text, "", kb, editId);
}

String btn(const String &text, const String &data) {
  return "{\"text\":\"" + jsonEsc(text) + "\",\"callback_data\":\"" + data + "\"}";
}

// ================== status texts ==================
String rawText(int z) { return zn[z].valid ? String(zn[z].raw) : String("-"); }

String zoneStateText(int z) {
  if (!zn[z].valid) return L("⚠️ الحساس مش بيرد", "⚠️ sensor not answering");
  switch (zn[z].state) {
    case ST_NEED:    return L("💧 محتاجة مية", "💧 needs water");
    case ST_WATERED: return L("⏳ اتسقت، بستنى المية تتشرب", "⏳ watered, waiting for it to soak in");
    default:         return L("✅ تمام", "✅ fine");
  }
}

void refreshZones();
String statusText() {
  refreshZones();
  String m = L("🌿 حالة الزرع\n", "🌿 Plant status\n");
  for (int z = 0; z < 2; z++) {
    m += "\n"; m += zName(z);
    m += L("\n  القراية: ", "\n  Reading: "); m += rawText(z);
    m += L("  (التنبيه تحت ", "  (alarm below "); m += String(cfg.z[z].alarmRaw); m += ")";
    m += "\n  "; m += zoneStateText(z);
    m += L("\n  آخر سقي: ", "\n  Last watered: "); m += hhmm(zn[z].lastWatered);
    if (zn[z].lastBy.length()) { m += " — "; m += zn[z].lastBy; }
    m += "\n";
  }
  time_t now = nowT();
  if (snoozeUntil > now) { m += L("\n⏰ التنبيهات متأجلة لحد ", "\n⏰ Reminders snoozed until "); m += hhmm(snoozeUntil); }
  if (!linkOk()) m += L("\n⚠️ مفيش قرايات جاية من الأردوينو", "\n⚠️ No readings from the Arduino");
  if (qCount) { m += L("\n📄 صفوف مستنية تتبعت للشيت: ", "\n📄 Rows waiting for the sheet: "); m += String(qCount); }
  return m;
}

String helpText() {
  String m = L("🌿 البوت بيفكّرك تسقي الزرع.\n\n"
               "📊 الحالة: القرايات وحالة كل منطقة\n"
               "💧 سقيت: سجّل إنك سقيت (اسمك بيتسجل في الشيت)\n"
               "⏰ تأجيل: أجّل التنبيهات\n"
               "⚙️ الإعدادات: حدود التنبيه والمعايرة والإشعارات واللغة (للأدمن)\n\n"
               "لما الحساس يحس إن حد سقى، البوت يسأل مين، ودوس 🙋 أنا اللي سقيت.\n\n"
               "أوامر مكتوبة: /status /snooze /settings /menu /help\n"
               "للأدمن: /setgroup (جوه الجروب) ، /alarm 1 330 ، /wet 1 420",
               "🌿 This bot reminds you to water the plants.\n\n"
               "📊 Status: readings and the state of each zone\n"
               "💧 I watered: record that you watered (your name goes to the sheet)\n"
               "⏰ Snooze: postpone reminders\n"
               "⚙️ Settings: alarm levels, calibration, notifications, language (admin)\n\n"
               "When a sensor notices watering, the bot asks who did it: press 🙋 I watered it.\n\n"
               "Typed commands: /status /snooze /settings /menu /help\n"
               "Admin: /setgroup (inside the group), /alarm 1 330, /wet 1 420");
  return m;
}

// ================== tracked messages (edited in place) ==================
String trackText(int ti) {
  Track &t = tracks[ti];
  String m = t.kind == 0 ? String(L("🌱 يلا نسقي الزرع!\n", "🌱 Time to water the plants!\n"))
                         : String(L("💧 سقي\n", "💧 Watering\n"));
  for (int z = 0; z < 2; z++) {
    if (!(t.mask & (1 << z))) continue;
    m += "\n";
    Event &e = ev[z];
    if (e.active && e.track == ti) {
      m += "✅ "; m += zShort(z); m += L(" اتسقت الساعة ", " watered at "); m += hhmm(e.t);
      if (e.by.length()) { m += L(" — سقاها ", " — by "); m += e.by; }
      else m += L(" — مين اللي سقى؟", " — who watered?");
      if (e.settled) {
        m += "\n   "; m += String(e.before); m += " ← "; m += String(e.after);
        if (e.after >= cfg.z[z].wetRaw) m += L("  تمام 👍", "  good 👍");
        else m += L("  🤏 شكل المية قليلة، زوّد نص الكمية", "  🤏 looks like too little water, add half more");
      } else {
        m += L("\n   ⏳ هقولك النتيجة بعد ربع ساعة", "\n   ⏳ result in 15 minutes");
      }
    } else if (zn[z].state == ST_NEED) {
      m += "💧 "; m += zName(z);
      m += L("\n   الكمية: ", "\n   Amount: "); m += zAmount(z);
      m += L("\n   القراية: ", "\n   Reading: "); m += rawText(z);
      m += L(" (التنبيه تحت ", " (alarm below "); m += String(cfg.z[z].alarmRaw); m += ")";
    } else {
      m += "✅ "; m += zShort(z); m += L(": تمام (", ": fine ("); m += rawText(z); m += ")";
    }
  }
  if (t.kind == 0 && zn[0].alertsEpisode + zn[1].alertsEpisode > 0) {
    int n = 0;
    for (int z = 0; z < 2; z++) if (t.mask & (1 << z)) n = max(n, zn[z].alertsEpisode);
    if (n > 1) { m += L("\n\n(تذكير رقم ", "\n\n(reminder "); m += String(n); m += ")"; }
  }
  return m;
}

String trackKeyboard(int ti) {
  Track &t = tracks[ti];
  time_t now = nowT();
  uint8_t need = 0; bool ask = false;
  for (int z = 0; z < 2; z++) {
    if (!(t.mask & (1 << z))) continue;
    Event &e = ev[z];
    if (e.active && e.track == ti) { if (!e.by.length() && now - e.t < ASK_WHO_S) ask = true; }
    else if (zn[z].state == ST_NEED) need |= (1 << z);
  }
  String kb = "[";
  if (need) {
    kb += "[" + btn(L("💧 سقيت", "💧 I watered"), "w:" + String(need)) + "],";
    kb += "[" + btn(L("⏰ أجّل ساعة", "⏰ Snooze 1 h"), "sn:60") + "," + btn(L("🌙 لبكرة", "🌙 Tomorrow"), "sn:t") + "]";
  }
  if (ask) {
    if (need) kb += ",";
    kb += "[" + btn(L("🙋 أنا اللي سقيت", "🙋 I watered it"), "me") + "]";
  }
  return kb + "]";
}

void renderTrack(int ti) {
  if (ti < 0 || tracks[ti].msgId == 0) return;
  sendInline(tracks[ti].chat, trackText(ti), trackKeyboard(ti), tracks[ti].msgId);
}

int newTrack(uint8_t kind, uint8_t mask, const String &chat, int msgId) {
  int ti = trackNext; trackNext = (trackNext + 1) % 4;
  for (int z = 0; z < 2; z++) if (ev[z].track == ti) ev[z].track = -1;   // forget the old message
  tracks[ti].kind = kind; tracks[ti].mask = mask; tracks[ti].chat = chat;
  tracks[ti].msgId = msgId; tracks[ti].t = nowT();
  return ti;
}

int findTrackByMsg(const String &chat, int msgId) {
  for (int i = 0; i < 4; i++) if (tracks[i].msgId == msgId && tracks[i].chat == chat) return i;
  return -1;
}

// latest reminder message that includes zone z (from the last day)
int latestAlertTrack(int z) {
  int best = -1;
  for (int i = 0; i < 4; i++) {
    if (tracks[i].msgId && tracks[i].kind == 0 && (tracks[i].mask & (1 << z)) && nowT() - tracks[i].t < 86400)
      if (best < 0 || tracks[i].t > tracks[best].t) best = i;
  }
  return best;
}

// ================== watering events ==================
// Start a watering event for zone z. by = "" when the sensor noticed it.
void startWatering(int z, const String &by, bool byButton, int ti) {
  time_t now = nowT();
  Event &e = ev[z];
  if (e.active && now - e.t < WATER_COOLDOWN_S) {        // same watering, just add the name
    if (by.length() && !e.by.length()) {
      e.by = by;
      Item &it = qPush(IT_WUPDATE); strlcpy(it.id, e.id, 16); it.v[0] = -1; strlcpy(it.by, by.c_str(), 33);
      zn[z].lastBy = by;
      if (zn[z].whoToday.indexOf(by) < 0) { if (zn[z].whoToday.length()) zn[z].whoToday += "، "; zn[z].whoToday += by; }
    }
    if (ti >= 0 && e.track != ti) { tracks[ti].mask |= (1 << z); }
    return;
  }
  Zone &s = zn[z];
  int before = s.raw;
  for (int i = 0; i < s.histN; i++) if (s.hist[i] > 0 && s.hist[i] < before) before = s.hist[i];

  e.active = true; makeId(e.id, 'W', z); e.t = now; e.before = before; e.after = -1;
  e.by = by; e.byButton = byButton; e.settled = false; e.askClosed = false; e.track = ti;

  // the reminder episode ends here
  if (s.firstAlertId[0]) {
    Item &a = qPush(IT_AUPDATE); strlcpy(a.id, s.firstAlertId, 16);
    a.v[0] = (int16_t)min((long)32000, (long)((now - s.firstAlertAt) / 60));
    s.firstAlertId[0] = 0;
  }
  s.state = ST_WATERED; s.lowSince = 0; s.alertsEpisode = 0;
  s.lastWatered = now; s.wateredToday++;
  if (by.length()) {
    s.lastBy = by;
    if (s.whoToday.indexOf(by) < 0) { if (s.whoToday.length()) s.whoToday += "، "; s.whoToday += by; }
  } else s.lastBy = "";

  Item &it = qPush(IT_WATER);
  strlcpy(it.id, e.id, 16); it.zone = z; it.v[0] = before; it.c[0] = byButton ? 1 : 0;
  strlcpy(it.by, by.c_str(), 33);
}

// The sensor noticed watering: show it on the open reminder, or post a new message
void sensorWatering(int z) {
  int ti = latestAlertTrack(z);
  startWatering(z, "", false, ti);
  if (ti >= 0) { renderTrack(ti); return; }
  ti = newTrack(1, 1 << z, target(), 0);
  ev[z].track = ti;
  tracks[ti].msgId = sendInline(target(), trackText(ti), trackKeyboard(ti)) ? bot.last_sent_message_id : 0;
}

// ================== reminders ==================
void sendAlerts(uint8_t mask) {
  time_t now = nowT();
  for (int z = 0; z < 2; z++) {
    if (!(mask & (1 << z))) continue;
    Zone &s = zn[z];
    s.alertsEpisode++; s.alertsToday++;
    long gap = s.alertsEpisode <= 2 ? REMIND_GAP_S[s.alertsEpisode - 1] : 0;
    s.nextAlert = (cfg.level == 2 || s.alertsEpisode >= 3) ? 0 : now + gap;
    Item &it = qPush(IT_ALERT);
    makeId(it.id, 'A', z); it.zone = z; it.v[0] = s.raw; it.v[1] = cfg.z[z].alarmRaw;
    it.c[0] = s.alertsEpisode > 1 ? 1 : 0;
    if (s.alertsEpisode == 1) { strlcpy(s.firstAlertId, it.id, 16); s.firstAlertAt = now; }
  }
  int ti = newTrack(0, mask, target(), 0);
  tracks[ti].msgId = sendInline(target(), trackText(ti), trackKeyboard(ti)) ? bot.last_sent_message_id : 0;
}

// ================== faults ==================
void faultLogic(time_t now) {
  bool lok = linkOk();
  // the Uno link
  if (!lok) {
    if (!linkDownSince) linkDownSince = now;
    if (!linkFaultOpen && now - linkDownSince >= LINK_FAULT_S) {
      linkFaultOpen = true; makeId(linkFaultId, 'F', -1);
      Item &it = qPush(IT_FSTART); strlcpy(it.id, linkFaultId, 16); it.ts = linkDownSince; it.c[0] = 2;
      if (now - lastLinkFaultMsg > FAULT_MSG_GAP_S && autoAllowed()) {
        lastLinkFaultMsg = now;
        bot.sendMessage(target(), String(L("⚠️ مفيش قرايات جاية من الأردوينو من ", "⚠️ No readings from the Arduino for "))
          + String((now - linkDownSince) / 60) + L(" دقيقة.\nبص على سلك D3 ← D5 والـGND والكهربا.",
                                                  " minutes.\nCheck the D3 → D5 wire, GND and power."), "");
      }
    }
  } else if (linkDownSince) {
    if (linkFaultOpen) {
      Item &it = qPush(IT_FEND); strlcpy(it.id, linkFaultId, 16);
      if (cfg.level == 0 && autoAllowed())
        bot.sendMessage(target(), String(L("✅ القرايات رجعت من الأردوينو بعد ", "✅ Arduino readings are back after "))
          + String((now - linkDownSince) / 60) + L(" دقيقة", " minutes"), "");
    }
    linkDownSince = 0; linkFaultOpen = false;
  }

  for (int z = 0; z < 2; z++) {
    Zone &s = zn[z];
    if (!lok) { s.downSince = 0; continue; }          // the link explains it
    if (!s.valid) {
      if (!s.downSince) s.downSince = now;
      if (!s.faultOpen && now - s.downSince >= SENSOR_FAULT_S) {
        s.faultOpen = true; makeId(s.faultId, 'F', z);
        Item &it = qPush(IT_FSTART); strlcpy(it.id, s.faultId, 16); it.ts = s.downSince; it.c[0] = z;
        if (now - s.lastFaultMsg > FAULT_MSG_GAP_S && autoAllowed()) {
          s.lastFaultMsg = now;
          bot.sendMessage(target(), String(L("⚠️ حساس ", "⚠️ The ")) + zName(z)
            + L(" مش بيرد من ", " sensor has not answered for ") + String((now - s.downSince) / 60)
            + L(" دقيقة.\nالأردوينو بيحاول يشغّله لوحده. لو فضل كده بص على السلك بتاعه.",
                " minutes.\nThe Arduino keeps restarting it. If it stays like this, check its wire."), "");
        }
      }
    } else if (s.downSince) {
      if (s.faultOpen) {
        Item &it = qPush(IT_FEND); strlcpy(it.id, s.faultId, 16);
        if (cfg.level == 0 && autoAllowed())
          bot.sendMessage(target(), String(L("✅ حساس ", "✅ The ")) + zName(z) + L(" رجع يشتغل بعد ", " sensor is back after ")
            + String((now - s.downSince) / 60) + L(" دقيقة", " minutes"), "");
      }
      s.downSince = 0; s.faultOpen = false;
    }
  }
}

// ================== main logic, once a minute ==================
void zoneLogic(int z, time_t now, int hour) {
  Zone &s = zn[z];
  Event &e = ev[z];

  // finish a watering: read the "after" value
  if (e.active && !e.settled && now - e.t >= SETTLE_S) {
    e.settled = true; e.after = s.valid ? s.raw : -1;
    Item &it = qPush(IT_WUPDATE); strlcpy(it.id, e.id, 16); it.v[0] = e.after;
    if (s.state == ST_WATERED) s.state = ST_OK;
    renderTrack(e.track);
  }
  // close the "who watered?" question (remove the button once)
  if (e.active && !e.askClosed && now - e.t >= ASK_WHO_S) { e.askClosed = true; renderTrack(e.track); }

  if (!s.valid) return;
  int raw = s.raw;

  // watering seen by the sensor: rise against the lowest value of the last 10 minutes
  int low = raw;
  for (int i = 0; i < s.histN; i++) if (s.hist[i] > 0 && s.hist[i] < low) low = s.hist[i];
  bool cool = e.active && now - e.t < WATER_COOLDOWN_S;
  if (!cool && raw - low >= RISE_RAW) { sensorWatering(z); }

  // remember this minute
  if (s.histN < 10) s.hist[s.histN++] = raw;
  else { memmove(s.hist, s.hist + 1, 9 * sizeof(int)); s.hist[9] = raw; }

  ZoneCfg &c = cfg.z[z];
  if (s.state == ST_WATERED) return;
  if (raw >= c.alarmRaw + 5) { s.lowSince = 0; if (s.state == ST_NEED) { s.state = ST_OK; s.alertsEpisode = 0; } return; }
  if (raw < c.alarmRaw && !s.lowSince) s.lowSince = now;
  if (s.state == ST_OK && s.lowSince && now - s.lowSince >= LOW_CONFIRM_S) {
    s.state = ST_NEED; s.alertsEpisode = 0; s.nextAlert = now;
  }
}

void hourlyRow(time_t now) {
  long elapsed = hourStart ? (long)(now - hourStart) : 3600;
  int expected = max(1L, elapsed / 10);
  Item &it = qPush(IT_READING);
  struct tm v = localTm(now); v.tm_min = 0; v.tm_sec = 0; it.ts = mktime(&v);
  for (int z = 0; z < 2; z++) {
    Zone &s = zn[z];
    it.v[z] = s.valid ? s.raw : -1;
    it.v[2 + z] = (int16_t)min(100, s.validCnt * 100 / max(expected, linkLines));
    it.v[4 + z] = s.recoveries;
    it.c[z] = (snoozeUntil > now && s.state == ST_NEED) ? 3 : (uint8_t)s.state;
    it.c[2 + z] = !s.valid ? 1 : (s.hadDown ? 2 : 0);
    s.validCnt = 0; s.recoveries = 0; s.hadDown = !s.valid;
  }
  it.v[6] = WiFi.RSSI();
  it.c[4] = linkOk() ? 0 : 1;
  linkLines = 0; hourStart = now;
}

void dailySummary() {
  if (!cfg.summary || cfg.level != 0) return;
  String m = L("📋 ملخص النهارده\n", "📋 Today's summary\n");
  for (int z = 0; z < 2; z++) {
    m += "\n"; m += zName(z);
    m += L("\n  القراية: ", "\n  Reading: "); m += rawText(z);
    m += L("\n  اتسقت: ", "\n  Watered: "); m += String(zn[z].wateredToday); m += L(" مرة", " time(s)");
    if (zn[z].whoToday.length()) { m += " ("; m += zn[z].whoToday; m += ")"; }
    if (zn[z].state == ST_NEED) m += L("\n  ⚠️ لسه محتاجة مية", "\n  ⚠️ still needs water");
    m += "\n";
  }
  if (autoAllowed()) bot.sendMessage(target(), m, "");
}

void refreshZones() {
  for (int z = 0; z < 2; z++) {
    int raw = linkOk() ? linkRaw[z] : -1;
    zn[z].valid = raw > 0;
    if (zn[z].valid) zn[z].raw = raw;
  }
}

void runLogic() {
  refreshZones();
  Serial.printf("Uno %d %d | heap %u, biggest block %u | sheet queue %d\n",
                linkRaw[0], linkRaw[1], ESP.getFreeHeap(), ESP.getMaxFreeBlockSize(), qCount);
  if (!timeOk()) return;
  time_t now = nowT();
  struct tm v = localTm(now);
  int hour = v.tm_hour;

  int dayMark = v.tm_yday;
  if (dayMark != lastDayMark) {
    if (lastDayMark >= 0) for (int z = 0; z < 2; z++) { zn[z].alertsToday = 0; zn[z].wateredToday = 0; zn[z].whoToday = ""; }
    lastDayMark = dayMark;
  }
  int hourMark = v.tm_yday * 24 + hour;
  if (hourMark != lastHourMark) {
    if (lastHourMark >= 0) hourlyRow(now);
    else hourStart = now;
    lastHourMark = hourMark;
  }
  if (hour == SUMMARY_HOUR && hourMark != lastSummaryMark) { lastSummaryMark = hourMark; dailySummary(); }

  faultLogic(now);
  for (int z = 0; z < 2; z++) zoneLogic(z, now, hour);

  // reminders that are due, sent together in one message
  if (isQuiet(hour) || snoozeUntil > now) return;
  uint8_t due = 0;
  for (int z = 0; z < 2; z++) {
    Zone &s = zn[z];
    if (s.state != ST_NEED || !s.valid || s.alertsToday >= MAX_ALERTS_PER_DAY) continue;
    if (s.alertsEpisode == 0 || (s.nextAlert && now >= s.nextAlert)) due |= (1 << z);
  }
  if (!due) return;
  // if one zone is due, bring the other along when it also needs water
  for (int z = 0; z < 2; z++)
    if (!(due & (1 << z)) && zn[z].state == ST_NEED && zn[z].valid && zn[z].alertsToday < MAX_ALERTS_PER_DAY
        && zn[z].nextAlert && zn[z].nextAlert - now < 20 * 60) due |= (1 << z);
  if (autoAllowed()) sendAlerts(due);
}

// ================== settings menus ==================
String settingsRootText() {
  refreshZones();
  String m = L("⚙️ الإعدادات\n", "⚙️ Settings\n");
  for (int z = 0; z < 2; z++) {
    m += "\n"; m += zName(z);
    m += L(": القراية ", ": reading "); m += rawText(z);
    m += L(" ، التنبيه تحت ", ", alarm below "); m += String(cfg.z[z].alarmRaw);
    m += L(" ، مبلولة من ", ", wet from "); m += String(cfg.z[z].wetRaw);
  }
  m += L("\n\nالرقم بيزيد كل ما التربة تبقى مبلولة أكتر.", "\n\nThe number goes up as the soil gets wetter.");
  m += L("\nالإشعارات: ", "\nNotifications: ");
  m += cfg.level == 0 ? L("كله", "all") : cfg.level == 1 ? L("المهم بس", "important only") : L("هادي", "quiet");
  m += L("\nالجروب: ", "\nGroup: "); m += cfg.group[0] ? L("متوصل ✅", "connected ✅") : L("مش متوصل (الرسايل ليك انت)", "not set (messages go to you)");
  return m;
}

String settingsRootKb() {
  return "[[" + btn(L("🎚 حدود التنبيه", "🎚 Alarm levels"), "al:0") + "," + btn(L("📏 المعايرة", "📏 Calibrate"), "cal") + "],"
       + "[" + btn(L("🔔 الإشعارات", "🔔 Notifications"), "nt") + "," + btn(L("🌐 اللغة", "🌐 Language"), "lgm") + "],"
       + "[" + btn(L("✖️ قفل", "✖️ Close"), "x") + "]]";
}

String alarmText(int z) {
  String m = L("🎚 حدود التنبيه: ", "🎚 Alarm levels: "); m += zName(z);
  m += L("\n\nالقراية دلوقتي: ", "\n\nReading now: "); m += rawText(z);
  m += L("\nنبّهني لما تقل عن: ", "\nRemind me below: "); m += String(draft.z[z].alarmRaw);
  m += L("\nمبلولة كويس من: ", "\nWell watered from: "); m += String(draft.z[z].wetRaw);
  if (draft.z[z].wetRaw <= draft.z[z].alarmRaw) m += L("\n\n⚠️ رقم \"مبلولة\" لازم يبقى أكبر من رقم التنبيه", "\n\n⚠️ The \"wet\" number must be above the alarm number");
  m += L("\n\nعدّل بالزراير وبعدين دوس 💾 حفظ.", "\n\nAdjust with the buttons, then press 💾 Save.");
  return m;
}

String alarmKb(int z) {
  String zs = String(z);
  String kb = "[[" + btn(z == 0 ? L("• الرفوف •", "• Shelves •") : L("الرفوف", "Shelves"), "al:0") + ","
            + btn(z == 1 ? L("• الأصص الكبيرة •", "• Big pots •") : L("الأصص الكبيرة", "Big pots"), "al:1") + "],";
  kb += "[" + btn(L("تنبيه −50", "Alarm −50"), "a:" + zs + ":-50") + "," + btn("−10", "a:" + zs + ":-10") + ","
            + btn("+10", "a:" + zs + ":10") + "," + btn("+50", "a:" + zs + ":50") + "],";
  kb += "[" + btn(L("مبلولة −50", "Wet −50"), "e:" + zs + ":-50") + "," + btn("−10", "e:" + zs + ":-10") + ","
            + btn("+10", "e:" + zs + ":10") + "," + btn("+50", "e:" + zs + ":50") + "],";
  kb += "[" + btn(L("💾 حفظ", "💾 Save"), "sv") + "," + btn(L("↩️ رجوع", "↩️ Back"), "set") + "]]";
  return kb;
}

String calText() {
  refreshZones();
  String m = L("📏 المعايرة\n\n", "📏 Calibrate\n\n");
  m += L("لما التربة تبان ناشفة ومحتاجة مية: دوس \"دي ناشفة\" والقراية دي تبقى حد التنبيه.\n"
         "بعد ما تسقي بربع ساعة: دوس \"دي مبلولة\" والقراية دي تبقى رقم المبلولة.\n",
         "When the soil looks dry and needs water: press \"dry now\" and this reading becomes the alarm level.\n"
         "15 minutes after watering: press \"wet now\" and this reading becomes the wet level.\n");
  for (int z = 0; z < 2; z++) { m += "\n"; m += zName(z); m += ": "; m += rawText(z); }
  return m;
}

String calKb() {
  return "[[" + btn(L("الرفوف: دي ناشفة", "Shelves: dry now"), "cd:0") + "," + btn(L("الرفوف: دي مبلولة", "Shelves: wet now"), "cw:0") + "],"
       + "[" + btn(L("الكبيرة: دي ناشفة", "Big pots: dry now"), "cd:1") + "," + btn(L("الكبيرة: دي مبلولة", "Big pots: wet now"), "cw:1") + "],"
       + "[" + btn(L("↩️ رجوع", "↩️ Back"), "set") + "]]";
}

String notifText() {
  String m = L("🔔 الإشعارات\n\n", "🔔 Notifications\n\n");
  m += L("كله: التنبيهات والأعطال ورجوع الحساس والملخص اليومي\n"
         "المهم بس: التنبيهات والأعطال الطويلة\n"
         "هادي: أول تنبيه بس من غير تذكير\n",
         "All: reminders, faults, recovery and the daily summary\n"
         "Important: reminders and long faults\n"
         "Quiet: only the first reminder, no repeats\n");
  m += L("\nساعات الهدوء: من ", "\nQuiet hours: from "); m += String(cfg.quietStart);
  m += L(":00 لـ ", ":00 to "); m += String(cfg.quietEnd); m += ":00";
  m += L("\nالملخص اليومي (9 بالليل): ", "\nDaily summary (9 pm): ");
  m += cfg.summary ? L("شغال", "on") : L("مقفول", "off");
  return m;
}

String notifKb() {
  String a = cfg.level == 0 ? "• " : "", b = cfg.level == 1 ? "• " : "", c = cfg.level == 2 ? "• " : "";
  return "[[" + btn(a + String(L("كله", "All")), "nl:0") + "," + btn(b + String(L("المهم بس", "Important")), "nl:1") + ","
       + btn(c + String(L("هادي", "Quiet")), "nl:2") + "],"
       + "[" + btn(L("الهدوء يبدأ −1", "Quiet start −1"), "qs:-1") + "," + btn(L("+1", "+1"), "qs:1") + "],"
       + "[" + btn(L("الهدوء يخلص −1", "Quiet end −1"), "qe:-1") + "," + btn(L("+1", "+1"), "qe:1") + "],"
       + "[" + btn(cfg.summary ? L("الملخص: اقفله", "Summary: turn off") : L("الملخص: شغّله", "Summary: turn on"), "ns") + "],"
       + "[" + btn(L("↩️ رجوع", "↩️ Back"), "set") + "]]";
}

String langKb() {
  return "[[" + btn("🇪🇬 عربي", "lg:0") + "," + btn("🇬🇧 English", "lg:1") + "]]";
}

String snoozeKb() {
  return "[[" + btn(L("30 دقيقة", "30 min"), "sn:30") + "," + btn(L("ساعة", "1 hour"), "sn:60") + ","
       + btn(L("3 ساعات", "3 hours"), "sn:180") + "],[" + btn(L("لبكرة الصبح", "Tomorrow morning"), "sn:t") + ","
       + btn(L("إلغاء التأجيل", "Cancel snooze"), "sn:0") + "]]";
}

String waterChoiceKb() {
  return "[[" + btn(L("الرفوف", "Shelves"), "w:1") + "," + btn(L("الأصص الكبيرة", "Big pots"), "w:2") + "],["
       + btn(L("الاتنين", "Both"), "w:3") + "]]";
}

// ================== incoming messages ==================
bool isAdmin(const String &from) { return from == ADMIN_ID; }
bool allowedChat(const String &chat) { return chat == ADMIN_ID || (cfg.group[0] && chat == cfg.group); }

String cleanText(String t) {
  t.trim();
  int at = t.indexOf('@'), sp = t.indexOf(' ');
  if (t.startsWith("/") && at > 0 && (sp < 0 || at < sp)) t = t.substring(0, at) + (sp > 0 ? t.substring(sp) : "");
  return t;
}

bool is(const String &t, const char *a, const char *b, const char *c) { return t == a || t == b || t == c; }

void doSnooze(int minutes, bool tomorrow) {
  time_t now = nowT();
  if (tomorrow) {
    struct tm v = localTm(now + (localTm(now).tm_hour >= cfg.quietEnd ? 86400 : 0));
    v.tm_hour = cfg.quietEnd; v.tm_min = 0; v.tm_sec = 0;
    snoozeUntil = mktime(&v);
  } else snoozeUntil = minutes ? now + minutes * 60 : 0;
  for (int z = 0; z < 2; z++) if (zn[z].state == ST_NEED && snoozeUntil) zn[z].nextAlert = snoozeUntil;
}

String snoozeDone() {
  if (!snoozeUntil || snoozeUntil <= nowT()) return L("🔔 التأجيل اتلغى.", "🔔 Snooze cancelled.");
  return String(L("⏰ التنبيهات متأجلة لحد ", "⏰ Reminders snoozed until ")) + hhmm(snoozeUntil);
}

void setLevel(int z, bool alarm, int v) {
  if (alarm) cfg.z[z].alarmRaw = v; else cfg.z[z].wetRaw = v;
  saveSettings();
}

void handleCallback(telegramMessage &m) {
  String d = m.text, chat = m.chat_id;
  int mid = m.message_id;
  bool admin = isAdmin(m.from_id);
  String toast = "";

  if (d == "me") {
    int ti = findTrackByMsg(chat, mid);
    bool done = false;
    if (ti >= 0) for (int z = 0; z < 2; z++) {
      Event &e = ev[z];
      if (e.active && e.track == ti && !e.by.length()) { startWatering(z, m.from_name, false, ti); done = true; }
    }
    toast = done ? String(L("شكراً يا ", "Thanks, ")) + m.from_name + " 🌱" : String(L("اتسجل قبل كده", "Already recorded"));
    bot.answerCallbackQuery(m.query_id, toast);
    if (ti >= 0) renderTrack(ti);
    return;
  }
  if (d.startsWith("w:")) {
    uint8_t mask = d.substring(2).toInt() & 3;
    int ti = findTrackByMsg(chat, mid);
    if (ti < 0) ti = newTrack(1, mask, chat, mid);       // the "which zone?" message becomes the watering message
    else tracks[ti].mask |= mask;
    for (int z = 0; z < 2; z++) if (mask & (1 << z)) { startWatering(z, m.from_name, true, ti); ev[z].track = ti; }
    bot.answerCallbackQuery(m.query_id, String(L("سجلت إنك سقيت يا ", "Recorded, thanks ")) + m.from_name);
    renderTrack(ti);
    return;
  }
  if (d.startsWith("sn:")) {
    String a = d.substring(3);
    doSnooze(a == "t" ? 0 : a.toInt(), a == "t");
    bot.answerCallbackQuery(m.query_id, snoozeDone());
    int ti = findTrackByMsg(chat, mid);
    if (ti < 0) sendInline(chat, snoozeDone(), KB_EMPTY, mid);
    return;
  }
  if (d.startsWith("lg:")) {
    if (!admin && cfg.lang != 255) { bot.answerCallbackQuery(m.query_id, L("اللغة للأدمن بس", "Admin only")); return; }
    cfg.lang = d.substring(3).toInt() == 1 ? 1 : 0; saveSettings();
    bot.answerCallbackQuery(m.query_id, "✅");
    sendInline(chat, L("✅ اللغة: عربي", "✅ Language: English"), KB_EMPTY, mid);
    sendMenu(chat, helpText());
    return;
  }

  // everything below is settings: admin only
  if (!admin) { bot.answerCallbackQuery(m.query_id, L("الإعدادات للأدمن بس", "Settings are admin-only"), true); return; }
  bot.answerCallbackQuery(m.query_id);

  if (d == "set") { draft = cfg; sendInline(chat, settingsRootText(), settingsRootKb(), mid); }
  else if (d == "x") { sendInline(chat, L("⚙️ اتقفلت.", "⚙️ Closed."), KB_EMPTY, mid); }
  else if (d.startsWith("al:")) { int z = d.substring(3).toInt() & 1; sendInline(chat, alarmText(z), alarmKb(z), mid); }
  else if (d.startsWith("a:") || d.startsWith("e:")) {
    int z = d.substring(2, 3).toInt() & 1;
    int delta = d.substring(4).toInt();
    int &v = d[0] == 'a' ? draft.z[z].alarmRaw : draft.z[z].wetRaw;
    v = constrain(v + delta, 50, 1000);
    sendInline(chat, alarmText(z), alarmKb(z), mid);
  }
  else if (d == "sv") {
    cfg.z[0] = draft.z[0]; cfg.z[1] = draft.z[1]; saveSettings();
    sendInline(chat, String(L("💾 اتحفظ.\n\n", "💾 Saved.\n\n")) + settingsRootText(), settingsRootKb(), mid);
  }
  else if (d == "cal") { sendInline(chat, calText(), calKb(), mid); }
  else if (d.startsWith("cd:") || d.startsWith("cw:")) {
    int z = d.substring(3).toInt() & 1;
    if (!zn[z].valid) { sendInline(chat, String(L("⚠️ الحساس مش بيرد دلوقتي.\n\n", "⚠️ That sensor is not answering now.\n\n")) + calText(), calKb(), mid); return; }
    setLevel(z, d[1] == 'd', zn[z].raw);
    draft = cfg;
    sendInline(chat, String(L("✅ اتسجل: ", "✅ Saved: ")) + zName(z) + " = " + String(zn[z].raw) + "\n\n" + calText(), calKb(), mid);
  }
  else if (d == "nt") { sendInline(chat, notifText(), notifKb(), mid); }
  else if (d.startsWith("nl:")) { cfg.level = d.substring(3).toInt() % 3; saveSettings(); sendInline(chat, notifText(), notifKb(), mid); }
  else if (d.startsWith("qs:") || d.startsWith("qe:")) {
    uint8_t &h = d[1] == 's' ? cfg.quietStart : cfg.quietEnd;
    h = (h + 24 + d.substring(3).toInt()) % 24; saveSettings();
    sendInline(chat, notifText(), notifKb(), mid);
  }
  else if (d == "ns") { cfg.summary = !cfg.summary; saveSettings(); sendInline(chat, notifText(), notifKb(), mid); }
  else if (d == "lgm") { sendInline(chat, "🌐 اختار اللغة / Choose the language", langKb(), mid); }
}

void handleText(telegramMessage &m) {
  String t = cleanText(m.text), chat = m.chat_id;
  bool admin = isAdmin(m.from_id);

  if (t == "/setgroup") {
    if (!admin) { bot.sendMessage(chat, L("الأمر ده للأدمن بس.", "Admin only."), ""); return; }
    if (chat == ADMIN_ID) { bot.sendMessage(chat, L("ابعت /setgroup جوه الجروب نفسه.", "Send /setgroup inside the group itself."), ""); return; }
    strlcpy(cfg.group, chat.c_str(), sizeof(cfg.group)); saveSettings();
    sendMenu(chat, L("✅ تمام، التنبيهات هتيجي في الجروب ده من دلوقتي.", "✅ Done, reminders will come to this group from now on."));
    return;
  }
  if (t == "/unsetgroup" && admin) {
    cfg.group[0] = 0; saveSettings();
    bot.sendMessage(chat, L("✅ التنبيهات هترجع تيجي ليك انت بس.", "✅ Reminders will come to you only."), "");
    return;
  }
  if (!allowedChat(chat)) {
    if (chat.startsWith("-") && admin) bot.sendMessage(chat, L("ابعت /setgroup علشان التنبيهات تيجي هنا.", "Send /setgroup to get reminders here."), "");
    return;                                            // ignore everyone else quietly
  }

  if (t == "/start" || t == "/menu" || t == "/help" || is(t, "❓ مساعدة", "❓ Help", "مساعدة")) {
    if (cfg.lang == 255 && admin) { sendInline(chat, "🌐 اختار اللغة / Choose the language", langKb()); return; }
    sendMenu(chat, helpText());
  }
  else if (t == "/status" || is(t, "📊 الحالة", "📊 Status", "حالة")) sendInline(chat, statusText(), "[[" + btn(L("🔄 تحديث", "🔄 Refresh"), "st") + "]]");
  else if (t == "/snooze" || is(t, "⏰ تأجيل", "⏰ Snooze", "أجل")) sendInline(chat, L("⏰ أجّل التنبيهات قد إيه؟", "⏰ Snooze reminders for how long?"), snoozeKb());
  else if (is(t, "💧 سقيت", "💧 I watered", "سقيت")) sendInline(chat, L("💧 سقيت أنهي منطقة؟", "💧 Which zone did you water?"), waterChoiceKb());
  else if (t == "/settings" || is(t, "⚙️ الإعدادات", "⚙️ Settings", "إعدادات")) {
    if (!admin) { bot.sendMessage(chat, L("الإعدادات للأدمن بس.", "Settings are admin-only."), ""); return; }
    draft = cfg; sendInline(chat, settingsRootText(), settingsRootKb());
  }
  else if (admin && (t.startsWith("/alarm ") || t.startsWith("/wet "))) {
    int z = 0, v = 0; char cmd[12];
    if (sscanf(t.c_str(), "%11s %d %d", cmd, &z, &v) == 3 && z >= 1 && z <= 2 && v > 0) {
      setLevel(z - 1, t.startsWith("/alarm"), v);
      bot.sendMessage(chat, String("✅ ") + settingsRootText(), "");
    } else bot.sendMessage(chat, L("مثال: /alarm 1 330", "Example: /alarm 1 330"), "");
  }
  else if (admin && t == "/test") {
    zn[0].state = ST_NEED; sendAlerts(1);
  }
  else if (t.startsWith("/")) bot.sendMessage(chat, L("مش فاهم الأمر ده. ابعت /help", "Unknown command. Send /help"), "");
}

void handleUpdate(telegramMessage &m) {
  if (m.type == "callback_query") {
    if (!allowedChat(m.chat_id) && !(isAdmin(m.from_id) && m.text.startsWith("lg:"))) { bot.answerCallbackQuery(m.query_id); return; }
    if (m.text == "st") { bot.answerCallbackQuery(m.query_id); sendInline(m.chat_id, statusText(), "[[" + btn(L("🔄 تحديث", "🔄 Refresh"), "st") + "]]", m.message_id); return; }
    handleCallback(m);
  } else if (m.type == "message") {
    handleText(m);
  }
}

// ================== the Uno link ==================
void onLine(int a, int b) {
  linkRaw[0] = a; linkRaw[1] = b;
  lastLinkMs = millis(); linkEver = true;
  linkLines++;
  int v[2] = {a, b};
  for (int z = 0; z < 2; z++) {
    bool ok = v[z] > 0;
    if (ok) zn[z].validCnt++;
    if (ok && !zn[z].wasValid) zn[z].recoveries++;
    if (!ok) zn[z].hadDown = true;
    zn[z].wasValid = ok;
  }
}

void readLink() {
  while (unoLink.available()) {
    char ch = unoLink.read();
    if (ch == '\n') {
      int a, b;
      linkBuf.trim();
      if (sscanf(linkBuf.c_str(), "M,%d,%d", &a, &b) == 2) onLine(a, b);
      linkBuf = "";
    } else if (ch != '\r' && linkBuf.length() < 40) linkBuf += ch;
  }
}

// ================== setup and loop ==================
void setup() {
  loadSettings();
  draft = cfg;
  Serial.begin(74880);
  unoLink.begin(9600);

  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  Serial.print("WiFi");
  while (WiFi.status() != WL_CONNECTED) { delay(500); Serial.print("."); readLink(); }
  Serial.println(" OK");

  ArduinoOTA.setHostname("balcony-bot");
  ArduinoOTA.setPassword(OTA_PASS);
  ArduinoOTA.begin();

  configTime(TZ_INFO, "pool.ntp.org", "time.google.com");
  for (int i = 0; i < 40 && !timeOk(); i++) waitMs(500);

  client.setTrustAnchors(&cert);
  bot.longPoll = 0;
  bot.maxMessageLength = 3000;          // Arabic text and buttons need room
  // Smaller TLS buffers if Telegram allows it: saves about 12 KB of memory
  if (client.probeMaxFragmentLength("api.telegram.org", 443, 4096)) { client.setBufferSizes(4096, 512); Serial.println("Telegram: small buffers"); }

  unsigned long t0 = millis();
  while (!linkEver && millis() - t0 < 40000) waitMs(10);
  for (int z = 0; z < 2; z++) zn[z].wasValid = linkRaw[z] > 0;

  if (cfg.lang == 255) sendInline(ADMIN_ID, "🌐 اختار اللغة / Choose the language", langKb());
  else sendMenu(ADMIN_ID, String(L("🌿 البوت اشتغل.\n\n", "🌿 The bot is running.\n\n")) + statusText());
  lastLogic = millis() - LOGIC_EVERY_MS + 5000;
}

void loop() {
  ArduinoOTA.handle();
  readLink();
  if (WiFi.status() != WL_CONNECTED) { delay(100); return; }

  if (millis() - lastPoll > POLL_EVERY_MS) {
    lastPoll = millis();
    int n = bot.getUpdates(bot.last_message_received + 1);
    while (n) {
      for (int i = 0; i < n; i++) handleUpdate(bot.messages[i]);
      readLink();
      n = bot.getUpdates(bot.last_message_received + 1);
    }
  }
  readLink();

  if (millis() - lastLogic > LOGIC_EVERY_MS) { lastLogic = millis(); runLogic(); }
  serviceSheet();
}
