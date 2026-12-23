// esKema ESP32 demo: blink IO2, mirror a button on IO4 (to GND, pull-up) to IO5,
// count presses, echo serial input. No Wi-Fi, so it runs in Espressif's QEMU.
#include <Arduino.h>
volatile uint32_t presses = 0;
void setup() {
  Serial.begin(115200);
  pinMode(2, OUTPUT);
  pinMode(5, OUTPUT);
  pinMode(4, INPUT_PULLUP);
  Serial.println("esKema ESP32 demo ready: IO2 blinks, IO4 button -> IO5");
}
void loop() {
  static uint32_t last = 0;
  static int prev = 1;
  int b = digitalRead(4);
  digitalWrite(5, !b);                       // LED on IO5 lights while the button is pressed
  if (prev && !b) Serial.printf("button pressed (%u)\n", (unsigned)++presses);
  prev = b;
  if (millis() - last >= 500) { last = millis(); digitalWrite(2, !digitalRead(2)); }
  while (Serial.available()) { char c = Serial.read(); Serial.print("echo: "); Serial.println(c); }
  delay(5);
}
