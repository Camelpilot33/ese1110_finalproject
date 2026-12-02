// Bare ENS160 + AHT21 test, no libraries. Prints a reading every 2 s over USB.
// Wiring: VIN -> 3V3, GND -> GND, SDA -> GPIO 23, SCL -> GPIO 22 (ADD, CS, INT unconnected).
#include <Wire.h>

const uint8_t AHT = 0x38;
uint8_t ens = 0;  // ENS160 address, 0x53 or 0x52 depending on ADD

bool present(uint8_t addr) {
  Wire.beginTransmission(addr);
  return Wire.endTransmission() == 0;
}
void writeReg(uint8_t addr, uint8_t reg, const uint8_t *data, size_t n) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  Wire.write(data, n);
  Wire.endTransmission();
}
bool readReg(uint8_t addr, uint8_t reg, uint8_t *out, size_t n) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom(addr, (uint8_t)n) != n) return false;
  for (size_t i = 0; i < n; i++) out[i] = Wire.read();
  return true;
}

// AHT21: trigger a measurement, wait, read 6 bytes.
bool readAht(float &tempC, float &rh) {
  Wire.beginTransmission(AHT);
  Wire.write(0xAC); Wire.write(0x33); Wire.write(0x00);
  if (Wire.endTransmission() != 0) return false;
  delay(80);
  uint8_t b[6];
  if (Wire.requestFrom(AHT, (uint8_t)6) != 6) return false;
  for (int i = 0; i < 6; i++) b[i] = Wire.read();
  if (b[0] & 0x80) return false;  // still busy
  uint32_t h = ((uint32_t)b[1] << 12) | ((uint32_t)b[2] << 4) | (b[3] >> 4);
  uint32_t t = ((uint32_t)(b[3] & 0x0F) << 16) | ((uint32_t)b[4] << 8) | b[5];
  rh = h * 100.0f / 1048576.0f;
  tempC = t * 200.0f / 1048576.0f - 50.0f;
  return true;
}

void setup() {
  Serial.begin(115200);
  delay(500);
  Wire.begin();  // SDA 23, SCL 22 on the ESP32-C6
  Serial.println("\nI2C scan:");
  for (uint8_t a = 1; a < 127; a++) if (present(a)) Serial.printf("  found 0x%02X\n", a);

  if (present(AHT)) {
    uint8_t s = 0;
    if (Wire.requestFrom(AHT, (uint8_t)1) == 1) s = Wire.read();
    if (!(s & 0x08)) {  // not calibrated: send init
      Wire.beginTransmission(AHT);
      Wire.write(0xBE); Wire.write(0x08); Wire.write(0x00);
      Wire.endTransmission();
      delay(10);
    }
    Serial.println("AHT21 found at 0x38");
  } else {
    Serial.println("AHT21 NOT found (expected 0x38): check SDA/SCL/VIN/GND");
  }

  for (uint8_t a : {0x53, 0x52}) if (present(a)) { ens = a; break; }
  if (ens) {
    uint8_t id[2] = {0};
    readReg(ens, 0x00, id, 2);  // PART_ID, little-endian, should be 0x0160
    Serial.printf("ENS160 found at 0x%02X, part id 0x%04X%s\n", ens, id[0] | (id[1] << 8),
                  (id[0] | (id[1] << 8)) == 0x0160 ? "" : " (expected 0x0160)");
    uint8_t mode = 0;  // OPMODE: only set standard if not already running (rewriting restarts warm-up)
    readReg(ens, 0x10, &mode, 1);
    if (mode != 0x02) { mode = 0x02; writeReg(ens, 0x10, &mode, 1); }
    Serial.println("ENS160 needs ~3 min to warm up (and up to 1 h the very first time) before values settle");
  } else {
    Serial.println("ENS160 NOT found (expected 0x53 or 0x52)");
  }
}

void loop() {
  static const char *AQI_NAME[] = {"?", "excellent", "good", "moderate", "poor", "unhealthy"};
  static const char *VALIDITY[] = {"ok", "warm-up", "initial start-up", "invalid"};
  float t = NAN, rh = NAN;
  bool aht = readAht(t, rh);
  Serial.printf("[%lus] ", millis() / 1000);
  if (aht) Serial.printf("%.1f C  %.0f%% RH", t, rh);
  else Serial.print("AHT21: no reading");

  if (ens) {
    if (aht) {  // feed temperature/humidity to the ENS160 for compensation
      uint16_t ti = (uint16_t)((t + 273.15f) * 64), hi = (uint16_t)(rh * 512);
      uint8_t buf[4] = {(uint8_t)ti, (uint8_t)(ti >> 8), (uint8_t)hi, (uint8_t)(hi >> 8)};
      writeReg(ens, 0x13, buf, 4);  // TEMP_IN, RH_IN
    }
    uint8_t st = 0, d[5];
    if (readReg(ens, 0x20, &st, 1) && readReg(ens, 0x21, d, 5)) {
      uint8_t aqi = d[0] & 0x07;
      uint16_t tvoc = d[1] | (d[2] << 8), eco2 = d[3] | (d[4] << 8);
      Serial.printf("  |  AQI %u (%s)  TVOC %u ppb  eCO2 %u ppm  [%s%s]", aqi, AQI_NAME[aqi <= 5 ? aqi : 0],
                    tvoc, eco2, VALIDITY[(st >> 2) & 3], st & 0x40 ? ", ERROR" : "");
    } else {
      Serial.print("  |  ENS160: read failed");
    }
  }
  Serial.println();
  delay(2000);
}
