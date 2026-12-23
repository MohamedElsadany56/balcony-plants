/*
  uno_sensors.ino - reads two HW-824 sensors and sends the readings to the NodeMCU

  Board: Arduino Uno

  Each sensor has its own I2C bus, and the Uno finds each sensor's address
  by itself (one sensor answers at 0x07 instead of 0x20):
    big pots sensor  SDA -> A4, SCL -> A5, VCC (pin 2) -> D8   (plug 0, built-in I2C)
    shelves sensor   SDA -> D6, SCL -> D7, VCC (pin 2) -> D9   (plug 1, software I2C)
    both GND (pin 6) -> GND
    pull-ups: 4.7k from A4, A5, D6 and D7 to 5V

  The Uno powers each sensor from a pin, so it can switch it off and on
  again. That restart is what puts the sensor into I2C mode, and the Uno
  repeats it by itself whenever a sensor stops answering.

  Link to the NodeMCU (one data wire + GND):
    Uno D3 (TX) -> 4.7k -> NodeMCU D5
    NodeMCU D5  -> 4.7k -> 4.7k -> GND   (divider: 5 V becomes about 3.3 V)
    Uno GND     -> NodeMCU GND

  Every 10 seconds it sends one line:  M,<shelves>,<big pots>
  A value of -1 means that sensor did not answer.
  The same line is printed on the USB Serial Monitor (9600 baud) for testing.
*/

#include <Wire.h>
#include <SoftwareSerial.h>

uint8_t addr[2] = {0x20, 0x20};               // found by itself at start-up
const uint8_t SDA_PIN[2] = {A4, 6};
const uint8_t SCL_PIN[2] = {A5, 7};
const uint8_t PWR_PIN[2] = {8, 9};
const unsigned long SEND_EVERY_MS = 10000;

// Plug 0 = A4/A5 with power pin 8, plug 1 = 6/7 with power pin 9
const int SENSORS = 2;                        // 1 or 2
const int PLUG[2] = {1, 0};                   // shelves on 6/7 (power 9), big pots on A4/A5 (power 8)
const unsigned int HALF = 20;                 // microseconds per half clock, about 20 kHz

SoftwareSerial link(2, 3);                    // RX = D2 (not used), TX = D3

// ---------------- software I2C, one per sensor ----------------
// Open-drain: a line is "high" when released (INPUT_PULLUP) and "low" when driven.
void sdaHigh(int b) { pinMode(SDA_PIN[b], INPUT_PULLUP); }
void sdaLow(int b)  { pinMode(SDA_PIN[b], OUTPUT); digitalWrite(SDA_PIN[b], LOW); }
void sclLow(int b)  { pinMode(SCL_PIN[b], OUTPUT); digitalWrite(SCL_PIN[b], LOW); }
bool sclHigh(int b) {                         // release SCL and wait while the sensor holds it
  pinMode(SCL_PIN[b], INPUT_PULLUP);
  unsigned long t0 = millis();
  while (digitalRead(SCL_PIN[b]) == LOW) {
    if (millis() - t0 > 2000) return false;
  }
  return true;
}

void i2cStart(int b) { sdaHigh(b); sclHigh(b); delayMicroseconds(HALF); sdaLow(b); delayMicroseconds(HALF); sclLow(b); }
void i2cStop(int b)  { sdaLow(b); delayMicroseconds(HALF); sclHigh(b); delayMicroseconds(HALF); sdaHigh(b); delayMicroseconds(HALF); }

bool i2cWriteByte(int b, uint8_t x) {         // true if the sensor answered (ACK)
  for (uint8_t i = 0; i < 8; i++) {
    if (x & 0x80) sdaHigh(b); else sdaLow(b);
    x <<= 1;
    delayMicroseconds(HALF);
    if (!sclHigh(b)) return false;
    delayMicroseconds(HALF);
    sclLow(b);
  }
  sdaHigh(b);                                 // let the sensor drive the ACK bit
  delayMicroseconds(HALF);
  if (!sclHigh(b)) return false;
  bool ack = (digitalRead(SDA_PIN[b]) == LOW);
  delayMicroseconds(HALF);
  sclLow(b);
  return ack;
}

uint8_t i2cReadByte(int b, bool ack) {
  uint8_t x = 0;
  sdaHigh(b);
  for (uint8_t i = 0; i < 8; i++) {
    delayMicroseconds(HALF);
    sclHigh(b);
    x = (x << 1) | (digitalRead(SDA_PIN[b]) == HIGH ? 1 : 0);
    delayMicroseconds(HALF);
    sclLow(b);
  }
  if (ack) sdaLow(b); else sdaHigh(b);
  delayMicroseconds(HALF);
  sclHigh(b);
  delayMicroseconds(HALF);
  sclLow(b);
  sdaHigh(b);
  return x;
}

