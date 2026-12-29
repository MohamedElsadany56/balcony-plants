/**
 * Balcony Plants logger - Google Apps Script
 *
 * Receives data from the NodeMCU and writes it to this spreadsheet:
 *   Readings        one row every hour
 *   Waterings       one row as soon as a watering is detected (who watered, before/after)
 *   Alerts          one row per Telegram watering reminder
 *   Sensor Faults   one row per sensor/link outage longer than 30 minutes
 *   Daily Summary   one row per day, built automatically
 *
 * Weather (temperature + humidity) for Sadat City, Menoufia comes from
 * Open-Meteo (free, no account) and is added to every row.
 *
 * SETUP: change SECRET below, then run "setup" once, then Deploy as a web app.
 */

// ===== CHANGE THIS: the same password goes into secrets.h on the NodeMCU =====
const SECRET = 'change-me-to-something-long';

const TZ = 'Africa/Cairo';
const LAT = 30.37, LON = 30.52;              // Sadat City, Menoufia
const ZONES = ['Shelves', 'Big pots'];

const SHEETS = {
  'Readings': ['Time', 'Shelves raw', 'Big pots raw', 'Shelves state', 'Big pots state',
               'Shelves sensor', 'Big pots sensor', 'Shelves uptime %', 'Big pots uptime %',
               'Shelves restarts', 'Big pots restarts', 'Temp °C', 'Humidity %', 'WiFi dBm', 'Uno link',
               'Shelves outliers', 'Big pots outliers'],
  'Waterings': ['Time', 'Zone', 'Before', 'After', 'Rise', 'Hours since last', 'Watered by',
                'Detected by', 'Temp °C', 'ID'],
  'Alerts': ['Time', 'Zone', 'Reading', 'Alarm level', 'Type', 'Watered after (min)', 'ID'],
  'Sensor Faults': ['Start', 'End', 'Sensor', 'Duration (min)', 'Status', 'ID'],
  'Daily Summary': ['Date',
                    'Shelves min', 'Shelves max', 'Shelves avg', 'Shelves drying /day', 'Shelves waterings',
                    'Big pots min', 'Big pots max', 'Big pots avg', 'Big pots drying /day', 'Big pots waterings',
                    'Watered by', 'Temp min °C', 'Temp max °C', 'Humidity avg %',
                    'Shelves uptime %', 'Big pots uptime %', 'Faults']
};

// ---------------------------------------------------------------- menu & setup

function onOpen() {
  SpreadsheetApp.getUi().createMenu('Balcony')
    .addItem('Set up sheets', 'setup')
    .addItem('Rebuild daily summary', 'rebuildDailySummary')
    .addItem('Add a test reading', 'testReading')
    .addToUi();
}

/** Creates the five tabs with headers. Safe to run again: it never deletes data. */
function setup() {
  const ss = SpreadsheetApp.getActive();
  ss.setSpreadsheetTimeZone(TZ);
  Object.keys(SHEETS).forEach(function (name) {
    let sh = ss.getSheetByName(name);
    if (!sh) sh = ss.insertSheet(name);
    const head = SHEETS[name];
    sh.getRange(1, 1, 1, head.length).setValues([head])
      .setFontWeight('bold').setBackground('#e8f0e8');
    sh.setFrozenRows(1);
    sh.getRange('A:A').setNumberFormat(name === 'Daily Summary' ? 'yyyy-mm-dd' : 'yyyy-mm-dd hh:mm');
    if (name === 'Sensor Faults') sh.getRange('B:B').setNumberFormat('yyyy-mm-dd hh:mm');
  });
  const first = ss.getSheetByName('Sheet1');
  if (first && first.getLastRow() === 0 && ss.getSheets().length > 1) ss.deleteSheet(first);
}

// ---------------------------------------------------------------- web app

/** Browser check: open the web app link and you should see "running". */
function doGet() {
  return json({ ok: true, msg: 'Balcony logger is running' });
}

/**
 * The NodeMCU sends:  { "key": SECRET, "items": [ {type: ..., ...}, ... ] }
 * Several items can come at once (rows saved while the internet was down).
 */
function doPost(e) {
  const lock = LockService.getScriptLock();
  lock.waitLock(20000);
  try {
    const body = JSON.parse(e.postData.contents);
    if (body.key !== SECRET) return json({ ok: false, err: 'bad key' });
    const items = body.items || [];
    const done = [];
    items.forEach(function (it) {
      try { handle(it); done.push(it.id || it.type); }
      catch (err) { done.push('error: ' + err); }
    });
    if (body.want === 'history') return historyText();
    return json({ ok: true, done: done });
  } catch (err) {
    return json({ ok: false, err: String(err) });
  } finally {
    lock.releaseLock();
  }
}

