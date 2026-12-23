// address_scan.ino - looks for a sensor on every I2C address (Arduino Uno, Serial Monitor 9600)
// Plug 0: SDA A4, SCL A5, power 8.  Plug 1: SDA 6, SCL 7, power 9.
// If a sensor answers on an address other than 0x20, it is set back to 0x20.

const uint8_t SDA_P[2] = {A4, 6};
const uint8_t SCL_P[2] = {A5, 7};
const uint8_t PWR_P[2] = {8, 9};
uint8_t SDA_, SCL_;
const unsigned int H = 20;

void sdaHi() { pinMode(SDA_, INPUT_PULLUP); }
void sdaLo() { pinMode(SDA_, OUTPUT); digitalWrite(SDA_, LOW); }
void sclLo() { pinMode(SCL_, OUTPUT); digitalWrite(SCL_, LOW); }
bool sclHi() { pinMode(SCL_, INPUT_PULLUP); unsigned long t = millis(); while (digitalRead(SCL_) == LOW) if (millis() - t > 300) return false; return true; }
void st() { sdaHi(); sclHi(); delayMicroseconds(H); sdaLo(); delayMicroseconds(H); sclLo(); }
void sp() { sdaLo(); delayMicroseconds(H); sclHi(); delayMicroseconds(H); sdaHi(); delayMicroseconds(H); }
bool wb(uint8_t x) {
  for (uint8_t i = 0; i < 8; i++) { if (x & 0x80) sdaHi(); else sdaLo(); x <<= 1; delayMicroseconds(H); if (!sclHi()) return false; delayMicroseconds(H); sclLo(); }
  sdaHi(); delayMicroseconds(H); if (!sclHi()) return false; bool a = digitalRead(SDA_) == LOW; delayMicroseconds(H); sclLo(); return a;
}
bool ping(uint8_t a) { st(); bool ok = wb(a << 1); sp(); return ok; }
bool writeReg(uint8_t a, uint8_t r) { st(); bool ok = wb(a << 1) && wb(r); sp(); return ok; }
bool writeReg2(uint8_t a, uint8_t r, uint8_t v) { st(); bool ok = wb(a << 1) && wb(r) && wb(v); sp(); return ok; }

void use(int p) { SDA_ = SDA_P[p]; SCL_ = SCL_P[p]; }
void allIdle() { for (int p = 0; p < 2; p++) { pinMode(SDA_P[p], INPUT); pinMode(SCL_P[p], INPUT); } }

void powerCycle(int p) {
  use(p);
  sdaLo(); sclLo(); digitalWrite(PWR_P[p], LOW); delay(1000);
  sdaHi(); pinMode(SCL_, INPUT_PULLUP); digitalWrite(PWR_P[p], HIGH);
}

// scan all addresses again and again for 14 s after power-on
uint8_t scan(int p) {
  static uint8_t hits[128];
  for (int a = 0; a < 128; a++) hits[a] = 0;
  powerCycle(p);
  unsigned long t0 = millis();
  while (millis() - t0 < 14000) {
    for (uint8_t a = 1; a < 128; a++) if (ping(a) && hits[a] < 255) hits[a]++;
    delay(20);
  }
  int n = 0; uint8_t found = 0;
  Serial.print(F("  answers on:"));
  for (int a = 1; a < 128; a++) if (hits[a]) { n++; found = a; Serial.print(F(" 0x")); Serial.print(a, HEX); Serial.print('('); Serial.print(hits[a]); Serial.print(')'); }
  if (n == 0) Serial.print(F(" nothing"));
  Serial.println();
  if (n > 8) { Serial.println(F("  (too many: a line is stuck LOW, not real answers)")); return 0; }
  return (n == 1) ? found : (n ? 0xFF : 0);
}

void setup() {
  Serial.begin(9600);
  for (int p = 0; p < 2; p++) { pinMode(PWR_P[p], OUTPUT); digitalWrite(PWR_P[p], LOW); }
  allIdle();
  Serial.println(F("\n=== address scan ==="));
  for (int p = 0; p < 2; p++) {
    Serial.print(F("Plug ")); Serial.print(p); Serial.println(p == 0 ? F(" (A4/A5, power 8):") : F(" (6/7, power 9):"));
    uint8_t a = scan(p);
    if (a && a != 0xFF && a != 0x20) {
      Serial.print(F("  sensor found at 0x")); Serial.print(a, HEX); Serial.println(F(" -> setting it back to 0x20"));
      use(p);
      writeReg2(a, 0x01, 0x20); delay(50);
      writeReg2(a, 0x01, 0x20); delay(50);
      writeReg(a, 0x06); delay(100);
      Serial.println(F("  checking again:"));
      scan(p);
    }
    digitalWrite(PWR_P[p], LOW); allIdle();
  }
  Serial.println(F("=== done ==="));
}
void loop() {}
