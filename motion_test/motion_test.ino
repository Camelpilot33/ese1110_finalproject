// Minimal PIR test: HC-SR501 OUT -> GPIO 2, VCC -> 5V, GND -> GND.
// Prints "[T] ON" or "[T] OFF" every second. ON when motion is seen,
// back to OFF after 10 s with no motion.
const int PIR_PIN = 2;
const unsigned long OFF_AFTER_MS = 10000;

bool on = false;
unsigned long lastMotion = 0;
unsigned long lastPrint = 0;

void setup() {
  Serial.begin(115200);
  pinMode(PIR_PIN, INPUT_PULLDOWN);
  Serial.println("ready (PIR needs ~30-60 s to settle after power-up)");
}

void loop() {
  unsigned long now = millis();
  if (digitalRead(PIR_PIN) == HIGH) {
    lastMotion = now;
    on = true;
  } else if (on && now - lastMotion >= OFF_AFTER_MS) {
    on = false;
  }
  if (now - lastPrint >= 1000) {
    lastPrint = now;
    Serial.printf("[%lus] %s\n", now / 1000, on ? "ON" : "OFF");
  }
  delay(50);
}