function handle(it) {
  switch (it.type) {
    case 'reading':        return addReading(it);
    case 'watering':       return addWatering(it);
    case 'watering_update':return updateWatering(it);
    case 'alert':          return addAlert(it);
    case 'alert_update':   return updateAlert(it);
    case 'fault_start':    return faultStart(it);
    case 'fault_end':      return faultEnd(it);
    default: throw new Error('unknown type ' + it.type);
  }
}

/**
 * The last 72 hourly readings as plain text, one per line: "unixTime,shelves,bigPots".
 * The bot asks for this after a restart, so its drying forecast does not start from zero.
 */
function historyText() {
  const rows = dataRows('Readings').slice(-72);
  const lines = rows.filter(function (r) { return r[0] instanceof Date; }).map(function (r) {
    return Math.round(r[0].getTime() / 1000) + ',' + (isNum(r[1]) ? r[1] : -1) + ',' + (isNum(r[2]) ? r[2] : -1);
  });
  return ContentService.createTextOutput(lines.join('\n')).setMimeType(ContentService.MimeType.TEXT);
}

// ---------------------------------------------------------------- handlers

/** it: ts, s1, s2, state1, state2, sens1, sens2, up1, up2, rs1, rs2, rssi, link, o1, o2 (outliers this hour) */
function addReading(it) {
  const t = parseTs(it.ts);
  const w = weatherAt(t);
  sheet('Readings').appendRow([
    t, num(it.s1), num(it.s2), it.state1 || '', it.state2 || '',
    it.sens1 || '', it.sens2 || '', num(it.up1), num(it.up2),
    num(it.rs1), num(it.rs2), w.temp, w.hum, isFinite(it.rssi) ? Number(it.rssi) : '', it.link || '',
    num(it.o1), num(it.o2)
  ]);
  ensureHeaders('Readings');
  maybeSummarizeYesterday(t);
}

/** it: id, ts, zone (0/1), before, after, by, detected ('sensor' or 'button') */
function addWatering(it) {
  const t = parseTs(it.ts);
  const zone = zoneName(it.zone);
  const sh = sheet('Waterings');
  if (findRow(sh, 10, it.id)) return updateWatering(it);   // sent twice
  const last = lastWateringTime(sh, zone);
  const hours = last ? round1((t - last) / 3600000) : '';
  const before = num(it.before), after = num(it.after);
  sh.appendRow([t, zone, before, after, (before !== '' && after !== '') ? after - before : '',
                hours, it.by || 'Unknown', it.detected || 'sensor', weatherAt(t).temp, it.id]);
}

/** it: id, after, by  (sent 15 min later, or when someone presses "I watered") */
function updateWatering(it) {
  const sh = sheet('Waterings');
  const r = findRow(sh, 10, it.id);
  if (!r) return;
  if (it.after !== undefined && it.after !== null) {
    sh.getRange(r, 4).setValue(num(it.after));
    const before = sh.getRange(r, 3).getValue();
    if (before !== '') sh.getRange(r, 5).setValue(num(it.after) - before);
  }
  if (it.by) sh.getRange(r, 7).setValue(it.by);
}

/** it: id, ts, zone, reading, level, kind ('first' or 'reminder') */
function addAlert(it) {
  sheet('Alerts').appendRow([parseTs(it.ts), zoneName(it.zone), num(it.reading),
                             num(it.level), it.kind || 'first', '', it.id]);
}

/** it: id, minutes */
function updateAlert(it) {
  const sh = sheet('Alerts');
  const r = findRow(sh, 7, it.id);
  if (r) sh.getRange(r, 6).setValue(num(it.minutes));
}

/** it: id, ts, sensor ('Shelves', 'Big pots' or 'Uno link') */
function faultStart(it) {
  const sh = sheet('Sensor Faults');
  if (findRow(sh, 6, it.id)) return;
  sh.appendRow([parseTs(it.ts), '', it.sensor, '', 'ongoing', it.id]);
}

/** it: id, ts */
function faultEnd(it) {
  const sh = sheet('Sensor Faults');
  const r = findRow(sh, 6, it.id);
  if (!r) return;
  const end = parseTs(it.ts);
  const start = sh.getRange(r, 1).getValue();
  sh.getRange(r, 2).setValue(end);
  sh.getRange(r, 4, 1, 2).setValues([[Math.round((end - start) / 60000), 'resolved']]);
}

