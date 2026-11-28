// Obsv sensor: ESP32-C6 + HC-SR501 PIR. Reports every change of the PIR output
// to the webserver, plus a heartbeat every 30 s. Flash with scripts/flash.sh,
// which writes config.h (Wi-Fi, server address, room number, token).
// Wiring: PIR VCC -> 5V, OUT -> GPIO 2, GND -> GND.
#include <WiFi.h>
#include <HTTPClient.h>
#include "config.h"

const int PIR_PIN = 2;
const unsigned long HEARTBEAT_MS = 30000;
const unsigned long RETRY_MS = 2000;

String deviceId;
int level = -1;              // last PIR level read
bool unsent = false;         // last change not yet accepted by the server
unsigned long lastSend = 0;

bool sendReport(int m) {
  if (WiFi.status() != WL_CONNECTED) return false;
  HTTPClient http;
  http.setTimeout(3000);
  http.begin(String(SERVER_URL) + "/api/report");
  http.addHeader("Content-Type", "application/json");
  http.addHeader("Authorization", String("Bearer ") + TOKEN);
  String body = String("{\"device\":\"") + deviceId + "\",\"room\":\"" + ROOM +
                "\",\"m\":" + m + ",\"rssi\":" + WiFi.RSSI() + "}";
  int code = http.POST(body);
  http.end();
  if (code != 200) Serial.printf("report failed: %d\n", code);
  return code == 200;
}

void setup() {
  Serial.begin(115200);
  pinMode(PIR_PIN, INPUT_PULLDOWN);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  uint8_t mac[6];
  WiFi.macAddress(mac);
  char id[7];
  snprintf(id, sizeof id, "%02x%02x%02x", mac[3], mac[4], mac[5]);
  deviceId = id;
  Serial.printf("\nObsv sensor %s, room %s, server %s\n", id, ROOM, SERVER_URL);
  Serial.println("PIR needs ~30-60 s to settle after power-up");
}

void loop() {
  static wl_status_t wifi = WL_IDLE_STATUS;
  if (WiFi.status() != wifi) {
    wifi = WiFi.status();
    if (wifi == WL_CONNECTED) Serial.printf("Wi-Fi connected, IP %s\n", WiFi.localIP().toString().c_str());
    else Serial.println("Wi-Fi not connected");
  }

  unsigned long now = millis();
  int m = digitalRead(PIR_PIN);
  if (m != level) {
    level = m;
    Serial.printf("[%lus] %s\n", now / 1000, m ? "ON" : "OFF");
#ifdef RGB_BUILTIN
    rgbLedWrite(RGB_BUILTIN, 0, m ? 40 : 0, 0);  // onboard LED green while PIR is high
#endif
    unsent = !sendReport(m);
    lastSend = now;
  } else if ((unsent && now - lastSend >= RETRY_MS) || now - lastSend >= HEARTBEAT_MS) {
    unsent = !sendReport(m);
    lastSend = now;
  }
  delay(20);
}
