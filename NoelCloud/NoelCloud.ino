// XƯỞNG NOEL ESP32 - nạp file này bằng Arduino IDE (cáp USB) đúng 1 lần.
// Sau đó viết code trên trang web, không cần cắm cáp nữa.
//
// Cài đặt trong Arduino IDE (menu Tools):
//   Board            : "ESP32C3 Dev Module"  hoặc  "ESP32 Dev Module"
//   Partition Scheme : "Minimal SPIFFS (1.9MB APP with OTA)"   <- bắt buộc
//   USB CDC On Boot  : "Enabled"   (chỉ với ESP32-C3)
#include "NoelCloud.h"

#if CONFIG_IDF_TARGET_ESP32C3
const int LED = 8;   // LED trên C3 Super Mini (LOW là sáng)
#else
const int LED = 2;   // LED trên ESP32 DevKit
#endif

void setup() {
  Serial.begin(115200);
  pinMode(LED, OUTPUT);
  Serial.println("Xin chao tu Xuong Noel!");
}

void loop() {
  static bool bat = false;
  bat = !bat;
  digitalWrite(LED, bat);
  delay(500);
}
