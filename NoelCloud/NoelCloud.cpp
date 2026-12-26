// NoelCloud.cpp - chương trình nền chạy song song với setup()/loop() của bạn:
// vào WiFi, báo trạng thái lên web, tải bản code mới về và tự nạp (OTA).
// KHÔNG cần sửa file này. WiFi và mã mạch nằm trong noel_config.h.
#define NOEL_NOI_BO
#include "NoelCloud.h"
#include "noel_config.h"

#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <Preferences.h>
#include <Update.h>
#include <WiFi.h>
#include <esp_ota_ops.h>
#include <esp_system.h>

#ifndef NOEL_VERSION
#define NOEL_VERSION 0   // bản nạp bằng cáp USB
#endif

namespace {

const uint32_t CHU_KY_MS = 4000;       // hỏi server mỗi 4 giây
const uint32_t HAN_XAC_NHAN_MS = 90000;  // bản mới phải nối được web trong 90 giây
const uint32_t ON_DINH_MS = 60000;     // chạy được 60 giây thì coi là ổn định

Preferences nvs;
String wifiTen, wifiMk, url, khoa, maMach, matKhauMach;
String trangThai = "running", loi;
bool giuCode = false;      // true: không cho setup()/loop() chạy
bool choXacNhan = false;   // true: đang chạy thử bản mới tải về
int banHong = 0;           // bản bị lỗi, không tải lại nữa
int soLanTaiHong = 0;

// ---------- Nhật ký Serial gửi lên web ----------
const size_t CO_NHAT_KY = 3000;
char nhatKy[CO_NHAT_KY];
size_t nkDau = 0, nkDai = 0;
portMUX_TYPE nkKhoa = portMUX_INITIALIZER_UNLOCKED;

// Tạo chuỗi JSON an toàn (ký tự lạ, byte nhị phân không làm hỏng gói tin)
String chuoiJson(const char *s, size_t n) {
  String r;
  r.reserve(n + 32);
  r += '"';
  size_t i = 0;
  while (i < n) {
    uint8_t c = s[i];
    size_t dai = c < 0x80 ? 1 : (c >= 0xC2 && c <= 0xDF) ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c >= 0xF0 && c <= 0xF4) ? 4 : 0;
    bool dung = dai > 0 && i + dai <= n;
    for (size_t k = 1; dung && k < dai; k++) dung = (s[i + k] & 0xC0) == 0x80;
    if (dung && dai >= 3) {
      uint8_t c1 = s[i + 1];
      if ((c == 0xE0 && c1 < 0xA0) || (c == 0xED && c1 > 0x9F) || (c == 0xF0 && c1 < 0x90) || (c == 0xF4 && c1 > 0x8F)) dung = false;
    }
    if (!dung) { r += '?'; i++; continue; }
    if (dai > 1) r.concat(s + i, dai);
    else if (c == '"' || c == '\\') { r += '\\'; r += (char)c; }
    else if (c == '\n') r += "\\n";
    else if (c == '\t') r += "\\t";
    else if (c >= 32) r += (char)c;
    i += dai;
  }
  r += '"';
  return r;
}
String chuoiJson(const String &s) { return chuoiJson(s.c_str(), s.length()); }

String layNhatKy() {
  static char ban[CO_NHAT_KY];
  portENTER_CRITICAL(&nkKhoa);
  size_t n = nkDai;
  for (size_t i = 0; i < n; i++) ban[i] = nhatKy[(nkDau + i) % CO_NHAT_KY];
  portEXIT_CRITICAL(&nkKhoa);
  size_t bo = 0;
  while (bo < n && (ban[bo] & 0xC0) == 0x80) bo++;   // bỏ nửa chữ có dấu bị cắt
  return chuoiJson(ban + bo, n - bo);
}

// Đọc 1 giá trị trong JSON phẳng mà server trả về
String layGiaTri(const String &json, const char *ten) {
  int i = json.indexOf(String("\"") + ten + "\"");
  if (i < 0) return "";
  i = json.indexOf(':', i) + 1;
  while (json[i] == ' ') i++;
  if (json[i] == '"') return json.substring(i + 1, json.indexOf('"', i + 1));
  int k = i;
  while (k < (int)json.length() && json[k] != ',' && json[k] != '}') k++;
  String v = json.substring(i, k);
  return v == "null" ? String() : v;
}

void khoiDongLai() {
  delay(200);
  ESP.restart();
}

void noiWifi() {
  WiFi.enableSTA(true);
  WiFi.disconnect();
  WiFi.begin(wifiTen.c_str(), wifiMk.c_str());
#if CONFIG_IDF_TARGET_ESP32C3
  WiFi.setTxPower(WIFI_POWER_8_5dBm);   // C3 Super Mini hay rớt WiFi nếu phát mạnh
#endif
}

