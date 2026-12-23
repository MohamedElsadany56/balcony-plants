// wiring_check.ino - finds why sensor 2 does not answer (Arduino Uno, Serial Monitor 9600)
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
bool knock(uint8_t sda, uint8_t scl) { SDA_ = sda; SCL_ = scl; st(); bool ok = wb(0x40) && wb(0x07); sp(); return ok; }

void idle() { pinMode(A4, INPUT); pinMode(A5, INPUT); pinMode(6, INPUT); pinMode(7, INPUT); }

void lines(const char* tag) {
  idle(); delay(5);
  Serial.print(tag);
  Serial.print(F("  A4=")); Serial.print(digitalRead(A4));
  Serial.print(F(" A5=")); Serial.print(digitalRead(A5));
  Serial.print(F(" D6=")); Serial.print(digitalRead(6));
  Serial.print(F(" D7=")); Serial.println(digitalRead(7));
}

void shorts() {
  uint8_t P[4] = {A4, A5, 6, 7};
  const char* N[4] = {"A4", "A5", "D6", "D7"};
  for (int i = 0; i < 4; i++) {
    idle(); pinMode(P[i], OUTPUT); digitalWrite(P[i], LOW); delay(5);
    Serial.print(F("  ")); Serial.print(N[i]); Serial.print(F(" pulled LOW -> low too:"));
    bool any = false;
    for (int j = 0; j < 4; j++) if (j != i && digitalRead(P[j]) == LOW) { Serial.print(' '); Serial.print(N[j]); any = true; }
    Serial.println(any ? "" : " none (ok)");
  }
  idle();
}

// power-cycle one pin, then knock on one pair of lines for 12 s
void tryIt(uint8_t pwr, uint8_t sda, uint8_t scl, const char* name) {
  idle();
  pinMode(sda, OUTPUT); digitalWrite(sda, LOW); pinMode(scl, OUTPUT); digitalWrite(scl, LOW);
  digitalWrite(pwr, LOW); delay(1000);
  idle(); digitalWrite(pwr, HIGH);
  unsigned long t0 = millis(); bool ok = false;
  while (millis() - t0 < 12000) { if (knock(sda, scl)) { ok = true; break; } delay(20); }
  Serial.print(F("  ")); Serial.print(name); Serial.println(ok ? F(": ANSWERS") : F(": no answer"));
  idle();
}

void setup() {
  Serial.begin(9600);
  pinMode(8, OUTPUT); pinMode(9, OUTPUT);
  Serial.println(F("\n=== diag 2 ==="));
  digitalWrite(8, LOW); digitalWrite(9, LOW); delay(1500);
  lines("both sensors OFF");
  digitalWrite(8, HIGH); delay(300); lines("only pin 8 ON  ");
  digitalWrite(8, LOW); digitalWrite(9, HIGH); delay(300); lines("only pin 9 ON  ");
  digitalWrite(8, HIGH); delay(300); lines("both ON        ");
  Serial.println(F("Short test (both ON):"));
  shorts();
  Serial.println(F("Answer test (12 s each):"));
  digitalWrite(8, LOW); digitalWrite(9, LOW);
  tryIt(9, 6, 7, "power 9, SDA 6 SCL 7 (normal)");
  tryIt(9, 7, 6, "power 9, SDA 7 SCL 6 (swapped)");
  digitalWrite(9, HIGH);
  tryIt(8, 6, 7, "power 8, SDA 6 SCL 7");
  digitalWrite(9, LOW);
  tryIt(8, A4, A5, "power 8, SDA A4 SCL A5 (sensor 1, control)");
  Serial.println(F("=== done ==="));
}
void loop() {}
