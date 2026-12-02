// Obsv sensor: ESP32-C6 + HC-SR501 PIR, optional ENS160 + AHT21 air-quality module.
// Reports every change of the PIR output to the webserver, plus a heartbeat every
// 30 s; every report carries the latest air reading. Flash with scripts/flash.sh,
// which writes config.h (Wi-Fi, server address, room number, token).
// Wiring: PIR VCC -> 5V, OUT -> GPIO 2, GND -> GND.
//         ENS160+AHT21 VIN -> 3V3, GND -> GND, SDA -> GPIO 23, SCL -> GPIO 22.
#include <WiFi.h>
#include <HTTPClient.h>
#include <Wire.h>
#include "config.h"

const int PIR_PIN = 2;
const unsigned long HEARTBEAT_MS = 30000;
const unsigned long RETRY_MS = 6000;  // longer than BLANK_MS so retries never keep the PIR muted
// Wi-Fi transmit bursts can make the HC-SR501 fire a short false pulse (~1 s).
// For this long after each send, PIR changes are ignored; real motion that is
// still going on afterwards is picked up when the window ends.
const unsigned long BLANK_MS = 4000;
const unsigned long ENV_MS = 10000;   // air reading interval

String deviceId;
int level = -1;              // last PIR level reported
bool unsent = false;         // last change not yet accepted by the server
unsigned long lastSend = 0;
unsigned long quietUntil = 0;

// ---------------------------------------------------------------- air quality
const uint8_t AHT = 0x38;
bool hasAht = false;
uint8_t ens = 0;  // ENS160 address (0x53 or 0x52), 0 = not found
struct {
  bool th = false, air = false;  // which parts are valid
  float t, rh;
  uint8_t aqi, validity;         // validity: 0 ok, 1 warm-up, 2 initial start-up, 3 invalid
  uint16_t tvoc, eco2;
} env;

bool i2cPresent(uint8_t a) { Wire.beginTransmission(a); return Wire.endTransmission() == 0; }
void i2cWrite(uint8_t a, uint8_t reg, const uint8_t *d, size_t n) {
  Wire.beginTransmission(a); Wire.write(reg); Wire.write(d, n); Wire.endTransmission();
}
bool i2cRead(uint8_t a, uint8_t reg, uint8_t *out, size_t n) {
  Wire.beginTransmission(a); Wire.write(reg);
  if (Wire.endTransmission(false) != 0 || Wire.requestFrom(a, (uint8_t)n) != n) return false;
  for (size_t i = 0; i < n; i++) out[i] = Wire.read();
  return true;
}

void envSetup() {
  Wire.begin();  // SDA 23, SCL 22
  hasAht = i2cPresent(AHT);
  if (hasAht && Wire.requestFrom(AHT, (uint8_t)1) == 1 && !(Wire.read() & 0x08)) {
    const uint8_t init[] = {0x08, 0x00};
    i2cWrite(AHT, 0xBE, init, 2);  // calibrate
    delay(10);
  }
  for (uint8_t a : {0x53, 0x52}) if (i2cPresent(a)) { ens = a; break; }
  Serial.printf("AHT21 %s, ENS160 %s\n", hasAht ? "found" : "not found", ens ? "found" : "not found");
  if (ens) {
    // Only start the ENS160 if it isn't already running: rewriting the mode restarts its
    // warm-up (~1 h the first time), and the ESP32 reboots (flashing, serial monitor) far
    // more often than the module loses power.
    uint8_t mode = 0;
    i2cRead(ens, 0x10, &mode, 1);
    if (mode == 0x02) {
      Serial.println("ENS160 already running, warm-up continues");
    } else {
      const uint8_t standard = 0x02;
      i2cWrite(ens, 0x10, &standard, 1);
      Serial.println("ENS160 started (warm-up begins)");
    }
  }
}