// ---------------------------------------------------------------- daily summary

/** When the first reading of a new day arrives, summarize the day before. */
function maybeSummarizeYesterday(t) {
  const props = PropertiesService.getScriptProperties();
  const today = Utilities.formatDate(t, TZ, 'yyyy-MM-dd');
  const lastDone = props.getProperty('lastSummaryFor');
  const y = new Date(t.getTime() - 24 * 3600000);
  const yKey = Utilities.formatDate(y, TZ, 'yyyy-MM-dd');
  if (lastDone === yKey || lastDone === today) return;
  summarizeDay(yKey);
  props.setProperty('lastSummaryFor', yKey);
}

/** Rebuilds every day from the Readings tab (menu: Balcony > Rebuild daily summary). */
function rebuildDailySummary() {
  const sh = sheet('Daily Summary');
  if (sh.getLastRow() > 1) sh.getRange(2, 1, sh.getLastRow() - 1, sh.getLastColumn()).clearContent();
  const rows = dataRows('Readings');
  const days = {};
  rows.forEach(function (r) { days[Utilities.formatDate(r[0], TZ, 'yyyy-MM-dd')] = true; });
  const todayKey = Utilities.formatDate(new Date(), TZ, 'yyyy-MM-dd');
  Object.keys(days).sort().forEach(function (d) { if (d !== todayKey) summarizeDay(d); });
}

function summarizeDay(dayKey) {
  const inDay = function (d) { return d instanceof Date && Utilities.formatDate(d, TZ, 'yyyy-MM-dd') === dayKey; };
  const R = dataRows('Readings').filter(function (r) { return inDay(r[0]); });
  if (!R.length) return;
  const W = dataRows('Waterings').filter(function (r) { return inDay(r[0]); });
  const F = dataRows('Sensor Faults').filter(function (r) { return inDay(r[0]); });

  const zoneStats = function (col, zone) {
    const vals = R.map(function (r) { return r[col]; }).filter(function (v) { return typeof v === 'number' && v > 0; });
    const wTimes = W.filter(function (w) { return w[1] === zone; }).map(function (w) { return w[0].getTime(); });
    // drying: average drop per hour between readings with no watering in between, times 24
    let drop = 0, hours = 0;
    for (let i = 1; i < R.length; i++) {
      const a = R[i - 1], b = R[i];
      if (typeof a[col] !== 'number' || typeof b[col] !== 'number' || a[col] <= 0 || b[col] <= 0) continue;
      const watered = wTimes.some(function (t) { return t > a[0].getTime() && t <= b[0].getTime(); });
      if (watered || b[col] > a[col]) continue;
      drop += a[col] - b[col];
      hours += (b[0] - a[0]) / 3600000;
    }
    return [
      vals.length ? Math.min.apply(null, vals) : '',
      vals.length ? Math.max.apply(null, vals) : '',
      vals.length ? Math.round(avg(vals)) : '',
      hours >= 3 ? round1(drop / hours * 24) : '',
      wTimes.length
    ];
  };

  const temps = R.map(function (r) { return r[11]; }).filter(isNum);
  const hums = R.map(function (r) { return r[12]; }).filter(isNum);
  const up1 = R.map(function (r) { return r[7]; }).filter(isNum);
  const up2 = R.map(function (r) { return r[8]; }).filter(isNum);
  const who = {};
  W.forEach(function (w) { const n = w[6] || 'Unknown'; who[n] = (who[n] || 0) + 1; });
  const whoText = Object.keys(who).map(function (n) { return n + ' ×' + who[n]; }).join(', ');

  const row = [Utilities.parseDate(dayKey, TZ, 'yyyy-MM-dd')]
    .concat(zoneStats(1, ZONES[0]))
    .concat(zoneStats(2, ZONES[1]))
    .concat([whoText,
             temps.length ? Math.min.apply(null, temps) : '',
             temps.length ? Math.max.apply(null, temps) : '',
             hums.length ? Math.round(avg(hums)) : '',
             up1.length ? Math.round(avg(up1)) : '',
             up2.length ? Math.round(avg(up2)) : '',
             F.length]);

  const sh = sheet('Daily Summary');
  const r = findRowByDate(sh, dayKey);
  if (r) sh.getRange(r, 1, 1, row.length).setValues([row]);
  else sh.appendRow(row);
}

