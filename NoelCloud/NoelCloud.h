// NoelCloud.h - nối mạch với trang web. KHÔNG cần sửa file này.
#pragma once
#include <Arduino.h>

#if ESP_ARDUINO_VERSION_MAJOR != 3
#error "Hay cai 'esp32 by Espressif Systems' ban 3.3.x trong Boards Manager (khong dung 2.x hay 4.x)"
#endif

// Cổng Serial thật của mạch (USB trên C3, UART trên ESP32)
inline auto &noelCongSerial() { return Serial; }
#undef Serial

// Serial thay thế: in ra máy tính như thường, đồng thời gửi lên trang web
class NoelSerialClass : public Stream {
public:
  template <typename... T> void begin(T... a) { noelCongSerial().begin(a...); }
  void end() { noelCongSerial().end(); }
  void setDebugOutput(bool bat) { noelCongSerial().setDebugOutput(bat); }
  operator bool() { return (bool)noelCongSerial(); }
  int available() override { return noelCongSerial().available(); }
  int read() override { return noelCongSerial().read(); }
  int peek() override { return noelCongSerial().peek(); }
  void flush() override { noelCongSerial().flush(); }
  int availableForWrite() override { return noelCongSerial().availableForWrite(); }
  size_t write(uint8_t c) override { return write(&c, 1); }
  size_t write(const uint8_t *duLieu, size_t n) override;
  using Print::write;
};
extern NoelSerialClass NoelSerial;

#ifndef NOEL_NOI_BO
#define Serial NoelSerial
#endif