// ---------- Tải bản mới về và nạp ----------
class GhiFlash : public Stream {
public:
  size_t write(uint8_t c) override { return write(&c, 1); }
  size_t write(const uint8_t *d, size_t n) override {
    delay(1);   // nhường CPU để watchdog không reset giữa lúc tải
    return Update.write(const_cast<uint8_t *>(d), n);
  }
  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }
};

void moKetNoi(HTTPClient &http, NetworkClientSecure &tls, const char *ham) {
  http.begin(tls, url + "/rest/v1/rpc/" + ham);
  http.addHeader("apikey", khoa);
  http.addHeader("Content-Type", "application/json");
}

void capNhat(int ban, int co, const String &md5) {
  noelCongSerial().printf("[noel] Dang tai ban %d (%d byte)...\n", ban, co);
  NetworkClientSecure tls;
  tls.useBuiltinCACertBundle();
  HTTPClient http;
  http.setTimeout(20000);
  moKetNoi(http, tls, "esp_firmware");
  http.addHeader("Accept", "application/octet-stream");
  int ma = http.POST("{\"p_id\":" + chuoiJson(maMach) + ",\"p_token\":" + chuoiJson(matKhauMach) +
                     ",\"p_version\":" + String(ban) + "}");
  String lyDo = "loi mang " + String(ma);
  if (ma == 200) {
    bool ok = Update.begin(co);
    if (ok) {
      Update.setMD5(md5.c_str());
      GhiFlash dich;
      ok = http.writeToStream(&dich) == co && Update.end();
    }
    if (ok) {
      nvs.putInt("thu", ban);       // để biết nếu bản này bị quay lui
      nvs.putBool("dung", false);
      nvs.putInt("sap", 0);
      khoiDongLai();
    }
    lyDo = Update.errorString();
    Update.abort();
  }
  http.end();
  loi = "Khong nap duoc ban " + String(ban) + ": " + lyDo;
  noelCongSerial().println("[noel] " + loi);
  if (++soLanTaiHong >= 3) {
    banHong = ban;
    nvs.putInt("loi", ban);
    soLanTaiHong = 0;
  }
}

// Bản mới nối được web -> giữ lại, không quay lui nữa
void xacNhanBanMoi() {
  if (!choXacNhan) return;
  esp_ota_mark_app_valid_cancel_rollback();
  choXacNhan = false;
  nvs.remove("thu");
  nvs.remove("loi");
  banHong = 0;
  loi = "";
}

// ---------- Trao đổi với server ----------
bool dongBo() {
  static NetworkClientSecure tls;
  static HTTPClient http;
  tls.useBuiltinCACertBundle();
  http.setTimeout(10000);

  String goi = "{\"p_id\":" + chuoiJson(maMach) + ",\"p_token\":" + chuoiJson(matKhauMach) +
               ",\"p_report\":{\"version\":" + String(NOEL_VERSION) +
               ",\"state\":\"" + trangThai + "\",\"error\":" + chuoiJson(loi) +
               ",\"log\":" + layNhatKy() +
               ",\"info\":{\"chip\":" + chuoiJson(String(ESP.getChipModel())) +
               ",\"ip\":\"" + WiFi.localIP().toString() + "\",\"rssi\":" + String(WiFi.RSSI()) +
               ",\"ram\":" + String(ESP.getFreeHeap()) + ",\"uptime\":" + String(millis() / 1000) +
               ",\"bad\":" + String(banHong) + "}}}";

  moKetNoi(http, tls, "esp_sync");
  int ma = http.POST(goi);
  String kq = ma > 0 ? http.getString() : String();
  http.end();
  if (ma != 200) {
    noelCongSerial().printf("[noel] Server loi %d %s\n", ma, kq.c_str());
    return false;
  }
  xacNhanBanMoi();

  String lenh = layGiaTri(kq, "command");
  if (lenh == "stop") {
    nvs.putBool("dung", true);
    khoiDongLai();
  }
  if (lenh == "restart") {
    nvs.putBool("dung", false);
    nvs.putInt("sap", 0);
    khoiDongLai();
  }
  int ban = layGiaTri(kq, "build_version").toInt();
  if (ban > 0 && ban != NOEL_VERSION && ban != banHong) {
    tls.stop();   // giải phóng RAM trước khi tải
    capNhat(ban, layGiaTri(kq, "fw_size").toInt(), layGiaTri(kq, "fw_md5"));
  }
  return true;
}