void envRead() {
  if (hasAht) {
    const uint8_t cmd[] = {0x33, 0x00};
    i2cWrite(AHT, 0xAC, cmd, 2);
    delay(80);
    uint8_t b[6];
    env.th = Wire.requestFrom(AHT, (uint8_t)6) == 6;
    for (int i = 0; i < 6 && env.th; i++) b[i] = Wire.read();
    if (env.th && !(b[0] & 0x80)) {
      env.rh = (((uint32_t)b[1] << 12) | ((uint32_t)b[2] << 4) | (b[3] >> 4)) * 100.0f / 1048576.0f;
      env.t = ((((uint32_t)(b[3] & 0x0F)) << 16) | ((uint32_t)b[4] << 8) | b[5]) * 200.0f / 1048576.0f - 50.0f;
    } else env.th = false;
  }
  if (ens) {
    if (env.th) {  // temperature/humidity compensation
      uint16_t ti = (uint16_t)((env.t + 273.15f) * 64), hi = (uint16_t)(env.rh * 512);
      const uint8_t buf[] = {(uint8_t)ti, (uint8_t)(ti >> 8), (uint8_t)hi, (uint8_t)(hi >> 8)};
      i2cWrite(ens, 0x13, buf, 4);
    }
    uint8_t st, d[5];
    env.air = i2cRead(ens, 0x20, &st, 1) && i2cRead(ens, 0x21, d, 5) && !(st & 0x40);
    if (env.air) {
      env.validity = (st >> 2) & 3;
      env.aqi = d[0] & 0x07;
      env.tvoc = d[1] | (d[2] << 8);
      env.eco2 = d[3] | (d[4] << 8);
    }
  }
}

String envJson() {
  String s;
  if (env.th) s += ",\"t\":" + String(env.t, 1) + ",\"rh\":" + String(env.rh, 0);
  if (env.air) s += ",\"aqi\":" + String(env.aqi) + ",\"tvoc\":" + String(env.tvoc) +
                    ",\"eco2\":" + String(env.eco2) + ",\"envState\":" + String(env.validity);
  return s;
}

// ---------------------------------------------------------------- reports
bool sendReport(int m) {
  if (WiFi.status() != WL_CONNECTED) return false;
  HTTPClient http;
  http.setTimeout(3000);
  http.begin(String(SERVER_URL) + "/api/report");
  http.addHeader("Content-Type", "application/json");
  http.addHeader("Authorization", String("Bearer ") + TOKEN);
  String body = String("{\"device\":\"") + deviceId + "\",\"room\":\"" + ROOM +
                "\",\"m\":" + m + ",\"rssi\":" + WiFi.RSSI() + envJson() + "}";
  int code = http.POST(body);
  http.end();
  quietUntil = millis() + BLANK_MS;
  if (code != 200) Serial.printf("report failed: %d\n", code);
  return code == 200;
}

void setup() {
  Serial.begin(115200);
  pinMode(PIR_PIN, INPUT_PULLDOWN);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  WiFi.setTxPower(WIFI_POWER_11dBm);  // less RF next to the PIR; plenty for a room near an access point
  uint8_t mac[6];
  WiFi.macAddress(mac);
  char id[7];
  snprintf(id, sizeof id, "%02x%02x%02x", mac[3], mac[4], mac[5]);
  deviceId = id;
  Serial.printf("\nObsv sensor %s, room %s, server %s\n", id, ROOM, SERVER_URL);
  Serial.println("PIR needs ~30-60 s to settle after power-up");
  envSetup();
  envRead();
}

void loop() {
  static wl_status_t wifi = WL_IDLE_STATUS;
  if (WiFi.status() != wifi) {
    wifi = WiFi.status();
    if (wifi == WL_CONNECTED) Serial.printf("Wi-Fi connected, IP %s\n", WiFi.localIP().toString().c_str());
    else Serial.println("Wi-Fi not connected");
  }

  unsigned long now = millis();
  static unsigned long lastEnv = 0;
  if ((hasAht || ens) && now - lastEnv >= ENV_MS) {
    lastEnv = now;
    envRead();
    Serial.printf("[%lus] air:%s\n", now / 1000, envJson().c_str());
  }

  int m = digitalRead(PIR_PIN);
  bool quiet = (long)(quietUntil - now) > 0;
  if (m != level && !quiet) {
    level = m;
    Serial.printf("[%lus] %s\n", now / 1000, m ? "ON" : "OFF");
#ifdef RGB_BUILTIN
    rgbLedWrite(RGB_BUILTIN, 0, m ? 40 : 0, 0);  // onboard LED green while PIR is high
#endif
    unsent = !sendReport(m);
    lastSend = now;
  } else if (level >= 0 && ((unsent && now - lastSend >= RETRY_MS) || now - lastSend >= HEARTBEAT_MS)) {
    unsent = !sendReport(level);
    lastSend = now;
  }
  delay(20);
}
