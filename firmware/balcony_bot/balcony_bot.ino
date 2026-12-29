/*
  balcony_bot.ino - Telegram watering reminder for a balcony (NodeMCU ESP8266)

  Board: NodeMCU 1.0 (ESP-12E Module)
  Libraries: UniversalTelegramBot (Brian Lough), ArduinoJson (Benoit Blanchon)
  Passwords live in the secrets.h tab: WIFI_SSID, WIFI_PASS, BOT_TOKEN,
  CHAT_ID (admin), OTA_PASS, SHEET_URL, SHEET_KEY

  The Uno sends a line every 10 s:  M,<shelves>,<big pots>   (-1 = no answer)
    Uno D3 -> 4.7k -> NodeMCU D5 ; D5 -> 4.7k -> 4.7k -> GND ; GND to GND

  Readings are cleaned in three steps, so a single odd value never counts:
    1. median of the ~6 samples in each minute
    2. median of the last 5 minutes ("smooth" value)
    3. median of each hour, used for the sheet and the forecast

  Watering is recorded only when the sensor confirms it (strict rule):
    - the smooth value rises at least max(25, 12% of the zone's range) above the
      median of the hour before,
    - AND it ends at least half of that above the highest level of the last 4 hours
      (so a value coming back after a dip is not a watering),
    - AND it stays up for 10 minutes.
  "I watered" from a person is recorded only if the sensor confirms within 60 minutes
  (a rise that started up to 30 minutes before the press also counts).
  "🙋 I watered it" is accepted for 2 hours after a confirmed watering.

  Forecast: the drying speed since the last watering (median of the first and
  last 6 hourly values) gives the day the zone will reach its alarm level. A
  heads-up is sent 1 or 2 days before (setting).

  Outliers: soil dries slowly, so a sudden change (more than max(15, 8% of the
  range) within 5 minutes) that comes back is counted as an outlier and ignored.
  A sudden rise is accepted after 45 min or a confirmed watering, a sudden drop
  after 6 hours. One clean value per minute; one row per hour goes to the sheet,
  with the number of outliers in that hour.

  Every button has a typed command too: /help lists them, and they appear in the
  "/" menu in Telegram.

  WiFi: if the connection drops, readings keep being queued, the board retries every
  minute, and it restarts itself if it is still offline after 30 minutes.

  Upload over WiFi: network port "balcony-bot", password OTA_PASS.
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
const long LOW_CONFIRM_S      = 30 * 60;      // below alarm this long before the first reminder
const long REMIND_GAP_S[2]    = {60 * 60, 3 * 60 * 60};
const int  MAX_ALERTS_PER_DAY = 3;
const long SETTLE_S           = 30 * 60;      // "after" value is read 30 min after watering
const long ASK_WHO_S          = 2 * 60 * 60;  // "🙋 I watered it" stays open 2 hours
const long CLAIM_WINDOW_S     = 60 * 60;      // sensor must confirm a button press within 60 min
const long CLAIM_BEFORE_S     = 30 * 60;      // a rise that began up to 30 min before the press counts
const long WATER_COOLDOWN_S   = 3 * 60 * 60;  // one watering per zone per 3 hours
const int  RISE_MIN_RAW       = 25;           // smallest rise that can count as watering
const int  RISE_MIN_PCT       = 12;           // ...or 12% of the zone's range, whichever is bigger
const int  SUSTAIN_MIN        = 10;           // the rise must hold this many minutes
const int  JUMP_MIN_RAW       = 15;           // a change this sudden (in 5 min) is suspicious...
const int  JUMP_MIN_PCT       = 8;            // ...or 8% of the zone's range, whichever is bigger
const long RISE_HOLD_S        = 45 * 60;      // a sudden rise that lasts this long is real
const long DROP_HOLD_S        = 6 * 60 * 60;  // a sudden drop that lasts this long is real
const long SENSOR_FAULT_S     = 30 * 60;
const long LINK_FAULT_S       = 15 * 60;
const long FAULT_MSG_GAP_S    = 6 * 60 * 60;
const int  MAX_AUTO_MSG_HOUR  = 6;
const unsigned long POLL_EVERY_MS   = 1000;
const unsigned long LINK_TIMEOUT_MS = 60000;
const unsigned long SHEET_IDLE_MS   = 15000;  // only talk to Google when Telegram is quiet
const uint32_t MIN_BLOCK_OK   = 6000;         // restart if memory stays below this

// ================== settings (saved in flash) ==================
struct ZoneCfg { int16_t airRaw; int16_t wetRaw; uint8_t alarmPct; };
struct Settings {
  uint32_t magic;
  ZoneCfg z[2];
  uint8_t lang;           // 0 Arabic, 1 English, 255 not chosen
  uint8_t quiet;          // quiet-hours preset (see QUIET[])
  uint8_t lead;           // forecast heads-up: 0 off, 1 = a day before, 2 = two days before
  uint8_t remindOn;       // reminder when the soil gets dry
  uint8_t faultOn;        // sensor fault messages
  char group[24];         // family group chat id ("" = admin only)
  uint32_t lastWatered[2];
  char lastBy[2][28];
};
const uint32_t MAGIC = 0xB41C0E20;
const uint32_t MAGIC_V2 = 0xB41C0E10;
const uint8_t QUIET[4][2] = { {22, 8}, {23, 7}, {0, 9}, {0, 0} };   // last = no quiet hours
// air values measured with the sensors in the air; wet values = peak after the real watering
Settings cfg = { MAGIC, { {356, 529, 35}, {287, 483, 35} }, 255, 1, 1, 1, 1, "",
                 { 1798111800UL, 1798111800UL }, { "", "" } };

// ================== state ==================
enum State : uint8_t { ST_OK, ST_NEED, ST_WATERED };
const int RING = 240;                          // minutes kept for watering detection (4 h)

struct Zone {
  int16_t samples[10]; uint8_t nSamples = 0;     // this minute
  int16_t minMed[5];   uint8_t nMin = 0;         // last 5 minute medians
  int16_t ring[RING];  int ringPos = 0; int ringCount = 0;   // smooth value per minute, 4 h
  int16_t hourly[72];  int hPos = 0;    int hCount = 0;      // hourly medians, 3 days
  int16_t smooth = -1; bool valid = false;
  int16_t trusted = -1;                          // value after outliers are removed (used everywhere)
  uint8_t suspect = 0;                           // 0 none, 1 sudden drop, 2 sudden rise
  time_t suspectSince = 0; int16_t suspectRef = -1;
  int16_t tHist[60]; uint8_t tN = 0;             // trusted value per minute, this hour
  int outliersHour = 0, spikesHour = 0;          // outlier events and single-minute spikes this hour
  int outliersTotal = 0;
  int16_t lastHour = -1;
  State state = ST_OK;
  time_t lowSince = 0;
  int alertsEpisode = 0; time_t nextAlert = 0; int alertsToday = 0;
  char firstAlertId[16] = ""; time_t firstAlertAt = 0;
  bool forecastSent = false; time_t eta = 0; float dropPerDay = 0;
  time_t cooldownUntil = 0;
  time_t downSince = 0; bool faultOpen = false; char faultId[16] = ""; time_t lastFaultMsg = 0;
  int validCnt = 0, recoveries = 0; bool wasValid = true; bool hadDown = false;
};
Zone zn[2];

struct Event {            // a watering confirmed by the sensor
  bool active = false;
  char id[16] = "";
  time_t t = 0;
  int16_t before = -1, after = -1;
  String by;
  bool settled = false, askClosed = false;
  int track = -1;
};
Event ev[2];

struct Claim {            // someone pressed "I watered", waiting for the sensor
  bool active = false;
  time_t t = 0;
  String name;
  int track = -1;
};
Claim cl[2];

struct Track {            // a Telegram message the bot keeps editing
  int msgId = 0;
  String chat;
  uint8_t mask = 0, kind = 0, failMask = 0;   // kind: 0 reminder, 1 watering
  time_t t = 0;
};
Track tracks[4];
int trackNext = 0;

time_t snoozeUntil = 0;
int linkLines = 0;
time_t hourStart = 0;
int lastHourMark = -1, lastDayMark = -1, lastMinuteMark = -1;
int autoMsgHour = -1, autoMsgCount = 0;
time_t linkDownSince = 0; bool linkFaultOpen = false; char linkFaultId[16] = ""; time_t lastLinkFaultMsg = 0;
int lowMemCount = 0;
int lastSheetCode = 0, sheetFails = 0;
int historyLoaded = -1, historyCode = 0;   // result of fetching past readings at start-up
int wifiDrops = 0;
unsigned long wifiLostAt = 0, wifiRetryAt = 0;
unsigned long lastTgActivity = 0;
time_t bootTime = 0;

// ================== Google Sheets queue types ==================
enum ItemType : uint8_t { IT_READING = 1, IT_WATER, IT_WUPDATE, IT_ALERT, IT_AUPDATE, IT_FSTART, IT_FEND };
struct Item {
  uint8_t type, zone;
  time_t ts;
  int16_t v[9];
  uint8_t c[5];
  char id[16];
  char by[25];
};
const int QMAX = 12;
Item q[QMAX];
int qHead = 0, qCount = 0;
unsigned long sheetBackoff = 20000, lastSheetTry = 0;

// ================== globals ==================
X509List cert(TELEGRAM_CERTIFICATE_ROOT);
WiFiClientSecure client;
UniversalTelegramBot bot(BOT_TOKEN, client);
const String ADMIN_ID = CHAT_ID;

SoftwareSerial unoLink(D5, D6);
char linkBuf[40]; uint8_t linkLen = 0;
int linkRaw[2] = {-1, -1};
unsigned long lastLinkMs = 0;
bool linkEver = false;
unsigned long lastPoll = 0;

// ================== texts ==================
#define L(ar, en) (cfg.lang == 1 ? F(en) : F(ar))
const __FlashStringHelper* zName(int z) {
  return z == 0 ? L("الرفوف (الأصص الصغيرة)", "Shelves (small pots)") : L("الأصص الكبيرة", "Big pots");
}
const __FlashStringHelper* zShort(int z) { return z == 0 ? L("الرفوف", "Shelves") : L("الأصص الكبيرة", "Big pots"); }
const __FlashStringHelper* zIcon(int z) { return z == 0 ? F("🌱 ") : F("🪴 "); }
const __FlashStringHelper* zAmount(int z) {
  return z == 0 ? L("كوباية مية لكل أصيص", "1 glass of water per pot") : L("2 كوباية مية لكل أصيص", "2 glasses of water per pot");
}

// ================== helpers ==================
bool timeOk() { return time(nullptr) > 1700000000; }
time_t nowT() { return time(nullptr); }
struct tm localTm(time_t t) { struct tm v; localtime_r(&t, &v); return v; }

int16_t median(int16_t *a, int n) {           // sorts a copy, ignores values <= 0
  int16_t b[60]; int m = 0;
  for (int i = 0; i < n && m < 60; i++) if (a[i] > 0) b[m++] = a[i];
  if (!m) return -1;
  for (int i = 1; i < m; i++) { int16_t x = b[i]; int j = i - 1; while (j >= 0 && b[j] > x) { b[j + 1] = b[j]; j--; } b[j + 1] = x; }
  return b[m / 2];
}

int rangeOf(int z) { return max(1, cfg.z[z].wetRaw - cfg.z[z].airRaw); }
int pctOf(int z, int raw) { return raw <= 0 ? -1 : constrain((long)(raw - cfg.z[z].airRaw) * 100 / rangeOf(z), 0L, 100L); }
int alarmRaw(int z) { return cfg.z[z].airRaw + (long)rangeOf(z) * cfg.z[z].alarmPct / 100; }
int riseNeeded(int z) { return max(RISE_MIN_RAW, rangeOf(z) * RISE_MIN_PCT / 100); }
int jumpOf(int z) { return max(JUMP_MIN_RAW, rangeOf(z) * JUMP_MIN_PCT / 100); }

String hhmm(time_t t) {
  struct tm v = localTm(t);
  int h = v.tm_hour % 12; if (h == 0) h = 12;
  char b[16]; snprintf(b, sizeof(b), "%d:%02d", h, v.tm_min);
  return String(b) + (v.tm_hour < 12 ? L(" ص", " AM") : L(" م", " PM"));
}

String dayName(time_t t) {
  static const char* AR[] = {"الأحد", "الاتنين", "التلات", "الأربع", "الخميس", "الجمعة", "السبت"};
  static const char* EN[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
  struct tm v = localTm(t);
  char b[8]; snprintf(b, sizeof(b), "%d/%d", v.tm_mday, v.tm_mon + 1);
  return String(cfg.lang == 1 ? EN[v.tm_wday] : AR[v.tm_wday]) + " " + b;
}

String countText(long n, bool days) {          // "3 أيام" / "يومين" / "5 hours"
  if (cfg.lang == 1) return String(n) + (days ? (n == 1 ? " day" : " days") : (n == 1 ? " hour" : " hours"));
  if (n == 1) return days ? "يوم" : "ساعة";
  if (n == 2) return days ? "يومين" : "ساعتين";
  if (n <= 10) return String(n) + (days ? " أيام" : " ساعات");
  return String(n) + (days ? " يوم" : " ساعة");
}

String agoText(time_t t) {                     // "منذ 3 أيام — الخميس 24/12 الساعة 1:30 م"
  if (!t) return L("مفيش سقي متسجل", "no watering recorded");
  long s = nowT() - t;
  String m = L("منذ ", "");
  if (s < 3600) m += L("أقل من ساعة", "under an hour");
  else if (s < 86400) m += countText(s / 3600, false);
  else m += countText(s / 86400, true);
  if (cfg.lang == 1) m += " ago";
  m += " — "; m += dayName(t); m += L(" الساعة ", " at "); m += hhmm(t);
  return m;
}

String tsStr(time_t t) {
  struct tm v = localTm(t);
  char b[24];
  snprintf(b, sizeof(b), "%04d-%02d-%02d %02d:%02d:%02d", v.tm_year + 1900, v.tm_mon + 1, v.tm_mday, v.tm_hour, v.tm_min, v.tm_sec);
  return String(b);
}

void makeId(char *out, char prefix, int z) {
  snprintf(out, 16, "%c%lu%c", prefix, (unsigned long)nowT(), z < 0 ? 'L' : (char)('0' + z));
}

bool isQuiet(int hour) {
  uint8_t s = QUIET[cfg.quiet & 3][0], e = QUIET[cfg.quiet & 3][1];
  if (s == e) return false;
  if (s > e) return hour >= s || hour < e;
  return hour >= s && hour < e;
}

String quietText() {
  if (QUIET[cfg.quiet & 3][0] == QUIET[cfg.quiet & 3][1]) return L("مفيش", "none");
  auto hh = [](int h) {
    int x = h % 12; if (x == 0) x = 12;
    return String(x) + (h < 12 ? (cfg.lang == 1 ? "AM" : "ص") : (cfg.lang == 1 ? "PM" : "م"));
  };
  return hh(QUIET[cfg.quiet & 3][0]) + " – " + hh(QUIET[cfg.quiet & 3][1]);
}

String jsonEsc(const String &s) {
  String o; o.reserve(s.length() + 4);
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
void waitMs(unsigned long ms) { unsigned long t0 = millis(); while (millis() - t0 < ms) { ArduinoOTA.handle(); readLink(); delay(10); } }

// value of the smooth ring "ago" minutes back (0 = newest), -1 if unknown
int16_t ringAgo(int z, int ago) {
  Zone &s = zn[z];
  if (ago >= s.ringCount) return -1;
  return s.ring[(s.ringPos - 1 - ago + RING * 2) % RING];
}
int16_t hourAgo(int z, int ago) {
  Zone &s = zn[z];
  if (ago >= s.hCount) return -1;
  return s.hourly[(s.hPos - 1 - ago + 72 * 2) % 72];
}
void pushHour(int z, int16_t v) {
  Zone &s = zn[z];
  s.hourly[s.hPos] = v; s.hPos = (s.hPos + 1) % 72; if (s.hCount < 72) s.hCount++;
}

// ================== settings in flash ==================
const int EE_SIZE = 1400;                      // settings at 0, saved sheet queue at 256
void loadQueue();
void loadSettings() {
  EEPROM.begin(EE_SIZE);
  uint32_t m; EEPROM.get(0, m);
  if (m == MAGIC) { EEPROM.get(0, cfg); }
  else if (m == MAGIC_V2) {                       // keep language and group from the previous version
    struct OldZ { int a, w; };
    struct OldS { uint32_t magic; OldZ z[2]; uint8_t lang, level, qs, qe, summary; char group[24]; } old;
    EEPROM.get(0, old);
    cfg.lang = old.lang; memcpy(cfg.group, old.group, sizeof(cfg.group));
    for (int i = 0; i < 4; i++) if (QUIET[i][0] == old.qs && QUIET[i][1] == old.qe) cfg.quiet = i;
  }
  cfg.group[sizeof(cfg.group) - 1] = 0;
  for (int z = 0; z < 2; z++) {
    cfg.lastBy[z][27] = 0;
    if (cfg.z[z].wetRaw <= cfg.z[z].airRaw + 20) { cfg.z[z].airRaw = z ? 287 : 356; cfg.z[z].wetRaw = z ? 483 : 529; }
    cfg.z[z].alarmPct = constrain(cfg.z[z].alarmPct, 5, 90);
  }
  if (cfg.lead > 2) cfg.lead = 1;
  cfg.quiet &= 3;
  loadQueue();
  EEPROM.end();                                  // frees the RAM copy
}
void saveSettings() { cfg.magic = MAGIC; EEPROM.begin(EE_SIZE); EEPROM.put(0, cfg); EEPROM.end(); }
static_assert(sizeof(Settings) <= 256, "settings too big");

// ================== Google Sheets ==================
Item &qPush(uint8_t type) {
  if (qCount == QMAX) { qHead = (qHead + 1) % QMAX; qCount--; }
  Item &it = q[(qHead + qCount) % QMAX];
  memset(&it, 0, sizeof(it));
  it.type = type; it.ts = nowT();
  qCount++;
  return it;
}

// Rows waiting for the sheet survive a planned restart: they are kept in flash at offset 256.
const uint32_t QMAGIC = 0x51A70001;
void saveQueue() {
  EEPROM.begin(EE_SIZE);
  uint8_t n = qCount;
  EEPROM.put(256, QMAGIC); EEPROM.put(260, n);
  for (int i = 0; i < n; i++) EEPROM.put(264 + i * sizeof(Item), q[(qHead + i) % QMAX]);
  EEPROM.end();
}
void loadQueue() {                               // called while EEPROM is open in loadSettings
  uint32_t m; EEPROM.get(256, m);
  if (m != QMAGIC) return;
  uint8_t n; EEPROM.get(260, n);
  if (n > QMAX) n = 0;
  for (int i = 0; i < n; i++) EEPROM.get(264 + i * sizeof(Item), q[i]);
  qHead = 0; qCount = n;
  EEPROM.put(256, (uint32_t)0); EEPROM.commit();   // use them once
}
void safeRestart(const char *why) {
  Serial.printf("Restart: %s\n", why);
  saveSettings(); saveQueue(); delay(200); ESP.restart();
}
static_assert(264 + QMAX * sizeof(Item) <= EE_SIZE, "queue too big for EEPROM area");

const char* stateCode(uint8_t c) { static const char* S[] = {"OK", "NEEDS_WATER", "WATERED", "SNOOZED"}; return S[c < 4 ? c : 0]; }
const char* sensCode(uint8_t c)  { static const char* S[] = {"OK", "DOWN", "RECOVERED"}; return S[c < 3 ? c : 0]; }
const char* faultName(uint8_t c) { static const char* S[] = {"Shelves", "Big pots", "Uno link"}; return S[c < 3 ? c : 2]; }

void itemJson(const Item &it, String &j) {
  j += F("{\"type\":\"");
  switch (it.type) {
    case IT_READING:
      j += F("reading\",\"ts\":\""); j += tsStr(it.ts);
      j += F("\",\"s1\":"); j += it.v[0]; j += F(",\"s2\":"); j += it.v[1];
      j += F(",\"up1\":"); j += it.v[2]; j += F(",\"up2\":"); j += it.v[3];
      j += F(",\"rs1\":"); j += it.v[4]; j += F(",\"rs2\":"); j += it.v[5]; j += F(",\"rssi\":"); j += it.v[6];
      j += F(",\"o1\":"); j += it.v[7]; j += F(",\"o2\":"); j += it.v[8];
      j += F(",\"state1\":\""); j += stateCode(it.c[0]); j += F("\",\"state2\":\""); j += stateCode(it.c[1]);
      j += F("\",\"sens1\":\""); j += sensCode(it.c[2]); j += F("\",\"sens2\":\""); j += sensCode(it.c[3]);
      j += F("\",\"link\":\""); j += it.c[4] ? "DOWN" : "OK"; j += '"';
      break;
    case IT_WATER:
      j += F("watering\",\"id\":\""); j += it.id; j += F("\",\"ts\":\""); j += tsStr(it.ts);
      j += F("\",\"zone\":"); j += it.zone; j += F(",\"before\":"); j += it.v[0];
      j += F(",\"detected\":\""); j += it.c[0] == 2 ? "manual" : (it.c[0] ? "button+sensor" : "sensor"); j += '"';
      if (it.by[0]) { j += F(",\"by\":\""); j += jsonEsc(it.by); j += '"'; }
      break;
    case IT_WUPDATE:
      j += F("watering_update\",\"id\":\""); j += it.id; j += '"';
      if (it.v[0] >= 0) { j += F(",\"after\":"); j += it.v[0]; }
      if (it.by[0]) { j += F(",\"by\":\""); j += jsonEsc(it.by); j += '"'; }
      break;
    case IT_ALERT:
      j += F("alert\",\"id\":\""); j += it.id; j += F("\",\"ts\":\""); j += tsStr(it.ts);
      j += F("\",\"zone\":"); j += it.zone; j += F(",\"reading\":"); j += it.v[0]; j += F(",\"level\":"); j += it.v[1];
      j += F(",\"kind\":\""); j += it.c[0] == 2 ? "forecast" : (it.c[0] ? "reminder" : "first"); j += '"';
      break;
    case IT_AUPDATE:
      j += F("alert_update\",\"id\":\""); j += it.id; j += F("\",\"minutes\":"); j += it.v[0];
      break;
    case IT_FSTART:
      j += F("fault_start\",\"id\":\""); j += it.id; j += F("\",\"ts\":\""); j += tsStr(it.ts);
      j += F("\",\"sensor\":\""); j += faultName(it.c[0]); j += '"';
      break;
    case IT_FEND:
      j += F("fault_end\",\"id\":\""); j += it.id; j += F("\",\"ts\":\""); j += tsStr(it.ts); j += '"';
      break;
  }
  j += '}';
}

// POST to the Apps Script. Returns the HTTP code. If location != null, the redirect target is stored there.
int sheetPost(const String &body, String *location) {
  client.stop();                                // only one TLS connection at a time
  int code = -1;
  {
    WiFiClientSecure g;
    g.setInsecure();
    static int gSmall = -1;
    if (gSmall < 0) gSmall = g.probeMaxFragmentLength("script.google.com", 443, 2048) ? 1 : 0;
    if (gSmall == 1) g.setBufferSizes(2048, 1024);
    HTTPClient http;
    http.setTimeout(10000);
    http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
    const char* keys[] = {"Location"};
    if (http.begin(g, SHEET_URL)) {
      http.collectHeaders(keys, 1);
      http.addHeader("Content-Type", "application/json");
      code = http.POST(body);
      if (location) *location = http.header("Location");
      http.end();
    }
    g.stop();
  }
  return code;
}

void serviceSheet() {
  if (qCount == 0 || WiFi.status() != WL_CONNECTED || !timeOk()) return;
  if (millis() - lastSheetTry < sheetBackoff) return;
  if (millis() - lastTgActivity < SHEET_IDLE_MS) return;   // keep the bot quick while someone is using it
  lastSheetTry = millis();

  client.stop();                                // free the Telegram connection first
  if (ESP.getMaxFreeBlockSize() < 18000) {      // not enough room for the Google connection
    lastSheetCode = -2; sheetBackoff = 60000;
    if (++sheetFails >= 5 && qCount >= 2) safeRestart("no memory for the sheet");
    return;
  }
  int n = qCount < 4 ? qCount : 4;
  String body; body.reserve(260 * n + 80);
  body += F("{\"key\":\""); body += jsonEsc(SHEET_KEY); body += F("\",\"items\":[");
  for (int i = 0; i < n; i++) { if (i) body += ','; itemJson(q[(qHead + i) % QMAX], body); }
  body += F("]}");
  int code = sheetPost(body, nullptr);
  body = String();
  lastSheetCode = code;
  Serial.printf("Sheet: %d rows -> HTTP %d (heap %u)\n", n, code, ESP.getFreeHeap());
  if (code == 302 || code == 200) { qHead = (qHead + n) % QMAX; qCount -= n; sheetBackoff = qCount ? 4000 : 20000; sheetFails = 0; }
  else {
    sheetBackoff = 120000;
    if (++sheetFails >= 5 && qCount >= 2) safeRestart("sheet keeps failing");   // a fresh start frees the memory
  }
}

// After a restart, fetch the last 72 hourly readings from the sheet so the forecast
// does not have to wait. Needs the updated Code.gs; without it this simply does nothing.
void fetchHistory() {
  String loc;
  String body = String(F("{\"key\":\"")) + jsonEsc(SHEET_KEY) + F("\",\"want\":\"history\",\"items\":[]}");
  int code = sheetPost(body, &loc);
  historyCode = code;
  if (code != 302 || !loc.length()) { Serial.printf("History: HTTP %d\n", code); return; }
  WiFiClientSecure g; g.setInsecure();
  HTTPClient http; http.setTimeout(10000);
  if (!http.begin(g, loc)) return;
  code = http.GET();
  if (code == 200) {
    String txt = http.getString();
    time_t prev = 0; int added = 0;
    int p = 0;
    while (p < (int)txt.length()) {
      int e = txt.indexOf('\n', p); if (e < 0) e = txt.length();
      unsigned long ts; int a, b;
      if (sscanf(txt.c_str() + p, "%lu,%d,%d", &ts, &a, &b) == 3) {
        if (prev) for (long gap = ((long)ts - (long)prev) / 3600 - 1; gap > 0 && gap < 72; gap--) { pushHour(0, -1); pushHour(1, -1); }
        pushHour(0, a); pushHour(1, b); prev = ts; added++;
      }
      p = e + 1;
      yield();
    }
    historyLoaded = added;
    Serial.printf("History: %d hours loaded\n", added);
  } else { historyCode = code; Serial.printf("History GET: HTTP %d\n", code); }
  http.end(); g.stop();
}

// ================== Telegram output ==================
const char KB_EMPTY[] = "[]";

bool autoAllowed() {
  struct tm v = localTm(nowT());
  if (v.tm_hour != autoMsgHour) { autoMsgHour = v.tm_hour; autoMsgCount = 0; }
  if (autoMsgCount >= MAX_AUTO_MSG_HOUR) return false;
  autoMsgCount++;
  return true;
}

String mainKeyboard() {
  if (cfg.lang == 1) return F("[[\"📊 Status\",\"💧 I watered\"],[\"⏰ Snooze\",\"⚙️ Settings\"],[\"❓ Help\"]]");
  return F("[[\"📊 الحالة\",\"💧 سقيت\"],[\"⏰ تأجيل\",\"⚙️ الإعدادات\"],[\"❓ مساعدة\"]]");
}
void sendMenu(const String &chat, const String &text) { bot.sendMessageWithReplyKeyboard(chat, text, "", mainKeyboard(), true); }
bool sendInline(const String &chat, const String &text, const String &kb, int editId = 0) {
  return bot.sendMessageWithInlineKeyboard(chat, text, "", kb, editId);
}
String btn(const String &text, const String &data) {
  String b; b.reserve(text.length() + data.length() + 36);
  b += F("{\"text\":\""); b += jsonEsc(text); b += F("\",\"callback_data\":\""); b += data; b += F("\"}");
  return b;
}

// ================== zone texts ==================
String levelText(int z) {
  if (!zn[z].valid) return L("⚠️ الحساس مش بيرد", "⚠️ sensor not answering");
  String m = String(pctOf(z, zn[z].trusted)) + "%";
  m += L(" (القراية ", " (reading "); m += zn[z].trusted; m += ")";
  if (zn[z].suspect) m += L(" ⚠️ قراية شاذة دلوقتي، متجاهلها", " ⚠️ odd reading right now, ignored");
  return m;
}

String stateText(int z) {
  if (!zn[z].valid) return "";
  switch (zn[z].state) {
    case ST_NEED:    return L("💧 محتاجة مية", "💧 needs water");
    case ST_WATERED: return L("⏳ اتسقت، بستنى المية تتشرب", "⏳ watered, soaking in");
    default:         return L("✅ تمام", "✅ fine");
  }
}

String forecastText(int z) {
  Zone &s = zn[z];
  if (s.state == ST_NEED) return L("دلوقتي", "now");
  if (!s.eta) return L("لسه بحسب (محتاج 12 ساعة قرايات بعد آخر سقي)", "still learning (needs 12 h of readings after watering)");
  long h = (s.eta - nowT()) / 3600;
  String m;
  if (h < 1) m = L("قريب جداً", "very soon");
  else if (h < 36) { m = L("بعد حوالي ", "in about "); m += countText(h, false); }
  else { m = L("بعد حوالي ", "in about "); m += countText((h + 12) / 24, true); }
  m += " ("; m += dayName(s.eta); m += ")";
  return m;
}

String statusText() {
  String m; m.reserve(900);
  m += L("🌿 حالة الزرع\n", "🌿 Plant status\n");
  for (int z = 0; z < 2; z++) {
    Zone &s = zn[z];
    m += "\n"; m += zIcon(z); m += zName(z);
    m += L("\n  الرطوبة: ", "\n  Moisture: "); m += levelText(z);
    m += L("\n  التنبيه عند: ", "\n  Alarm at: "); m += cfg.z[z].alarmPct; m += "%";
    if (s.valid) { m += "\n  "; m += stateText(z); }
    m += L("\n  هتحتاج مية: ", "\n  Needs water: "); m += forecastText(z);
    if (s.dropPerDay > 0.4) {
      m += L("  • بتنشف ", "  • drying "); m += String(s.dropPerDay * 100 / rangeOf(z), 1); m += L("% في اليوم", "% a day");
    }
    m += L("\n  آخر سقي: ", "\n  Last watered: "); m += agoText(cfg.lastWatered[z]);
    if (cfg.lastBy[z][0]) { m += L(" — سقاها ", " — by "); m += cfg.lastBy[z]; }
    m += "\n";
  }
  if (snoozeUntil > nowT()) { m += L("\n⏰ التنبيهات متأجلة لحد ", "\n⏰ Reminders snoozed until "); m += hhmm(snoozeUntil); }
  if (!linkOk()) m += L("\n⚠️ مفيش قرايات جاية من الأردوينو", "\n⚠️ No readings from the Arduino");
  return m;
}

String helpText() {
  return L("🌿 البوت بيفكّرك تسقي الزرع.\n\n"
           "📊 الحالة: الرطوبة، وإمتى هتحتاج مية، وآخر سقي\n"
           "💧 سقيت: اسمك بيتسجل لما الحساس يأكد إن الرطوبة زادت (خلال ساعة)\n"
           "⏰ تأجيل: أجّل التنبيهات\n"
           "⚙️ الإعدادات: حد التنبيه والمعايرة والإشعارات واللغة (للأدمن)\n\n"
           "لما الحساس يلاحظ سقي، البوت يسأل مين: دوس 🙋 أنا اللي سقيت خلال ساعتين.\n\n"
           "⌨️ كل زرار ليه أمر (المنطقة 1 = الرفوف، 2 = الأصص الكبيرة):\n"
           "/status الحالة\n"
           "/watered 1 أو 2 أو both: سقيت\n"
           "/me أنا اللي سقيت\n"
           "/snooze 30 أو 60 أو 180 أو tomorrow أو off\n"
           "/settings الإعدادات\n"
           "/alarm 1 35: نبّهني عند 35%\n"
           "/calair 1: الحساس في الهوا = 0%\n"
           "/calwet 1: لسه متسقية = 100%\n"
           "/forecast 0 أو 1 أو 2: التنبيه المسبق (أيام)\n"
           "/remind on أو off: تذكير لما تنشف\n"
           "/faults on أو off: رسائل الأعطال\n"
           "/quiet 1 أو 2 أو 3 أو 4: ساعات الهدوء (10م–8ص، 11م–7ص، 12م–9ص، بدون)\n"
           "/lang ar أو en\n"
           "/debug حالة البوردة\n"
           "/addwater 1 16:05 تسجيل سقي يدوي (للأدمن)",
           "🌿 This bot reminds you to water the plants.\n\n"
           "📊 Status: moisture, when water is needed, last watering\n"
           "💧 I watered: your name is recorded once the sensor confirms a rise (within 1 hour)\n"
           "⏰ Snooze: postpone reminders\n"
           "⚙️ Settings: alarm level, calibration, notifications, language (admin)\n\n"
           "When the sensor notices watering, the bot asks who: press 🙋 I watered it within 2 hours.\n\n"
           "⌨️ Every button has a command (zone 1 = shelves, 2 = big pots):\n"
           "/status status\n"
           "/watered 1, 2 or both: I watered\n"
           "/me I watered it\n"
           "/snooze 30, 60, 180, tomorrow or off\n"
           "/settings settings\n"
           "/alarm 1 35: remind me at 35%\n"
           "/calair 1: sensor in the air = 0%\n"
           "/calwet 1: just watered = 100%\n"
           "/forecast 0, 1 or 2: heads-up (days)\n"
           "/remind on or off: dry reminder\n"
           "/faults on or off: fault messages\n"
           "/quiet 1, 2, 3 or 4: quiet hours (10pm-8am, 11pm-7am, 12am-9am, none)\n"
           "/lang ar or en\n"
           "/debug board status\n"
           "/addwater 1 16:05 record a watering by hand (admin)");
}

// ================== tracked messages ==================
String trackText(int ti) {
  Track &t = tracks[ti];
  String m; m.reserve(700);
  m += t.kind == 0 ? L("🌱 يلا نسقي الزرع!\n", "🌱 Time to water the plants!\n") : L("💧 سقي\n", "💧 Watering\n");
  time_t now = nowT();
  for (int z = 0; z < 2; z++) {
    if (!(t.mask & (1 << z))) continue;
    m += "\n";
    Event &e = ev[z]; Claim &c = cl[z];
    if (e.active && e.track == ti) {
      m += "✅ "; m += zShort(z); m += L(" اتسقت حوالي ", " watered at about "); m += hhmm(e.t);
      if (e.by.length()) { m += L(" — سقاها ", " — by "); m += e.by; }
      else if (now - e.t < ASK_WHO_S) m += L(" — مين اللي سقى؟", " — who watered?");
      if (e.settled && e.after > 0) {
        m += L("\n   الرطوبة: ", "\n   Moisture: "); m += pctOf(z, e.before); m += "% ← "; m += pctOf(z, e.after); m += "%";
        if (pctOf(z, e.after) < 80) m += L("  🤏 شكل المية قليلة", "  🤏 looks like too little water");
        else m += " 👍";
      } else m += L("\n   ⏳ النتيجة بعد نص ساعة", "\n   ⏳ result in 30 minutes");
    } else if (c.active && c.track == ti) {
      m += "⏳ "; m += zShort(z); m += L(": مستني الحساس يأكد إن ", ": waiting for the sensor to confirm that ");
      m += c.name; m += L(" سقاها (لحد ", " watered it (until "); m += hhmm(c.t + CLAIM_WINDOW_S); m += ")";
    } else if (t.failMask & (1 << z)) {
      m += "❌ "; m += zShort(z); m += L(": ما اتسجلش. الحساس ما لاحظش زيادة كفاية في الرطوبة.", ": not recorded. The sensor saw no clear rise in moisture.");
    } else if (zn[z].state == ST_NEED) {
      m += "💧 "; m += zName(z);
      m += L("\n   الكمية: ", "\n   Amount: "); m += zAmount(z);
      m += L("\n   الرطوبة: ", "\n   Moisture: "); m += levelText(z);
    } else {
      m += "✅ "; m += zShort(z); m += ": "; m += levelText(z);
    }
  }
  return m;
}

String trackKeyboard(int ti) {
  Track &t = tracks[ti];
  time_t now = nowT();
  uint8_t need = 0; bool ask = false;
  for (int z = 0; z < 2; z++) {
    if (!(t.mask & (1 << z))) continue;
    if (ev[z].active && ev[z].track == ti) { if (!ev[z].by.length() && now - ev[z].t < ASK_WHO_S) ask = true; }
    else if (!(cl[z].active && cl[z].track == ti) && zn[z].state == ST_NEED) need |= (1 << z);
  }
  String kb = "[";
  if (need) {
    kb += "[" + btn(L("💧 سقيت", "💧 I watered"), "w:" + String(need)) + "],";
    kb += "[" + btn(L("⏰ أجّل ساعة", "⏰ Snooze 1 h"), "sn:60") + "," + btn(L("🌙 لبكرة", "🌙 Tomorrow"), "sn:t") + "]";
  }
  if (ask) { if (need) kb += ","; kb += "[" + btn(L("🙋 أنا اللي سقيت", "🙋 I watered it"), "me") + "]"; }
  return kb + "]";
}

void renderTrack(int ti) {
  if (ti < 0 || tracks[ti].msgId == 0) return;
  sendInline(tracks[ti].chat, trackText(ti), trackKeyboard(ti), tracks[ti].msgId);
}

int newTrack(uint8_t kind, uint8_t mask, const String &chat, int msgId) {
  int ti = trackNext; trackNext = (trackNext + 1) % 4;
  for (int z = 0; z < 2; z++) { if (ev[z].track == ti) ev[z].track = -1; if (cl[z].track == ti) cl[z].track = -1; }
  tracks[ti].kind = kind; tracks[ti].mask = mask; tracks[ti].chat = chat;
  tracks[ti].msgId = msgId; tracks[ti].t = nowT(); tracks[ti].failMask = 0;
  return ti;
}
int findTrackByMsg(const String &chat, int msgId) {
  for (int i = 0; i < 4; i++) if (tracks[i].msgId == msgId && tracks[i].chat == chat) return i;
  return -1;
}
int latestAlertTrack(int z) {
  int best = -1;
  for (int i = 0; i < 4; i++)
    if (tracks[i].msgId && tracks[i].kind == 0 && (tracks[i].mask & (1 << z)) && nowT() - tracks[i].t < 86400)
      if (best < 0 || tracks[i].t > tracks[best].t) best = i;
  return best;
}

// ================== watering ==================
void setWho(int z, const String &by) {
  Event &e = ev[z];
  if (!e.active || e.by.length() || !by.length()) return;
  e.by = by;
  Item &it = qPush(IT_WUPDATE); strlcpy(it.id, e.id, 16); it.v[0] = -1; strlcpy(it.by, by.c_str(), sizeof(it.by));
  strlcpy(cfg.lastBy[z], by.c_str(), sizeof(cfg.lastBy[z])); saveSettings();
}

// The sensor confirmed a watering of zone z that began at time "start"
void confirmWatering(int z, time_t start, int16_t before) {
  time_t now = nowT();
  Zone &s = zn[z]; Event &e = ev[z]; Claim &c = cl[z];
  e = Event();
  e.active = true; makeId(e.id, 'W', z); e.t = start; e.before = before;
  s.cooldownUntil = now + WATER_COOLDOWN_S;

  if (s.firstAlertId[0]) {
    Item &a = qPush(IT_AUPDATE); strlcpy(a.id, s.firstAlertId, 16);
    a.v[0] = (int16_t)min((long)32000, (long)((now - s.firstAlertAt) / 60));
    s.firstAlertId[0] = 0;
  }
  s.state = ST_WATERED; s.lowSince = 0; s.alertsEpisode = 0; s.forecastSent = false; s.eta = 0;
  cfg.lastWatered[z] = start; cfg.lastBy[z][0] = 0;

  // a pending "I watered" counts if the rise began no more than 30 min before the press
  bool byClaim = c.active && start >= c.t - CLAIM_BEFORE_S;
  int ti = -1;
  if (byClaim) { ti = c.track; e.by = c.name; c.active = false; }
  if (e.by.length()) strlcpy(cfg.lastBy[z], e.by.c_str(), sizeof(cfg.lastBy[z]));
  saveSettings();

  Item &it = qPush(IT_WATER);
  strlcpy(it.id, e.id, 16); it.zone = z; it.ts = start; it.v[0] = before; it.c[0] = e.by.length() ? 1 : 0;
  strlcpy(it.by, e.by.c_str(), sizeof(it.by));

  if (ti < 0) ti = latestAlertTrack(z);
  e.track = ti;
  if (ti >= 0) { tracks[ti].mask |= (1 << z); renderTrack(ti); return; }
  ti = newTrack(1, 1 << z, target(), 0);
  e.track = ti;
  tracks[ti].msgId = sendInline(target(), trackText(ti), trackKeyboard(ti)) ? bot.last_sent_message_id : 0;
}

// Strict detection, run once a minute after the smooth value is updated
void detectWatering(int z, time_t now) {
  Zone &s = zn[z];
  if (now < s.cooldownUntil || s.ringCount < 90) return;
  int need = riseNeeded(z);
  int16_t cur = ringAgo(z, 0);
  if (cur <= 0) return;
  // baseline: median of the hour that ended 20 minutes ago (the rise itself can take ~20 min)
  int16_t tmp[60]; int n = 0;
  for (int a = 20; a < 80; a++) { int16_t v = ringAgo(z, a); if (v > 0) tmp[n++] = v; }
  if (n < 30) return;
  int16_t base = median(tmp, n);
  // highest level of the up-to-4 hours before that (catches a value coming back after a dip)
  int16_t prevMax = base;
  for (int a = 20; a < s.ringCount; a++) { int16_t v = ringAgo(z, a); if (v > prevMax) prevMax = v; }
  if (cur - base < need || cur - prevMax < need / 2) return;
  // it must have stayed up for SUSTAIN_MIN minutes
  for (int a = 0; a < SUSTAIN_MIN; a++) { int16_t v = ringAgo(z, a); if (v <= 0 || v - base < need * 8 / 10) return; }
  Serial.printf("Watering zone %d: base %d, prev max %d, now %d (need %d)\n", z, base, prevMax, cur, need);
  confirmWatering(z, now - 20 * 60, base);
}

// ================== reminders and forecast ==================
void sendAlerts(uint8_t mask) {
  time_t now = nowT();
  for (int z = 0; z < 2; z++) {
    if (!(mask & (1 << z))) continue;
    Zone &s = zn[z];
    s.alertsEpisode++; s.alertsToday++;
    s.nextAlert = s.alertsEpisode >= 3 ? 0 : now + REMIND_GAP_S[s.alertsEpisode - 1];
    Item &it = qPush(IT_ALERT);
    makeId(it.id, 'A', z); it.zone = z; it.v[0] = s.trusted; it.v[1] = alarmRaw(z); it.c[0] = s.alertsEpisode > 1 ? 1 : 0;
    if (s.alertsEpisode == 1) { strlcpy(s.firstAlertId, it.id, 16); s.firstAlertAt = now; }
  }
  int ti = newTrack(0, mask, target(), 0);
  tracks[ti].msgId = sendInline(target(), trackText(ti), trackKeyboard(ti)) ? bot.last_sent_message_id : 0;
}

// Drying speed since the last watering: compare the median of the oldest 6 and newest 6 hourly values
void updateForecast(int z, time_t now) {
  Zone &s = zn[z];
  long hoursSince = cfg.lastWatered[z] ? (long)(now - cfg.lastWatered[z]) / 3600 - 3 : 72;
  int n = min((long)s.hCount, min(72L, hoursSince));
  s.eta = 0; s.dropPerDay = 0;
  if (n < 12) return;
  int16_t first[6], last[6]; int nf = 0, nl = 0, af = 0, al = 0, sumAf = 0, sumAl = 0;
  for (int a = n - 1; a >= 0 && nf < 6; a--) { int16_t v = hourAgo(z, a); if (v > 0) { first[nf++] = v; sumAf += a; } }
  for (int a = 0; a < n && nl < 6; a++) { int16_t v = hourAgo(z, a); if (v > 0) { last[nl++] = v; sumAl += a; } }
  if (nf < 4 || nl < 4) return;
  af = sumAf / nf; al = sumAl / nl;
  float span = af - al;
  if (span < 8) return;
  float perHour = (median(first, nf) - median(last, nl)) / span;
  s.dropPerDay = perHour * 24;
  if (perHour < 0.05) return;                        // not really drying
  int cur = median(last, nl), alarm = alarmRaw(z);
  float hours = cur <= alarm ? 0 : (cur - alarm) / perHour;
  if (hours > 60 * 24) return;                       // more than two months away: no forecast
  s.eta = now + (time_t)(hours * 3600);
}

void sendForecast(int z) {
  Zone &s = zn[z];
  String m; m.reserve(500);
  m += L("🔮 تنبيه مسبق\n\n", "🔮 Heads-up\n\n");
  m += zIcon(z); m += zName(z);
  m += L(" هتحتاج مية ", " will need water "); m += forecastText(z);
  m += L(".\n\nالرطوبة دلوقتي ", ".\n\nMoisture now "); m += pctOf(z, s.trusted); m += "%";
  m += L("، وبتنشف حوالي ", ", drying about "); m += String(s.dropPerDay * 100 / rangeOf(z), 1);
  m += L("% في اليوم.\nالكمية: ", "% a day.\nAmount: "); m += zAmount(z);
  Item &it = qPush(IT_ALERT);
  makeId(it.id, 'A', z); it.zone = z; it.v[0] = s.trusted; it.v[1] = alarmRaw(z); it.c[0] = 2;
  bot.sendMessage(target(), m, "");
}

// ================== faults ==================
void faultLogic(time_t now) {
  bool lok = linkOk();
  if (!lok) {
    if (!linkDownSince) linkDownSince = now;
    if (!linkFaultOpen && now - linkDownSince >= LINK_FAULT_S) {
      linkFaultOpen = true; makeId(linkFaultId, 'F', -1);
      Item &it = qPush(IT_FSTART); strlcpy(it.id, linkFaultId, 16); it.ts = linkDownSince; it.c[0] = 2;
      if (cfg.faultOn && now - lastLinkFaultMsg > FAULT_MSG_GAP_S && autoAllowed()) {
        lastLinkFaultMsg = now;
        bot.sendMessage(target(), String(L("⚠️ مفيش قرايات جاية من الأردوينو من ", "⚠️ No readings from the Arduino for "))
          + String((now - linkDownSince) / 60)
          + L(" دقيقة.\nبص على سلك D3 ← D5 والـGND والكهربا.", " minutes.\nCheck the D3 → D5 wire, GND and power."), "");
      }
    }
  } else if (linkDownSince) {
    if (linkFaultOpen) { Item &it = qPush(IT_FEND); strlcpy(it.id, linkFaultId, 16); }
    linkDownSince = 0; linkFaultOpen = false;
  }
  for (int z = 0; z < 2; z++) {
    Zone &s = zn[z];
    if (!lok) { s.downSince = 0; continue; }
    if (!s.valid) {
      if (!s.downSince) s.downSince = now;
      if (!s.faultOpen && now - s.downSince >= SENSOR_FAULT_S) {
        s.faultOpen = true; makeId(s.faultId, 'F', z);
        Item &it = qPush(IT_FSTART); strlcpy(it.id, s.faultId, 16); it.ts = s.downSince; it.c[0] = z;
        if (cfg.faultOn && now - s.lastFaultMsg > FAULT_MSG_GAP_S && autoAllowed()) {
          s.lastFaultMsg = now;
          bot.sendMessage(target(), String(L("⚠️ حساس ", "⚠️ The ")) + zName(z)
            + L(" مش بيرد من ", " sensor has not answered for ") + String((now - s.downSince) / 60)
            + L(" دقيقة.\nالأردوينو بيحاول يشغّله لوحده. لو فضل كده بص على السلك بتاعه.",
                " minutes.\nThe Arduino keeps restarting it. If it stays like this, check its wire."), "");
        }
      }
    } else if (s.downSince) {
      if (s.faultOpen) { Item &it = qPush(IT_FEND); strlcpy(it.id, s.faultId, 16); }
      s.downSince = 0; s.faultOpen = false;
    }
  }
}

// ================== outliers ==================
// Soil dries slowly. A sudden change that comes back is an outlier: the held value
// is kept and the outlier is counted. A sudden rise that lasts (or a confirmed
// watering) is accepted after 45 min; a sudden drop that lasts is accepted after 6 h.
void trustLogic(int z, int16_t minuteValue, time_t now) {
  Zone &s = zn[z];
  int jump = jumpOf(z);
  int16_t v = s.smooth;
  if (abs(minuteValue - v) > jump) s.spikesHour++;          // one odd minute (already removed by the median)
  if (s.trusted <= 0) { s.trusted = v; return; }
  if (!s.suspect) {
    if (s.trusted - v > jump) { s.suspect = 1; s.suspectSince = now; s.suspectRef = s.trusted; }
    else if (v - s.trusted > jump) { s.suspect = 2; s.suspectSince = now; s.suspectRef = s.trusted; }
    else s.trusted = v;
    return;
  }
  if (abs(v - s.suspectRef) <= jump) {                       // came back: it was an outlier
    s.outliersHour++; s.outliersTotal++;
    Serial.printf("Outlier zone %d: %d min away from %d\n", z, (int)((now - s.suspectSince) / 60), s.suspectRef);
    s.suspect = 0; s.trusted = v;
    return;
  }
  bool watered = ev[z].active && ev[z].t >= s.suspectSince - 30 * 60;
  if ((s.suspect == 2 && (watered || now - s.suspectSince >= RISE_HOLD_S)) ||
      (s.suspect == 1 && now - s.suspectSince >= DROP_HOLD_S)) { s.suspect = 0; s.trusted = v; }
}

// ================== once a minute ==================
void minuteTick(time_t now, int hour) {
  bool lok = linkOk();
  for (int z = 0; z < 2; z++) {
    Zone &s = zn[z];
    int16_t mm = (lok && s.nSamples) ? median(s.samples, s.nSamples) : -1;
    s.nSamples = 0;
    if (s.nMin < 5) s.minMed[s.nMin++] = mm; else { memmove(s.minMed, s.minMed + 1, 4 * sizeof(int16_t)); s.minMed[4] = mm; }
    s.smooth = median(s.minMed, s.nMin);
    s.valid = lok && mm > 0 && s.smooth > 0;
    s.ring[s.ringPos] = s.valid ? s.smooth : -1; s.ringPos = (s.ringPos + 1) % RING; if (s.ringCount < RING) s.ringCount++;
    if (s.valid) trustLogic(z, mm, now);
    if (s.valid && s.tN < 60) s.tHist[s.tN++] = s.trusted;
  }

  faultLogic(now);

  for (int z = 0; z < 2; z++) {
    Zone &s = zn[z]; Event &e = ev[z]; Claim &c = cl[z];
    if (e.active && !e.settled && now - e.t >= SETTLE_S) {
      e.settled = true; e.after = s.valid ? s.smooth : -1;
      Item &it = qPush(IT_WUPDATE); strlcpy(it.id, e.id, 16); it.v[0] = e.after;
      if (s.state == ST_WATERED) s.state = ST_OK;
      renderTrack(e.track);
    }
    if (e.active && !e.askClosed && now - e.t >= ASK_WHO_S) { e.askClosed = true; renderTrack(e.track); }
    if (c.active && now - c.t > CLAIM_WINDOW_S) {            // the sensor never confirmed it
      c.active = false;
      if (c.track >= 0) { tracks[c.track].failMask |= (1 << z); renderTrack(c.track); }
    }
    if (!s.valid) continue;
    detectWatering(z, now);
    if (s.state == ST_WATERED) continue;
    int alarm = alarmRaw(z);
    if (s.trusted >= alarm + 5) { s.lowSince = 0; if (s.state == ST_NEED) { s.state = ST_OK; s.alertsEpisode = 0; } continue; }
    if (s.trusted < alarm && !s.lowSince) s.lowSince = now;
    if (s.state == ST_OK && s.lowSince && now - s.lowSince >= LOW_CONFIRM_S) { s.state = ST_NEED; s.alertsEpisode = 0; s.nextAlert = now; }
  }

  if (isQuiet(hour) || snoozeUntil > now) return;

  // forecast heads-up (one per dry spell)
  if (cfg.lead) for (int z = 0; z < 2; z++) {
    Zone &s = zn[z];
    if (s.state == ST_OK && s.eta && !s.forecastSent && s.eta - now <= (long)cfg.lead * 86400 && s.eta - now > 3 * 3600 && autoAllowed()) {
      s.forecastSent = true; sendForecast(z);
    }
  }

  if (!cfg.remindOn) return;
  uint8_t due = 0;
  for (int z = 0; z < 2; z++) {
    Zone &s = zn[z];
    if (s.state != ST_NEED || !s.valid || s.alertsToday >= MAX_ALERTS_PER_DAY) continue;
    if (s.alertsEpisode == 0 || (s.nextAlert && now >= s.nextAlert)) due |= (1 << z);
  }
  if (!due) return;
  for (int z = 0; z < 2; z++)
    if (!(due & (1 << z)) && zn[z].state == ST_NEED && zn[z].valid && zn[z].alertsToday < MAX_ALERTS_PER_DAY
        && zn[z].nextAlert && zn[z].nextAlert - now < 20 * 60) due |= (1 << z);
  if (autoAllowed()) sendAlerts(due);
}

void hourTick(time_t now) {
  long elapsed = hourStart ? (long)(now - hourStart) : 3600;
  int expected = max(1L, elapsed / 10);
  Item &it = qPush(IT_READING);
  struct tm v = localTm(now); v.tm_min = 0; v.tm_sec = 0; it.ts = mktime(&v);
  for (int z = 0; z < 2; z++) {
    Zone &s = zn[z];
    s.lastHour = s.tN >= 20 ? median(s.tHist, s.tN) : (s.valid ? s.trusted : -1);   // just restarted: use the current value
    s.tN = 0;
    it.v[7 + z] = s.outliersHour; s.outliersHour = 0; s.spikesHour = 0;
    pushHour(z, s.lastHour);
    it.v[z] = s.lastHour;
    it.v[2 + z] = (int16_t)min(100, s.validCnt * 100 / max(expected, linkLines));
    it.v[4 + z] = s.recoveries;
    it.c[z] = (snoozeUntil > now && s.state == ST_NEED) ? 3 : (uint8_t)s.state;
    it.c[2 + z] = !s.valid ? 1 : (s.hadDown ? 2 : 0);
    s.validCnt = 0; s.recoveries = 0; s.hadDown = !s.valid;
    updateForecast(z, now);
  }
  it.v[6] = WiFi.RSSI();
  it.c[4] = linkOk() ? 0 : 1;
  linkLines = 0; hourStart = now;
}

void runClock() {
  if (!timeOk()) return;
  time_t now = nowT();
  struct tm v = localTm(now);
  int minuteMark = v.tm_yday * 1440 + v.tm_hour * 60 + v.tm_min;
  if (minuteMark == lastMinuteMark) return;
  lastMinuteMark = minuteMark;

  if (v.tm_yday != lastDayMark) {
    if (lastDayMark >= 0) for (int z = 0; z < 2; z++) zn[z].alertsToday = 0;
    lastDayMark = v.tm_yday;
  }
  minuteTick(now, v.tm_hour);
  int hourMark = v.tm_yday * 24 + v.tm_hour;
  if (hourMark != lastHourMark) {
    if (lastHourMark >= 0) hourTick(now);
    else { hourStart = now; for (int z = 0; z < 2; z++) updateForecast(z, now); }
    lastHourMark = hourMark;
  }

  // Every 3 days, restart quietly at 04:30 to keep the memory clean (only when nothing is pending)
  if (v.tm_hour == 4 && v.tm_min == 30 && now - bootTime > 72L * 3600 && qCount == 0 &&
      !cl[0].active && !cl[1].active && !(ev[0].active && !ev[0].settled) && !(ev[1].active && !ev[1].settled)) {
    safeRestart("maintenance");
  }

  uint32_t block = ESP.getMaxFreeBlockSize();
  Serial.printf("Uno %d %d | smooth %d %d | heap %u, block %u | queue %d\n",
                linkRaw[0], linkRaw[1], zn[0].smooth, zn[1].smooth, ESP.getFreeHeap(), block, qCount);
  if (block < MIN_BLOCK_OK) {                   // memory too fragmented: restart cleanly
    if (++lowMemCount >= 3) safeRestart("low memory");
  } else lowMemCount = 0;
}

// ================== settings menus ==================
String settingsText() {
  String m; m.reserve(600);
  m += L("⚙️ الإعدادات\n", "⚙️ Settings\n");
  for (int z = 0; z < 2; z++) {
    m += "\n"; m += zIcon(z); m += zShort(z); m += ": ";
    m += zn[z].valid ? String(pctOf(z, zn[z].trusted)) + "%" : String("-");
    m += L(" — التنبيه عند ", " — alarm at "); m += cfg.z[z].alarmPct; m += "%";
  }
  m += L("\n\n🔮 تنبيه مسبق: ", "\n\n🔮 Heads-up: ");
  m += cfg.lead == 0 ? L("مقفول", "off") : cfg.lead == 1 ? L("قبلها بيوم", "1 day before") : L("قبلها بيومين", "2 days before");
  m += L("\n💧 تذكير لما تنشف: ", "\n💧 Dry reminder: "); m += cfg.remindOn ? "✅" : "❌";
  m += L("\n⚠️ رسائل الأعطال: ", "\n⚠️ Fault messages: "); m += cfg.faultOn ? "✅" : "❌";
  m += L("\n🌙 ساعات الهدوء: ", "\n🌙 Quiet hours: "); m += quietText();
  m += L("\n👨‍👩‍👧 الجروب: ", "\n👨‍👩‍👧 Group: "); m += cfg.group[0] ? L("متوصل", "connected") : L("مش متوصل", "not set");
  return m;
}

String settingsKb() {
  return "[[" + btn(String(zIcon(0)) + zShort(0), "z:0") + "," + btn(String(zIcon(1)) + zShort(1), "z:1") + "],"
       + "[" + btn(L("🔔 الإشعارات", "🔔 Notifications"), "nt") + "," + btn(L("🌐 اللغة", "🌐 Language"), "lgm") + "],"
       + "[" + btn(L("✖️ قفل", "✖️ Close"), "x") + "]]";
}

String zoneText(int z) {
  String m; m.reserve(700);
  m += zIcon(z); m += zName(z); m += "\n";
  m += L("\nالرطوبة دلوقتي: ", "\nMoisture now: "); m += levelText(z);
  m += L("\nنبّهني لما توصل: ", "\nRemind me at: "); m += cfg.z[z].alarmPct; m += "%";
  m += L(" (قراية ", " (reading "); m += alarmRaw(z); m += ")";
  m += L("\n\nالمعايرة:\n  0% = الحساس في الهوا (", "\n\nCalibration:\n  0% = sensor in the air (");
  m += cfg.z[z].airRaw; m += L(")\n  100% = بعد السقي على طول (", ")\n  100% = right after watering ("); m += cfg.z[z].wetRaw; m += ")";
  m += L("\n\nالزراير بتحفظ على طول.", "\n\nChanges are saved straight away.");
  return m;
}

String zoneKb(int z) {
  String zs = String(z);
  return "[[" + btn("➖ 5%", "ap:" + zs + ":-5") + "," + btn(String(cfg.z[z].alarmPct) + "%", "z:" + zs) + "," + btn("➕ 5%", "ap:" + zs + ":5") + "],"
       + "[" + btn(L("📏 الحساس في الهوا دلوقتي = 0%", "📏 Sensor in the air now = 0%"), "ca:" + zs) + "],"
       + "[" + btn(L("📏 لسه متسقية دلوقتي = 100%", "📏 Just watered now = 100%"), "cw:" + zs) + "],"
       + "[" + btn(L("↩️ رجوع", "↩️ Back"), "set") + "]]";
}

String notifText() {
  String m; m.reserve(600);
  m += L("🔔 الإشعارات\n\n", "🔔 Notifications\n\n");
  m += L("🔮 تنبيه مسبق: البوت بيحسب سرعة النشفان ويقولك قبلها بيوم أو يومين.\n"
         "💧 تذكير لما تنشف: لما الرطوبة توصل لحد التنبيه (بعد ساعة وبعد 3 ساعات لو ما اتسقتش).\n"
         "⚠️ الأعطال: لو حساس فضل مش بيرد نص ساعة.\n"
         "🌙 ساعات الهدوء: مفيش رسايل فيها.",
         "🔮 Heads-up: the bot works out the drying speed and tells you 1 or 2 days ahead.\n"
         "💧 Dry reminder: when moisture reaches the alarm level (repeated after 1 h and 3 h).\n"
         "⚠️ Faults: a sensor silent for 30 minutes.\n"
         "🌙 Quiet hours: no messages.");
  return m;
}

String notifKb() {
  auto mark = [](bool on) { return on ? String("• ") : String(""); };
  String kb = "[[" + btn(mark(cfg.lead == 1) + String(L("🔮 قبلها بيوم", "🔮 1 day")), "fl:1") + ","
            + btn(mark(cfg.lead == 2) + String(L("بيومين", "2 days")), "fl:2") + ","
            + btn(mark(cfg.lead == 0) + String(L("مقفول", "Off")), "fl:0") + "],";
  kb += "[" + btn(String(L("💧 تذكير لما تنشف ", "💧 Dry reminder ")) + (cfg.remindOn ? "✅" : "❌"), "tr") + "],";
  kb += "[" + btn(String(L("⚠️ رسائل الأعطال ", "⚠️ Fault messages ")) + (cfg.faultOn ? "✅" : "❌"), "tf") + "],";
  uint8_t saved = cfg.quiet;
  kb += "[";
  for (int i = 0; i < 4; i++) {
    cfg.quiet = i;
    String lbl = mark(saved == i) + (i == 3 ? String(L("بدون هدوء", "No quiet")) : String("🌙 ") + quietText());
    kb += btn(lbl, "qh:" + String(i));
    kb += (i == 1) ? "],[" : (i == 3 ? "]" : ",");
  }
  cfg.quiet = saved;
  kb += ",[" + btn(L("↩️ رجوع", "↩️ Back"), "set") + "]]";
  return kb;
}

String langKb() { return "[[" + btn("🇪🇬 عربي", "lg:0") + "," + btn("🇬🇧 English", "lg:1") + "]]"; }
String snoozeKb() {
  return "[[" + btn(L("30 دقيقة", "30 min"), "sn:30") + "," + btn(L("ساعة", "1 hour"), "sn:60") + "," + btn(L("3 ساعات", "3 hours"), "sn:180") + "],["
       + btn(L("لبكرة الصبح", "Tomorrow morning"), "sn:t") + "," + btn(L("إلغاء التأجيل", "Cancel snooze"), "sn:0") + "]]";
}
String waterChoiceKb() {
  return "[[" + btn(L("🌱 الرفوف", "🌱 Shelves"), "w:1") + "," + btn(L("🪴 الأصص الكبيرة", "🪴 Big pots"), "w:2") + "],["
       + btn(L("الاتنين", "Both"), "w:3") + "]]";
}

String debugText() {
  String m; m.reserve(500);
  m += F("🛠 Debug\n");
  m += F("\nUptime: "); m += (long)(nowT() - bootTime) / 3600; m += F(" h");
  m += F("\nHeap: "); m += ESP.getFreeHeap(); m += F(" B, biggest block "); m += ESP.getMaxFreeBlockSize();
  m += F("\nWiFi: "); m += WiFi.RSSI(); m += F(" dBm, IP "); m += WiFi.localIP().toString();
  m += F(", reconnects "); m += wifiDrops;
  m += F("\nHistory from sheet: ");
  if (historyLoaded >= 0) { m += historyLoaded; m += F(" h loaded"); }
  else { m += F("not loaded (HTTP "); m += historyCode; m += F(")"); }
  m += F("\nUno: "); m += linkOk() ? F("OK") : F("DOWN"); m += F(", last line "); m += (millis() - lastLinkMs) / 1000; m += F(" s ago");
  for (int z = 0; z < 2; z++) {
    m += F("\nZone "); m += z; m += F(": raw "); m += linkRaw[z]; m += F(", smooth "); m += zn[z].smooth;
    m += F(", trusted "); m += zn[z].trusted; m += zn[z].suspect ? (zn[z].suspect == 1 ? F(" (drop?)") : F(" (rise?)")) : F("");
    m += F(", outliers "); m += zn[z].outliersTotal;
    m += F(", hour "); m += zn[z].lastHour; m += F(", rise needed "); m += riseNeeded(z);
    m += F(", drop/day "); m += String(zn[z].dropPerDay, 1); m += F(", history "); m += zn[z].hCount; m += F(" h");
  }
  m += F("\nSheet queue: "); m += qCount; m += F(", last HTTP "); m += lastSheetCode;
  return m;
}

// ================== the "/" command list shown in Telegram ==================
void setCommandList() {
  // the whole list lives in flash (F), so it takes no RAM
  if (cfg.lang == 1) bot.setMyCommands(F("[{\"command\":\"status\",\"description\":\"Status\"},{\"command\":\"watered\",\"description\":\"I watered: /watered 1, 2 or both\"},{\"command\":\"me\",\"description\":\"I watered it\"},{\"command\":\"snooze\",\"description\":\"Snooze: 30, 60, 180, tomorrow or off\"},{\"command\":\"settings\",\"description\":\"Settings\"},{\"command\":\"alarm\",\"description\":\"Alarm level: /alarm 1 35\"},{\"command\":\"calair\",\"description\":\"Calibrate 0% (in the air): /calair 1\"},{\"command\":\"calwet\",\"description\":\"Calibrate 100% (after watering): /calwet 1\"},{\"command\":\"forecast\",\"description\":\"Heads-up in days: 0, 1 or 2\"},{\"command\":\"remind\",\"description\":\"Dry reminder: on or off\"},{\"command\":\"faults\",\"description\":\"Fault messages: on or off\"},{\"command\":\"quiet\",\"description\":\"Quiet hours: 1, 2, 3 or 4\"},{\"command\":\"lang\",\"description\":\"Language: ar or en\"},{\"command\":\"help\",\"description\":\"Help and all commands\"},{\"command\":\"debug\",\"description\":\"Board status (admin)\"},{\"command\":\"addwater\",\"description\":\"Manual watering: /addwater 1 16:05\"}]"));
  else bot.setMyCommands(F("[{\"command\":\"status\",\"description\":\"الحالة\"},{\"command\":\"watered\",\"description\":\"سقيت: /watered 1 أو 2 أو both\"},{\"command\":\"me\",\"description\":\"أنا اللي سقيت\"},{\"command\":\"snooze\",\"description\":\"تأجيل: 30 أو 60 أو 180 أو tomorrow أو off\"},{\"command\":\"settings\",\"description\":\"الإعدادات\"},{\"command\":\"alarm\",\"description\":\"حد التنبيه: /alarm 1 35\"},{\"command\":\"calair\",\"description\":\"معايرة 0% (في الهوا): /calair 1\"},{\"command\":\"calwet\",\"description\":\"معايرة 100% (بعد السقي): /calwet 1\"},{\"command\":\"forecast\",\"description\":\"التنبيه المسبق بالأيام: 0 أو 1 أو 2\"},{\"command\":\"remind\",\"description\":\"تذكير لما تنشف: on أو off\"},{\"command\":\"faults\",\"description\":\"رسائل الأعطال: on أو off\"},{\"command\":\"quiet\",\"description\":\"ساعات الهدوء: 1 أو 2 أو 3 أو 4\"},{\"command\":\"lang\",\"description\":\"اللغة: ar أو en\"},{\"command\":\"help\",\"description\":\"المساعدة وكل الأوامر\"},{\"command\":\"debug\",\"description\":\"حالة البوردة (للأدمن)\"},{\"command\":\"addwater\",\"description\":\"سقي يدوي: /addwater 1 16:05\"}]"));
}

// ================== incoming ==================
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
    uint8_t wake = QUIET[cfg.quiet][1] ? QUIET[cfg.quiet][1] : 8;
    struct tm v = localTm(now + (localTm(now).tm_hour >= wake ? 86400 : 0));
    v.tm_hour = wake; v.tm_min = 0; v.tm_sec = 0;
    snoozeUntil = mktime(&v);
  } else snoozeUntil = minutes ? now + minutes * 60 : 0;
  for (int z = 0; z < 2; z++) if (zn[z].state == ST_NEED && snoozeUntil) zn[z].nextAlert = snoozeUntil;
}
String snoozeDone() {
  if (!snoozeUntil || snoozeUntil <= nowT()) return L("🔔 التأجيل اتلغى.", "🔔 Snooze cancelled.");
  return String(L("⏰ التنبيهات متأجلة لحد ", "⏰ Reminders snoozed until ")) + hhmm(snoozeUntil);
}

// "I watered" pressed for the zones in mask
void claimWatering(uint8_t mask, const String &name, const String &chat, int mid) {
  time_t now = nowT();
  int ti = findTrackByMsg(chat, mid);
  if (ti < 0) ti = newTrack(1, mask, chat, mid); else tracks[ti].mask |= mask;
  for (int z = 0; z < 2; z++) {
    if (!(mask & (1 << z))) continue;
    tracks[ti].failMask &= ~(1 << z);
    Event &e = ev[z];
    if (e.active && now - e.t < ASK_WHO_S) {           // the sensor already saw it: name it now
      if (!e.by.length()) setWho(z, name);
      if (e.track < 0) e.track = ti;
      continue;
    }
    Claim &c = cl[z];
    c.active = true; c.t = now; c.name = name; c.track = ti;
  }
  renderTrack(ti);
}

void handleCallback(telegramMessage &m) {
  String d = m.text, chat = m.chat_id;
  int mid = m.message_id;
  bool admin = isAdmin(m.from_id);

  if (d == "st") { bot.answerCallbackQuery(m.query_id); sendInline(chat, statusText(), "[[" + btn(L("🔄 تحديث", "🔄 Refresh"), "st") + "]]", mid); return; }
  if (d == "me") {
    int ti = findTrackByMsg(chat, mid);
    bool done = false;
    if (ti >= 0) for (int z = 0; z < 2; z++)
      if (ev[z].active && ev[z].track == ti && !ev[z].by.length() && nowT() - ev[z].t < ASK_WHO_S) { setWho(z, m.from_name); done = true; }
    bot.answerCallbackQuery(m.query_id, done ? String(L("شكراً يا ", "Thanks, ")) + m.from_name + " 🌱"
                                             : String(L("الوقت خلص أو اتسجل قبل كده", "Too late, or already recorded")));
    if (ti >= 0) renderTrack(ti);
    return;
  }
  if (d.startsWith("w:")) {
    bot.answerCallbackQuery(m.query_id, L("تمام، هتأكد من الحساس", "OK, checking with the sensor"));
    claimWatering(d.substring(2).toInt() & 3, m.from_name, chat, mid);
    return;
  }
  if (d.startsWith("sn:")) {
    String a = d.substring(3);
    doSnooze(a == "t" ? 0 : a.toInt(), a == "t");
    bot.answerCallbackQuery(m.query_id, snoozeDone());
    if (findTrackByMsg(chat, mid) < 0) sendInline(chat, snoozeDone(), KB_EMPTY, mid);
    return;
  }
  if (d.startsWith("lg:")) {
    if (!admin && cfg.lang != 255) { bot.answerCallbackQuery(m.query_id, L("للأدمن بس", "Admin only")); return; }
    cfg.lang = d.substring(3).toInt() == 1 ? 1 : 0; saveSettings();
    bot.answerCallbackQuery(m.query_id, "✅");
    setCommandList();
    sendInline(chat, L("✅ اللغة: عربي", "✅ Language: English"), KB_EMPTY, mid);
    sendMenu(chat, helpText());
    return;
  }

  if (!admin) { bot.answerCallbackQuery(m.query_id, L("الإعدادات للأدمن بس", "Settings are admin-only"), true); return; }
  bot.answerCallbackQuery(m.query_id);

  if (d == "set") sendInline(chat, settingsText(), settingsKb(), mid);
  else if (d == "x") sendInline(chat, L("⚙️ اتقفلت.", "⚙️ Closed."), KB_EMPTY, mid);
  else if (d.startsWith("z:")) { int z = d.substring(2).toInt() & 1; sendInline(chat, zoneText(z), zoneKb(z), mid); }
  else if (d.startsWith("ap:")) {
    int z = d.substring(3, 4).toInt() & 1;
    cfg.z[z].alarmPct = constrain((int)cfg.z[z].alarmPct + d.substring(5).toInt(), 5, 90);
    saveSettings();
    for (int k = 0; k < 2; k++) updateForecast(k, nowT());
    sendInline(chat, zoneText(z), zoneKb(z), mid);
  }
  else if (d.startsWith("ca:") || d.startsWith("cw:")) {
    int z = d.substring(3).toInt() & 1;
    if (!zn[z].valid) { sendInline(chat, String(L("⚠️ الحساس مش بيرد دلوقتي.\n\n", "⚠️ That sensor is not answering now.\n\n")) + zoneText(z), zoneKb(z), mid); return; }
    if (d[1] == 'a') cfg.z[z].airRaw = zn[z].smooth; else cfg.z[z].wetRaw = zn[z].smooth;
    if (cfg.z[z].wetRaw <= cfg.z[z].airRaw + 20) cfg.z[z].wetRaw = cfg.z[z].airRaw + 20;
    saveSettings();
    sendInline(chat, String(L("✅ اتسجل.\n\n", "✅ Saved.\n\n")) + zoneText(z), zoneKb(z), mid);
  }
  else if (d == "nt") sendInline(chat, notifText(), notifKb(), mid);
  else if (d.startsWith("fl:")) { cfg.lead = d.substring(3).toInt() % 3; saveSettings(); sendInline(chat, notifText(), notifKb(), mid); }
  else if (d == "tr") { cfg.remindOn = !cfg.remindOn; saveSettings(); sendInline(chat, notifText(), notifKb(), mid); }
  else if (d == "tf") { cfg.faultOn = !cfg.faultOn; saveSettings(); sendInline(chat, notifText(), notifKb(), mid); }
  else if (d.startsWith("qh:")) { cfg.quiet = d.substring(3).toInt() & 3; saveSettings(); sendInline(chat, notifText(), notifKb(), mid); }
  else if (d == "lgm") sendInline(chat, "🌐 اختار اللغة / Choose the language", langKb(), mid);
}

// zone argument: 1 / 2 / both, or the zone's name
uint8_t zoneMask(const String &a) {
  String x = a; x.toLowerCase();
  if (x == "1" || x == "shelves" || x == "رفوف" || x == "الرفوف") return 1;
  if (x == "2" || x == "big" || x == "pots" || x == "كبيرة" || x == "الكبيرة") return 2;
  if (x == "both" || x == "3" || x == "all" || x == "الاتنين" || x == "الكل") return 3;
  return 0;
}

// Typed alternatives for every button
void typedCommand(const String &t, const String &chat, const String &name, bool admin) {
  String cmd = t, a1, a2;
  int sp = t.indexOf(' ');
  if (sp > 0) { cmd = t.substring(0, sp); a1 = t.substring(sp + 1); a1.trim(); int sp2 = a1.indexOf(' '); if (sp2 > 0) { a2 = a1.substring(sp2 + 1); a2.trim(); a1 = a1.substring(0, sp2); } }
  cmd.toLowerCase(); a1.toLowerCase(); a2.toLowerCase();
  auto reply = [&](const String &msg) { bot.sendMessage(chat, msg, ""); };
  auto onOff = [&](const String &a) { return a == "on" || a == "1" || a == "تشغيل" ? 1 : (a == "off" || a == "0" || a == "إيقاف" ? 0 : -1); };

  if (cmd == "/watered") {
    uint8_t mask = zoneMask(a1);
    if (!mask) { sendInline(chat, L("💧 سقيت أنهي منطقة؟", "💧 Which zone did you water?"), waterChoiceKb()); return; }
    if (sendInline(chat, "⏳", KB_EMPTY)) claimWatering(mask, name, chat, bot.last_sent_message_id);
    return;
  }
  if (cmd == "/me") {
    bool done = false;
    for (int z = 0; z < 2; z++)
      if (ev[z].active && !ev[z].by.length() && nowT() - ev[z].t < ASK_WHO_S) { setWho(z, name); renderTrack(ev[z].track); done = true; }
    reply(done ? String(L("شكراً يا ", "Thanks, ")) + name + " 🌱" : String(L("مفيش سقي متسجل من غير اسم في آخر ساعتين.", "No unnamed watering in the last 2 hours.")));
    return;
  }
  if (cmd == "/snooze" && a1.length()) {
    if (a1 == "tomorrow" || a1 == "بكرة") doSnooze(0, true);
    else if (a1 == "off" || a1 == "0") doSnooze(0, false);
    else doSnooze(constrain(a1.toInt(), 1, 24 * 60), false);
    reply(snoozeDone());
    return;
  }

  if (cmd == "/addwater") {
    if (!admin) { reply(L("الأمر ده للأدمن بس.", "Admin only.")); return; }
    uint8_t mask = zoneMask(a1);
    int hh = -1, mi = 0; String who = name;
    if (a2.length()) {
      String tm = a2; int sp3 = a2.indexOf(' ');
      if (sp3 > 0) { tm = a2.substring(0, sp3); who = a2.substring(sp3 + 1); who.trim(); }
      sscanf(tm.c_str(), "%d:%d", &hh, &mi);
    }
    if (!mask || hh < 0 || hh > 23 || mi < 0 || mi > 59) {
      reply(L("مثال: /addwater 1 16:05  أو  /addwater both 16:05 أحمد\n(الوقت بتاع النهارده بنظام 24 ساعة)",
              "Example: /addwater 1 16:05  or  /addwater both 16:05 Ahmed\n(today's time, 24-hour clock)"));
      return;
    }
    struct tm v = localTm(nowT()); v.tm_hour = hh; v.tm_min = mi; v.tm_sec = 0;
    time_t at = mktime(&v);
    if (at > nowT()) at -= 86400;                          // a time later than now means yesterday
    for (int z = 0; z < 2; z++) {
      if (!(mask & (1 << z))) continue;
      Item &it = qPush(IT_WATER);
      makeId(it.id, 'M', z); it.zone = z; it.ts = at; it.v[0] = -1; it.c[0] = 2;
      strlcpy(it.by, who.c_str(), sizeof(it.by));
      if (at > (time_t)cfg.lastWatered[z]) { cfg.lastWatered[z] = at; strlcpy(cfg.lastBy[z], who.c_str(), sizeof(cfg.lastBy[z])); }
      zn[z].forecastSent = false; zn[z].lowSince = 0;
      if (zn[z].state == ST_NEED) { zn[z].state = ST_OK; zn[z].alertsEpisode = 0; }
      updateForecast(z, nowT());
    }
    saveSettings();
    reply(String(L("✅ اتسجل سقي يدوي ", "✅ Manual watering recorded ")) + dayName(at) + L(" الساعة ", " at ") + hhmm(at) + " — " + who);
    return;
  }

  // the rest are settings
  bool isSetting = cmd == "/alarm" || cmd == "/calair" || cmd == "/calwet" || cmd == "/forecast" || cmd == "/remind" ||
                   cmd == "/faults" || cmd == "/quiet" || cmd == "/lang";
  if (!isSetting) { reply(L("مش فاهم الأمر ده. ابعت /help", "Unknown command. Send /help")); return; }
  if (!admin) { reply(L("الإعدادات للأدمن بس.", "Settings are admin-only.")); return; }

  if (cmd == "/alarm") {
    uint8_t mask = zoneMask(a1); int pct = a2.toInt();
    if (!mask || mask == 3 || pct < 5 || pct > 90) { reply(L("مثال: /alarm 1 35  (المنطقة 1 أو 2، والنسبة من 5 لـ90)", "Example: /alarm 1 35  (zone 1 or 2, percent 5 to 90)")); return; }
    int z = mask == 1 ? 0 : 1;
    cfg.z[z].alarmPct = pct; saveSettings(); updateForecast(z, nowT());
    reply(zoneText(z));
  }
  else if (cmd == "/calair" || cmd == "/calwet") {
    uint8_t mask = zoneMask(a1);
    if (!mask || mask == 3) { reply(L("مثال: /calair 1  أو  /calwet 2", "Example: /calair 1  or  /calwet 2")); return; }
    int z = mask == 1 ? 0 : 1;
    if (!zn[z].valid) { reply(L("⚠️ الحساس مش بيرد دلوقتي.", "⚠️ That sensor is not answering now.")); return; }
    if (cmd == "/calair") cfg.z[z].airRaw = zn[z].smooth; else cfg.z[z].wetRaw = zn[z].smooth;
    if (cfg.z[z].wetRaw <= cfg.z[z].airRaw + 20) cfg.z[z].wetRaw = cfg.z[z].airRaw + 20;
    saveSettings();
    reply(String(L("✅ اتسجل.\n\n", "✅ Saved.\n\n")) + zoneText(z));
  }
  else if (cmd == "/forecast") {
    if (a1 != "0" && a1 != "1" && a1 != "2") { reply(L("مثال: /forecast 1  (0 مقفول، 1 قبلها بيوم، 2 قبلها بيومين)", "Example: /forecast 1  (0 off, 1 or 2 days before)")); return; }
    cfg.lead = a1.toInt(); saveSettings(); reply(settingsText());
  }
  else if (cmd == "/remind" || cmd == "/faults") {
    int v = onOff(a1);
    if (v < 0) { reply(cmd + L(" on  أو  ", " on  or  ") + cmd + " off"); return; }
    if (cmd == "/remind") cfg.remindOn = v; else cfg.faultOn = v;
    saveSettings(); reply(settingsText());
  }
  else if (cmd == "/quiet") {
    int i = a1.toInt();
    if (i < 1 || i > 4) { reply(L("مثال: /quiet 2  (1 = 10م–8ص، 2 = 11م–7ص، 3 = 12م–9ص، 4 = بدون)", "Example: /quiet 2  (1 = 10pm-8am, 2 = 11pm-7am, 3 = 12am-9am, 4 = none)")); return; }
    cfg.quiet = i - 1; saveSettings(); reply(settingsText());
  }
  else if (cmd == "/lang") {
    if (a1 != "ar" && a1 != "en") { reply("/lang ar  |  /lang en"); return; }
    cfg.lang = a1 == "en" ? 1 : 0; saveSettings(); setCommandList(); sendMenu(chat, helpText());
  }
}

void handleText(telegramMessage &m) {
  String t = cleanText(m.text), chat = m.chat_id;
  bool admin = isAdmin(m.from_id);

  if (t == "/setgroup") {
    if (!admin) { bot.sendMessage(chat, L("الأمر ده للأدمن بس.", "Admin only."), ""); return; }
    if (chat == ADMIN_ID) { bot.sendMessage(chat, L("ابعت /setgroup جوه الجروب نفسه.", "Send /setgroup inside the group itself."), ""); return; }
    strlcpy(cfg.group, chat.c_str(), sizeof(cfg.group)); saveSettings();
    sendMenu(chat, L("✅ التنبيهات هتيجي في الجروب ده.", "✅ Reminders will come to this group."));
    return;
  }
  if (t == "/unsetgroup" && admin) { cfg.group[0] = 0; saveSettings(); bot.sendMessage(chat, L("✅ التنبيهات هتيجي ليك انت بس.", "✅ Reminders will come to you only."), ""); return; }
  if (!allowedChat(chat)) {
    if (chat.startsWith("-") && admin) bot.sendMessage(chat, L("ابعت /setgroup علشان التنبيهات تيجي هنا.", "Send /setgroup to get reminders here."), "");
    return;
  }

  if (t == "/start" || t == "/menu" || t == "/help" || is(t, "❓ مساعدة", "❓ Help", "مساعدة")) {
    if (cfg.lang == 255 && admin) { sendInline(chat, "🌐 اختار اللغة / Choose the language", langKb()); return; }
    sendMenu(chat, helpText());
  }
  else if (t == "/status" || is(t, "📊 الحالة", "📊 Status", "حالة")) sendInline(chat, statusText(), "[[" + btn(L("🔄 تحديث", "🔄 Refresh"), "st") + "]]");
  else if (t == "/snooze" || is(t, "⏰ تأجيل", "⏰ Snooze", "أجل")) sendInline(chat, L("⏰ أجّل التنبيهات قد إيه؟", "⏰ Snooze reminders for how long?"), snoozeKb());
  else if (is(t, "💧 سقيت", "💧 I watered", "سقيت"))
    sendInline(chat, L("💧 سقيت أنهي منطقة؟\nاسمك هيتسجل لما الحساس يأكد إن الرطوبة زادت خلال ساعة.",
                       "💧 Which zone did you water?\nYour name is recorded once the sensor confirms a rise within an hour."), waterChoiceKb());
  else if (t == "/settings" || is(t, "⚙️ الإعدادات", "⚙️ Settings", "إعدادات")) {
    if (!admin) { bot.sendMessage(chat, L("الإعدادات للأدمن بس.", "Settings are admin-only."), ""); return; }
    sendInline(chat, settingsText(), settingsKb());
  }
  else if (admin && t == "/debug") bot.sendMessage(chat, debugText(), "");
  else if (t.startsWith("/")) typedCommand(t, chat, m.from_name, admin);
}

void handleUpdate(telegramMessage &m) {
  lastTgActivity = millis();
  if (m.type == "callback_query") {
    if (!allowedChat(m.chat_id) && !(isAdmin(m.from_id) && m.text.startsWith("lg:"))) { bot.answerCallbackQuery(m.query_id); return; }
    handleCallback(m);
  } else if (m.type == "message") handleText(m);
}

// ================== the Uno link ==================
void onLine(int a, int b) {
  linkRaw[0] = a; linkRaw[1] = b;
  lastLinkMs = millis(); linkEver = true; linkLines++;
  int v[2] = {a, b};
  for (int z = 0; z < 2; z++) {
    Zone &s = zn[z];
    bool ok = v[z] > 0;
    if (ok && s.nSamples < 10) s.samples[s.nSamples++] = v[z];
    if (ok) s.validCnt++;
    if (ok && !s.wasValid) s.recoveries++;
    if (!ok) s.hadDown = true;
    s.wasValid = ok;
  }
}

void readLink() {
  while (unoLink.available()) {
    char ch = unoLink.read();
    if (ch == '\n') {
      linkBuf[linkLen] = 0;
      int a, b;
      if (sscanf(linkBuf, "M,%d,%d", &a, &b) == 2) onLine(a, b);
      linkLen = 0;
    } else if (ch != '\r' && linkLen < sizeof(linkBuf) - 1) linkBuf[linkLen++] = ch;
  }
}

// ================== setup and loop ==================
void setup() {
  loadSettings();
  Serial.begin(74880);
  unoLink.begin(9600);

  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  Serial.print("WiFi");
  unsigned long w0 = millis();
  while (WiFi.status() != WL_CONNECTED) {
    delay(500); Serial.print("."); readLink();
    if (millis() - w0 > 120000UL) ESP.restart();          // no WiFi for 2 minutes: start again
  }
  Serial.println(" OK");

  ArduinoOTA.setHostname("balcony-bot");
  ArduinoOTA.setPassword(OTA_PASS);
  ArduinoOTA.begin();

  configTime(TZ_INFO, "pool.ntp.org", "time.google.com");
  for (int i = 0; i < 40 && !timeOk(); i++) waitMs(500);
  bootTime = nowT();

  fetchHistory();
  for (int i = 0; i < 4 && qCount; i++) { lastSheetTry = 0; sheetBackoff = 0; lastTgActivity = millis() - SHEET_IDLE_MS - 1; serviceSheet(); }

  client.setTrustAnchors(&cert);
  bot.longPoll = 0;
  bot.maxMessageLength = 3000;
  if (client.probeMaxFragmentLength("api.telegram.org", 443, 4096)) client.setBufferSizes(4096, 512);

  // build the first smooth values from the first 30 seconds of readings
  unsigned long t0 = millis();
  while (millis() - t0 < 30000) waitMs(10);
  for (int z = 0; z < 2; z++) {
    Zone &s = zn[z];
    s.smooth = s.nSamples ? median(s.samples, s.nSamples) : -1;
    s.valid = s.smooth > 0; s.wasValid = s.valid; s.trusted = s.smooth;
    for (int i = 0; i < 5; i++) s.minMed[i] = s.smooth;
    s.nMin = 5; s.nSamples = 0;
  }

  setCommandList();
  if (cfg.lang == 255) sendInline(ADMIN_ID, "🌐 اختار اللغة / Choose the language", langKb());
  else sendMenu(ADMIN_ID, String(L("🌿 البوت اشتغل.\n\n", "🌿 The bot is running.\n\n")) + statusText());
}

void loop() {
  ArduinoOTA.handle();
  readLink();
  if (WiFi.status() != WL_CONNECTED) {
    // keep reading the sensors and queueing rows while offline, and try to reconnect every minute
    if (!wifiLostAt) { wifiLostAt = millis(); wifiDrops++; }
    if (millis() - wifiRetryAt > 60000UL) { wifiRetryAt = millis(); WiFi.disconnect(); WiFi.begin(WIFI_SSID, WIFI_PASS); }
    if (millis() - wifiLostAt > 30UL * 60000UL) { safeRestart("offline 30 min"); }   // still offline after 30 min
    runClock();
    delay(20);
    return;
  }
  wifiLostAt = 0;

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
  runClock();
  serviceSheet();
}