bool ping(int b, uint8_t a) {                 // true if something answers on address a
  if (b == 0) {
    Wire.beginTransmission(a);
    return Wire.endTransmission() == 0;
  }
  i2cStart(b);
  bool ok = i2cWriteByte(b, a << 1);
  i2cStop(b);
  return ok;
}

// Look at every address once; return the one that answers (0 if none, or if
// too many answer, which means a line is stuck and not a real sensor)
uint8_t findAddr(int b) {
  uint8_t found = 0, n = 0;
  for (uint8_t a = 1; a < 128; a++) if (ping(b, a)) { found = a; n++; }
  return (n >= 1 && n <= 2) ? found : 0;
}

bool writeReg(int b, uint8_t reg) {
  const uint8_t ADDR = addr[b];
  if (b == 0) {
    Wire.beginTransmission(ADDR);
    Wire.write(reg);
    return Wire.endTransmission() == 0;
  }
  i2cStart(b);
  bool ok = i2cWriteByte(b, ADDR << 1) && i2cWriteByte(b, reg);
  i2cStop(b);
  return ok;
}

int read16(int b) {
  const uint8_t ADDR = addr[b];
  if (b == 0) {
    if (Wire.requestFrom(ADDR, (uint8_t)2) != 2) return -1;
    int v = Wire.read() << 8;
    v |= Wire.read();
    return v;
  }
  i2cStart(b);
  if (!i2cWriteByte(b, (ADDR << 1) | 1)) { i2cStop(b); return -1; }
  int v = i2cReadByte(b, true) << 8;
  v |= i2cReadByte(b, false);
  i2cStop(b);
  return v;
}

void busIdle(int b) {
  if (b == 0) {                               // built-in I2C for sensor 1
    pinMode(A4, INPUT); pinMode(A5, INPUT);
    Wire.begin();
    Wire.setClock(100000);
    Wire.setWireTimeout(1000000, true);       // up to 1 s while the sensor holds the clock
    return;
  }
  sdaHigh(b); pinMode(SCL_PIN[b], INPUT_PULLUP);
}

// ---------------- sensor jobs ----------------
// Knock with register 0x07 (firmware version): wakes the sensor into
// I2C mode but does NOT start a measurement.
bool knock(int b) { return writeReg(b, 0x07); }

// Register 0x00 starts a measurement; wait 1.5 s, then read 2 bytes.
int readOnce(int b) {
  bool ok = writeReg(b, 0x00);
  delay(1500);
  if (!ok) return -1;
  int v = read16(b);
  if (v <= 0 || v == 0xFFFF) return -1;
  return v;
}

// Try up to 3 times, so one bad read does not reach the bot
int readMoisture(int b) {
  for (int t = 0; t < 3; t++) {
    int v = readOnce(b);
    if (v > 0) return v;
  }
  return -1;
}

// Switch a sensor off (with its bus lines, so it really turns off), then on
// again, and knock until it answers. It enters I2C mode only if it gets
// traffic during its start-up, which takes up to about 9 seconds.
bool restartSensor(int b) {
  if (b == 0) Wire.end();
  sdaLow(b); sclLow(b);
  digitalWrite(PWR_PIN[b], LOW);
  delay(1000);
  busIdle(b);
  digitalWrite(PWR_PIN[b], HIGH);
  unsigned long t0 = millis();
  while (millis() - t0 < 12000) {
    uint8_t a = findAddr(b);
    if (a) {
      addr[b] = a;
      Serial.print(F("Plug ")); Serial.print(b); Serial.print(F(": sensor awake at 0x")); Serial.println(a, HEX);
      while (millis() - t0 < 10000) { delay(100); knock(b); }   // until start-up is over
      delay(200);
      return true;
    }
    delay(20);
  }
  Serial.print(F("Plug ")); Serial.print(b); Serial.println(F(": sensor NOT found"));
  return false;
}

unsigned long lastSend = 0;

void setup() {
  for (int b = 0; b < 2; b++) { busIdle(b); pinMode(PWR_PIN[b], OUTPUT); }
  Serial.begin(9600);
  link.begin(9600);
  Serial.println(F("\n=== Uno sensor reader ==="));
  for (int i = 0; i < SENSORS; i++) restartSensor(PLUG[i]);
  lastSend = millis() - SEND_EVERY_MS;        // first reading right away
}

void loop() {
  if (millis() - lastSend < SEND_EVERY_MS) return;
  lastSend = millis();

  int v[2] = {-1, -1};
  for (int i = 0; i < SENSORS; i++) {
    int b = PLUG[i];
    v[i] = readMoisture(b);
    if (v[i] < 0 && restartSensor(b)) v[i] = readMoisture(b);   // stuck? restart it once
  }

  String line = "M," + String(v[0]) + "," + String(v[1]);
  link.println(line);
  Serial.println(line);
}