void viecNoel(void *) {
  noiWifi();
  uint32_t lanGoi = 0, lanWifi = millis();
  int soLanHong = 0;
  bool daOnDinh = false, daBaoWifi = false;
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(100));
    uint32_t t = millis();
    if (choXacNhan && t > HAN_XAC_NHAN_MS) esp_ota_mark_app_invalid_rollback_and_reboot();
    if (!daOnDinh && t > ON_DINH_MS) {
      nvs.putInt("sap", 0);
      daOnDinh = true;
    }
    if (WiFi.status() != WL_CONNECTED) {
      daBaoWifi = false;
      if (t - lanWifi > 15000) {
        lanWifi = t;
        noelCongSerial().println("[noel] Chua vao duoc WiFi (chi ho tro 2.4GHz), thu lai...");
        noiWifi();
      }
      continue;
    }
    if (!daBaoWifi) {
      noelCongSerial().println("[noel] Da vao WiFi, IP " + WiFi.localIP().toString());
      daBaoWifi = true;
    }
    if (t - lanGoi < CHU_KY_MS * (1 + soLanHong)) continue;
    lanGoi = t;
    soLanHong = dongBo() ? 0 : min(soLanHong + 1, 5);
  }
}

// ---------- Kiểm tra lúc khởi động ----------
void docCauHinh() {
  nvs.begin("noel", false);
  if (strlen(WIFI_SSID) > 0) {   // bản nạp bằng USB mang theo cấu hình -> lưu lại
    nvs.putString("ssid", WIFI_SSID);
    nvs.putString("pass", WIFI_PASS);
    nvs.putString("url", SUPABASE_URL);
    nvs.putString("key", SUPABASE_KEY);
    nvs.putString("id", DEVICE_ID);
    nvs.putString("token", DEVICE_TOKEN);
  }
  wifiTen = nvs.getString("ssid");
  wifiMk = nvs.getString("pass");
  url = nvs.getString("url");
  khoa = nvs.getString("key");
  maMach = nvs.getString("id");
  matKhauMach = nvs.getString("token");
  if (url.endsWith("/")) url.remove(url.length() - 1);
}

void kiemTraKhoiDong() {
#if NOEL_VERSION == 0
  // Vừa nạp bản mới bằng USB -> xóa các cờ cũ
  const char *dauBan = __DATE__ " " __TIME__;
  if (nvs.getString("usb") != dauBan) {
    nvs.putString("usb", dauBan);
    nvs.remove("thu");
    nvs.remove("loi");
    nvs.remove("dung");
    nvs.remove("sap");
  }
#endif
  int thu = nvs.getInt("thu", 0);
  if (thu > 0 && thu != NOEL_VERSION) {   // vừa tải bản "thu" mà lại chạy bản khác
    nvs.putInt("loi", thu);
    nvs.remove("thu");
    nvs.putInt("sap", 0);
  }
  banHong = nvs.getInt("loi", 0);
  if (banHong > 0)
    loi = "Ban " + String(banHong) + " lam mach bi treo hoac mat mang nen da quay lai ban cu. Hay sua code roi gui lai.";

  esp_reset_reason_t lyDo = esp_reset_reason();
  bool biSap = lyDo == ESP_RST_PANIC || lyDo == ESP_RST_INT_WDT || lyDo == ESP_RST_TASK_WDT || lyDo == ESP_RST_WDT;
  int soLanSap = biSap ? nvs.getInt("sap", 0) + 1 : 0;
  nvs.putInt("sap", soLanSap);

  esp_ota_img_states_t tinhTrang;
  choXacNhan = esp_ota_get_state_partition(esp_ota_get_running_partition(), &tinhTrang) == ESP_OK &&
               tinhTrang == ESP_OTA_IMG_PENDING_VERIFY;

  if (nvs.getBool("dung", false)) {
    trangThai = "stopped";
    giuCode = true;
  } else if (soLanSap >= 3) {
    trangThai = "safe";   // sập 3 lần liền: chỉ chạy phần nối web
    giuCode = true;
  }
}

}  // namespace

NoelSerialClass NoelSerial;

size_t NoelSerialClass::write(const uint8_t *duLieu, size_t n) {
  portENTER_CRITICAL(&nkKhoa);
  for (size_t i = 0; i < n; i++) {
    nhatKy[(nkDau + nkDai) % CO_NHAT_KY] = duLieu[i];
    if (nkDai < CO_NHAT_KY) nkDai++;
    else nkDau = (nkDau + 1) % CO_NHAT_KY;
  }
  portEXIT_CRITICAL(&nkKhoa);
  noelCongSerial().write(duLieu, n);
  return n;
}

// Không tự công nhận bản mới; chỉ công nhận khi đã nối được web
extern "C" bool verifyRollbackLater() { return true; }

// Arduino gọi hàm này TRƯỚC setup()
extern "C" void initVariant() {
  noelCongSerial().begin(115200);
  docCauHinh();
  kiemTraKhoiDong();
  xTaskCreatePinnedToCore(viecNoel, "noel", 12288, nullptr, 1, nullptr, 0);
  while (giuCode) delay(1000);   // đã dừng hoặc chế độ an toàn
}