// ---------------------------------------------------------------- weather

/** Temperature and humidity for the hour of time t (from the cached hourly list). */
function weatherAt(t) {
  try {
    const hours = hourlyWeather();
    const key = Utilities.formatDate(t, TZ, "yyyy-MM-dd'T'HH:00");
    const i = hours.time.indexOf(key);
    if (i >= 0) return { temp: hours.temperature_2m[i], hum: hours.relative_humidity_2m[i] };
  } catch (err) { /* no weather: leave empty */ }
  return { temp: '', hum: '' };
}

function hourlyWeather() {
  const cache = CacheService.getScriptCache();
  const hit = cache.get('weather');
  if (hit) return JSON.parse(hit);
  const url = 'https://api.open-meteo.com/v1/forecast?latitude=' + LAT + '&longitude=' + LON +
              '&hourly=temperature_2m,relative_humidity_2m&past_days=3&forecast_days=1' +
              '&timezone=' + encodeURIComponent(TZ);
  const res = JSON.parse(UrlFetchApp.fetch(url, { muteHttpExceptions: true }).getContentText());
  cache.put('weather', JSON.stringify(res.hourly), 1800);    // 30 minutes
  return res.hourly;
}

// ---------------------------------------------------------------- test

function testReading() {
  handle({ type: 'reading', ts: Utilities.formatDate(new Date(), TZ, 'yyyy-MM-dd HH:mm:ss'),
           s1: 350, s2: 300, state1: 'OK', state2: 'OK', sens1: 'OK', sens2: 'OK',
           up1: 100, up2: 100, rs1: 0, rs2: 0, rssi: -60, link: 'OK' });
}

// ---------------------------------------------------------------- helpers

/** Adds new header names (for example the outlier columns) without touching the data. */
function ensureHeaders(name) {
  const sh = sheet(name), head = SHEETS[name];
  if (sh.getRange(1, head.length).getValue() !== head[head.length - 1])
    sh.getRange(1, 1, 1, head.length).setValues([head]).setFontWeight('bold').setBackground('#e8f0e8');
}

function sheet(name) {
  const sh = SpreadsheetApp.getActive().getSheetByName(name);
  if (!sh) { setup(); return SpreadsheetApp.getActive().getSheetByName(name); }
  return sh;
}
function dataRows(name) {
  const sh = sheet(name);
  if (sh.getLastRow() < 2) return [];
  return sh.getRange(2, 1, sh.getLastRow() - 1, sh.getLastColumn()).getValues();
}
/** Searches the last 500 rows of a column for an ID; returns the row number or 0. */
function findRow(sh, col, id) {
  if (!id) return 0;
  const last = sh.getLastRow();
  if (last < 2) return 0;
  const from = Math.max(2, last - 499);
  const vals = sh.getRange(from, col, last - from + 1, 1).getValues();
  for (let i = vals.length - 1; i >= 0; i--) if (String(vals[i][0]) === String(id)) return from + i;
  return 0;
}
function findRowByDate(sh, dayKey) {
  const last = sh.getLastRow();
  if (last < 2) return 0;
  const vals = sh.getRange(2, 1, last - 1, 1).getValues();
  for (let i = 0; i < vals.length; i++)
    if (vals[i][0] instanceof Date && Utilities.formatDate(vals[i][0], TZ, 'yyyy-MM-dd') === dayKey) return i + 2;
  return 0;
}
function lastWateringTime(sh, zone) {
  const last = sh.getLastRow();
  if (last < 2) return null;
  const from = Math.max(2, last - 499);
  const vals = sh.getRange(from, 1, last - from + 1, 2).getValues();
  for (let i = vals.length - 1; i >= 0; i--) if (vals[i][1] === zone && vals[i][0] instanceof Date) return vals[i][0];
  return null;
}
function parseTs(s) { return s ? Utilities.parseDate(String(s), TZ, 'yyyy-MM-dd HH:mm:ss') : new Date(); }
function zoneName(z) { return ZONES[Number(z)] || String(z); }
function num(v) { return (v === undefined || v === null || v === '' || Number(v) < 0) ? '' : Number(v); }
function isNum(v) { return typeof v === 'number' && !isNaN(v); }
function avg(a) { return a.reduce(function (s, x) { return s + x; }, 0) / a.length; }
function round1(x) { return Math.round(x * 10) / 10; }
function json(o) { return ContentService.createTextOutput(JSON.stringify(o)).setMimeType(ContentService.MimeType.JSON); }
