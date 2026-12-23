#include <Arduino.h>
#include <SPI.h>
#include <WiFi.h>
#include <WiFiClient.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <WiFiManager.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <MFRC522.h>
#include <Adafruit_NeoPixel.h>
#include <LovyanGFX.hpp>

// ================= 1. CHÂN PHẦN CỨNG (GIỮ NGUYÊN THEO SƠ ĐỒ) =================
#define PIN_LED       2
#define LED_COUNT    12
#define PIN_BUZZER    4
#define PIN_BUTTON    1

#define RC522_SCK    40
#define RC522_MOSI   41
#define RC522_MISO   42
#define RC522_SS     39
#define RC522_RST     6

#define MAIN_UART_RX 16
#define MAIN_UART_TX 17
#define UART_BAUD    921600

// ================= 2. DRIVER MÀN HÌNH TFT ST7796U + CẢM ỨNG FT6336U =================
class LGFX : public lgfx::LGFX_Device {
  lgfx::Panel_ST7796 _panel;
  lgfx::Bus_SPI      _bus;
  lgfx::Light_PWM    _light;
  lgfx::Touch_FT5x06 _touch;
public:
  LGFX(void) {
    { auto cfg = _bus.config();
      cfg.spi_host = SPI3_HOST; cfg.spi_mode = 0;
      cfg.freq_write = 40000000; cfg.freq_read = 16000000;
      cfg.pin_sclk = 12; cfg.pin_mosi = 11; cfg.pin_miso = 13; cfg.pin_dc = 9;
      _bus.config(cfg); _panel.setBus(&_bus); }
    { auto cfg = _panel.config();
      cfg.pin_cs = 10; cfg.pin_rst = 14;
      cfg.panel_width = 320; cfg.panel_height = 480;
      cfg.invert = true; cfg.rgb_order = false;
      _panel.config(cfg); }
    { auto cfg = _light.config();
      cfg.pin_bl = 21; cfg.freq = 44100; cfg.pwm_channel = 7;
      _light.config(cfg); _panel.setLight(&_light); }
    { auto cfg = _touch.config();
      cfg.i2c_port = 0; cfg.i2c_addr = 0x38;
      cfg.pin_sda = 8; cfg.pin_scl = 18; cfg.pin_int = 7; cfg.pin_rst = 15;
      cfg.freq = 400000; cfg.x_min = 0; cfg.x_max = 319; cfg.y_min = 0; cfg.y_max = 479;
      _touch.config(cfg); _panel.setTouch(&_touch); }
    setPanel(&_panel);
  }
};

LGFX tft;
MFRC522 rfid(RC522_SS, RC522_RST);
Adafruit_NeoPixel ring(LED_COUNT, PIN_LED, NEO_GRB + NEO_KHZ800);
HardwareSerial CamSerial(1);
Preferences prefs;

WiFiClientSecure mqttNetClient;
PubSubClient mqtt(mqttNetClient);

// ================= 3. CẤU HÌNH LƯU TRONG FLASH NVS =================
struct DeviceConfig {
  String deviceId    = "DEV01";
  String deviceToken = "";
  String apiBase     = "https://quantriso.io.vn";
  String mqttHost    = "c1191911.aka.ap-southeast-1.emqxsl.com"; // địa chỉ mqtt trên emqx
  int    mqttPort    = 8883;
  String mqttUser    = "quantriso_IoT";
  String mqttPass    = "NPK@MQTT@!";
} cfg;

// Trạng thái hiện tại do Server điều khiển qua MQTT
String currentMode = "IDLE";     // IDLE | ATTENDANCE | ASSIGN_CARD | ENROLL_FACE
String sessionTitle = "";
String enrollStudentName = "";
int    enrollTarget = 3;

uint8_t *imgBuf = nullptr;
const size_t MAX_IMG_SIZE = 150 * 1024;

String lastUid = "";
unsigned long lastScanMs = 0;
unsigned long lastMqttRetryMs = 0;
unsigned long btnHoldStart = 0;
unsigned long lastEnrollShotMs = 0;

// ================= 4. TIỆN ÍCH PHẦN CỨNG & GIAO DIỆN =================
uint32_t calcCRC32(const uint8_t *data, size_t length) {
  uint32_t crc = 0xFFFFFFFF;
  for (size_t i = 0; i < length; i++) {
    crc ^= data[i];
    for (int j = 0; j < 8; j++) crc = (crc >> 1) ^ (0xEDB88320 & (-(crc & 1)));
  }
  return ~crc;
}

void beep(int ms = 80) {
  digitalWrite(PIN_BUZZER, HIGH); delay(ms); digitalWrite(PIN_BUZZER, LOW);
}

void setRingColor(uint8_t r, uint8_t g, uint8_t b) {
  for (int i = 0; i < LED_COUNT; i++) ring.setPixelColor(i, ring.Color(r, g, b));
  ring.show();
}

uint16_t colorFromName(const String &name) {
  if (name == "green")  return TFT_DARKGREEN;
  if (name == "yellow") return 0xB400; // Vàng đậm dễ đọc chữ trắng
  if (name == "orange") return TFT_ORANGE;
  if (name == "red")    return TFT_MAROON;
  if (name == "blue")   return TFT_NAVY;
  if (name == "cyan")   return TFT_DARKCYAN;
  return TFT_DARKGREY;
}

void drawTopBar() {
  tft.fillRect(0, 0, 320, 44, TFT_BLACK);
  tft.setTextDatum(ML_DATUM);
  tft.setTextSize(2);
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  tft.drawString(cfg.deviceId, 10, 22);

  // Chấm trạng thái WiFi + MQTT
  tft.fillCircle(120, 22, 6, WiFi.isConnected() ? TFT_GREEN : TFT_RED);
  tft.fillCircle(142, 22, 6, mqtt.connected() ? TFT_CYAN : TFT_ORANGE);

  // Nút cảm ứng "CAI DAT" ở góc trên bên phải (x: 215..315, y: 4..40)
  tft.fillRoundRect(215, 6, 98, 32, 6, TFT_DARKGREY);
  tft.setTextDatum(MC_DATUM);
  tft.setTextSize(2);
  tft.setTextColor(TFT_WHITE, TFT_DARKGREY);
  tft.drawString("CAI DAT", 264, 22);
}

void drawMainScreen(uint16_t bg, const String &line1, const String &line2 = "", const String &line3 = "") {
  tft.fillRect(0, 44, 320, 436, bg);
  drawTopBar();
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(TFT_WHITE, bg);
  tft.setTextSize(3);
  tft.drawString(line1, 160, 185);
  tft.setTextSize(2);
  if (line2.length()) tft.drawString(line2, 160, 250);
  if (line3.length()) tft.drawString(line3, 160, 295);
}

void renderCurrentModeScreen() {
  if (currentMode == "ATTENDANCE") {
    drawMainScreen(TFT_DARKGREEN, "MOI QUET THE", sessionTitle, "Nhin thang vao camera");
  } else if (currentMode == "ASSIGN_CARD") {
    drawMainScreen(TFT_NAVY, "GAN THE RFID", "Cham the moi vao dau doc", "De gan cho hoc vien");
  } else if (currentMode == "ENROLL_FACE") {
    drawMainScreen(TFT_PURPLE, "CHUP MAU MAT", enrollStudentName, "Nhin thang vao camera...");
  } else {
    drawMainScreen(TFT_DARKGREY, "CHUA MO PHIEN", "Cho HLV mo diem danh", "Web: quantriso.io.vn");
  }
}

// ================= 5. LƯU / ĐỌC NVS & WIFIMANAGER CAPTIVE PORTAL =================
void loadConfig() {
  prefs.begin("qts_iot", true);
  cfg.deviceId    = prefs.getString("dev_id",   cfg.deviceId);
  cfg.deviceToken = prefs.getString("dev_tok",  cfg.deviceToken);
  cfg.apiBase     = prefs.getString("api_base", cfg.apiBase);
  // cfg.mqttHost    = prefs.getString("mq_host",  cfg.mqttHost);
  // cfg.mqttPort    = prefs.getInt("mq_port",     cfg.mqttPort);
  // cfg.mqttUser    = prefs.getString("mq_user",  cfg.mqttUser);
  // cfg.mqttPass    = prefs.getString("mq_pass",  cfg.mqttPass);
  prefs.end();
}

void saveConfig() {
  prefs.begin("qts_iot", false);
  prefs.putString("dev_id",   cfg.deviceId);
  prefs.putString("dev_tok",  cfg.deviceToken);
  prefs.putString("api_base", cfg.apiBase);
  prefs.putString("mq_host",  cfg.mqttHost);
  prefs.putInt("mq_port",     cfg.mqttPort);
  prefs.putString("mq_user",  cfg.mqttUser);
  prefs.putString("mq_pass",  cfg.mqttPass);
  prefs.end();
}

void openSetupPortal(bool forcePortal) {
  drawMainScreen(TFT_NAVY, "CAI DAT WIFI", "WiFi: QuanTriSo-Setup", "IP: 192.168.4.1");

  WiFiManager wm;
  wm.setConfigPortalTimeout(180);

  WiFiManagerParameter pDevId("dev_id",   "Ma thiet bi (vd: DEV01)", cfg.deviceId.c_str(), 20);
  WiFiManagerParameter pToken("dev_tok",  "Device Token (tu Web)",   cfg.deviceToken.c_str(), 80);
  WiFiManagerParameter pApi  ("api_base", "Server API URL",          cfg.apiBase.c_str(), 100);
  WiFiManagerParameter pMHost("mq_host",  "MQTT Host (IP/Domain)",   cfg.mqttHost.c_str(), 80);
  String portStr = String(cfg.mqttPort);
  WiFiManagerParameter pMPort("mq_port",  "MQTT Port (1883)",        portStr.c_str(), 6);
  WiFiManagerParameter pMUser("mq_user",  "MQTT Username",           cfg.mqttUser.c_str(), 40);
  WiFiManagerParameter pMPass("mq_pass",  "MQTT Password",           cfg.mqttPass.c_str(), 40);

  wm.addParameter(&pDevId);
  wm.addParameter(&pToken);
  wm.addParameter(&pApi);
  wm.addParameter(&pMHost);
  wm.addParameter(&pMPort);
  wm.addParameter(&pMUser);
  wm.addParameter(&pMPass);

  bool ok = forcePortal ? wm.startConfigPortal("QuanTriSo-Setup", "12345678")
                        : wm.autoConnect("QuanTriSo-Setup", "12345678");
  if (ok) {
    cfg.deviceId    = String(pDevId.getValue());   cfg.deviceId.trim();
    cfg.deviceToken = String(pToken.getValue());   cfg.deviceToken.trim();
    cfg.apiBase     = String(pApi.getValue());     cfg.apiBase.trim();
    cfg.mqttHost    = String(pMHost.getValue());   cfg.mqttHost.trim();
    cfg.mqttPort    = String(pMPort.getValue()).toInt();
    if (cfg.mqttPort <= 0) cfg.mqttPort = 1883;
    cfg.mqttUser    = String(pMUser.getValue());   cfg.mqttUser.trim();
    cfg.mqttPass    = String(pMPass.getValue());   cfg.mqttPass.trim();
    saveConfig();
    beep(60); delay(60); beep(60);
    if (forcePortal) ESP.restart();
  }
}

// ================= 6. CHỤP ẢNH TỪ CON CAM QUA UART =================
size_t captureFromCam() {
  while (CamSerial.available()) CamSerial.read();
  CamSerial.println("CAP");

  unsigned long t0 = millis();
  String header = "";
  while (millis() - t0 < 3000) {
    if (CamSerial.available()) {
      header = CamSerial.readStringUntil('\n');
      header.trim();
      if (header.startsWith("IMG ") || header.startsWith("ERR ")) break;
    }
  }
  if (!header.startsWith("IMG ")) return 0;

  size_t expectedLen = 0;
  uint32_t expectedCrc = 0;
  sscanf(header.c_str(), "IMG %u %X", (unsigned int *)&expectedLen, &expectedCrc);
  if (expectedLen == 0 || expectedLen > MAX_IMG_SIZE) return 0;

  size_t received = 0;
  t0 = millis();
  while (received < expectedLen && (millis() - t0 < 3000)) {
    if (CamSerial.available()) {
      received += CamSerial.readBytes(imgBuf + received, expectedLen - received);
    }
  }
  if (received != expectedLen) return 0;
  if (calcCRC32(imgBuf, expectedLen) != expectedCrc) return 0;
  return expectedLen;
}

// ================= 7. GỬI HTTP / HTTPS LÊN FASTAPI =================
String postMultipartImage(const String &endpoint, const String &uid, const uint8_t *jpg, size_t jpgLen) {
  String fullUrl = cfg.apiBase + endpoint;
  bool isHttps = fullUrl.startsWith("https://");

  // Tách host, port, path từ URL
  String tmp = fullUrl.substring(isHttps ? 8 : 7);
  int slashIdx = tmp.indexOf('/');
  String hostPort = (slashIdx > 0) ? tmp.substring(0, slashIdx) : tmp;
  String path     = (slashIdx > 0) ? tmp.substring(slashIdx) : "/";
  String host     = hostPort;
  int port        = isHttps ? 443 : 80;
  int colonIdx    = hostPort.indexOf(':');
  if (colonIdx > 0) {
    host = hostPort.substring(0, colonIdx);
    port = hostPort.substring(colonIdx + 1).toInt();
  }

  WiFiClient plainClient;
  WiFiClientSecure tlsClient;
  tlsClient.setInsecure(); // Giai đoạn triển khai nhanh; bản final có thể gắn setCACert(ROOT_CA)
  Client *net = isHttps ? (Client *)&tlsClient : (Client *)&plainClient;

  if (!net->connect(host.c_str(), port)) {
    Serial.println("[HTTP] Khong ket noi duoc toi " + host);
    return "";
  }

  String boundary = "----QuanTriSoBoundary7MA4YWxkTrZu0gW";
  String head = "";
  if (uid.length() > 0) {
    head += "--" + boundary + "\r\n";
    head += "Content-Disposition: form-data; name=\"uid\"\r\n\r\n" + uid + "\r\n";
  }
  head += "--" + boundary + "\r\n";
  head += "Content-Disposition: form-data; name=\"image\"; filename=\"cam.jpg\"\r\n";
  head += "Content-Type: image/jpeg\r\n\r\n";
  String tail = "\r\n--" + boundary + "--\r\n";

  size_t totalLen = head.length() + jpgLen + tail.length();

  net->print("POST " + path + " HTTP/1.1\r\n");
  net->print("Host: " + host + "\r\n");
  net->print("X-Device-Token: " + cfg.deviceToken + "\r\n");
  net->print("Content-Type: multipart/form-data; boundary=" + boundary + "\r\n");
  net->print("Content-Length: " + String(totalLen) + "\r\n");
  net->print("Connection: close\r\n\r\n");

  net->print(head);
  // Gửi dữ liệu ảnh theo từng gói 2048 byte để không tràn bộ đệm TCP
  size_t sent = 0;
  while (sent < jpgLen) {
    size_t chunk = min((size_t)2048, jpgLen - sent);
    net->write(jpg + sent, chunk);
    sent += chunk;
  }
  net->print(tail);

  // Đọc phản hồi HTTP
  String response = "";
  unsigned long t0 = millis();
  while ((net->connected() || net->available()) && (millis() - t0 < 10000)) {
    while (net->available()) response += (char)net->read();
  }
  net->stop();

  int bodyIdx = response.indexOf("\r\n\r\n");
  return (bodyIdx > 0) ? response.substring(bodyIdx + 4) : "";
}

void postCardDetected(const String &uid) {
  WiFiClientSecure tlsClient;
  tlsClient.setInsecure();
  HTTPClient http;
  String url = cfg.apiBase + "/api/v1/device/card-detected";
  if (url.startsWith("https://")) http.begin(tlsClient, url);
  else http.begin(url);
  http.addHeader("X-Device-Token", cfg.deviceToken);
  http.addHeader("Content-Type", "application/x-www-form-urlencoded");
  int code = http.POST("uid=" + uid);
  Serial.printf("[CARD] POST card-detected code=%d\n", code);
  http.end();
}

// ================= 8. MQTT CALLBACK & KẾT NỐI MOSQUITTO =================
void onMqttMessage(char *topic, byte *payload, unsigned int length) {
  String msg;
  for (unsigned int i = 0; i < length; i++) msg += (char)payload[i];
  Serial.println("[MQTT] Nhan lenh: " + msg);

  JsonDocument doc;
  if (deserializeJson(doc, msg) != DeserializationError::Ok) return;

  String newMode = doc["mode"] | "IDLE";
  JsonObject p = doc["payload"];

  currentMode = newMode;
  sessionTitle = p["title"] | "";
  enrollStudentName = p["student_name"] | "";
  enrollTarget = p["target_count"] | 3;

  beep(60);
  renderCurrentModeScreen();
}

void ensureMqttConnected() {
  if (!WiFi.isConnected() || mqtt.connected() || cfg.mqttHost.isEmpty()) return;
  if (millis() - lastMqttRetryMs < 5000) return;
  lastMqttRetryMs = millis();

  String statusTopic = "quantriso/devices/" + cfg.deviceId + "/status";
  String cmdTopic    = "quantriso/devices/" + cfg.deviceId + "/cmd";
  String clientId    = "qts-" + cfg.deviceId + "-" + String(random(1000, 9999));

  Serial.printf("[MQTT] Dang ket noi %s:%d...\n", cfg.mqttHost.c_str(), cfg.mqttPort);
  bool ok = mqtt.connect(
    clientId.c_str(),
    cfg.mqttUser.length() ? cfg.mqttUser.c_str() : nullptr,
    cfg.mqttPass.length() ? cfg.mqttPass.c_str() : nullptr,
    statusTopic.c_str(), 1, true, "offline"   // LWT: mất điện tự báo offline
  );

  if (ok) {
    Serial.println("[MQTT] Ket noi Mosquitto THANH CONG!");
    mqtt.publish(statusTopic.c_str(), "online", true);
    mqtt.subscribe(cmdTopic.c_str(), 1);
    drawTopBar();
  } else {
    Serial.printf("[MQTT] That bai, rc=%d\n", mqtt.state());
    drawTopBar();
  }
}

// ================= 9. SETUP & LOOP CHÍNH =================
void setup() {
  Serial.begin(115200);
  pinMode(PIN_BUZZER, OUTPUT); digitalWrite(PIN_BUZZER, LOW);
  pinMode(PIN_BUTTON, INPUT_PULLUP);

  imgBuf = (uint8_t *)ps_malloc(MAX_IMG_SIZE);
  ring.begin(); ring.setBrightness(60); setRingColor(0, 0, 0);

  tft.init(); tft.setRotation(0); tft.setBrightness(200);
  loadConfig();

  SPI.begin(RC522_SCK, RC522_MISO, RC522_MOSI, RC522_SS);
  rfid.PCD_Init();

  CamSerial.setRxBufferSize(16384);
  CamSerial.begin(UART_BAUD, SERIAL_8N1, MAIN_UART_RX, MAIN_UART_TX);

  drawMainScreen(TFT_NAVY, "QUAN TRI SO", "Dang ket noi WiFi...", cfg.deviceId);
  openSetupPortal(false); // Tự nối WiFi cũ; nếu chưa có sẽ tự phát AP QuanTriSo-Setup

  mqttNetClient.setInsecure();
  mqtt.setServer(cfg.mqttHost.c_str(), cfg.mqttPort);
  mqtt.setBufferSize(1024);
  mqtt.setCallback(onMqttMessage);

  renderCurrentModeScreen();
}

void loop() {
  // 1. Duy trì kết nối MQTT
  ensureMqttConnected();
  if (mqtt.connected()) mqtt.loop();

  // 2. Chạm nút cảm ứng "CAI DAT" (góc trên phải) để mở WiFiManager
  uint16_t tx, ty;
  if (tft.getTouch(&tx, &ty)) {
    if (tx >= 210 && ty <= 46) {
      beep(80);
      openSetupPortal(true);
    }
  }

  // 3. Hoặc nhấn giữ nút cứng GPIO 1 trong 3 giây để mở WiFiManager
  if (digitalRead(PIN_BUTTON) == LOW) {
    if (btnHoldStart == 0) btnHoldStart = millis();
    else if (millis() - btnHoldStart > 3000) {
      btnHoldStart = 0;
      beep(150);
      openSetupPortal(true);
    }
  } else {
    btnHoldStart = 0;
  }

  // 4. Chế độ ENROLL_FACE: tự động đếm ngược chụp ảnh mẫu mỗi 3 giây gửi lên server
  if (currentMode == "ENROLL_FACE" && millis() - lastEnrollShotMs > 3000) {
    lastEnrollShotMs = millis();
    setRingColor(255, 255, 255);
    drawMainScreen(TFT_PURPLE, "DANG CHUP MAU...", enrollStudentName, "Giu nguyen khuon mat");
    delay(600);
    size_t len = captureFromCam();
    setRingColor(0, 0, 0);

    if (len > 0) {
      String body = postMultipartImage("/api/v1/device/enroll-face", "", imgBuf, len);
      JsonDocument res;
      if (deserializeJson(res, body) == DeserializationError::Ok) {
        String col = res["color"] | "blue";
        String title = res["title"] | "DA LUU";
        String msg = res["message"] | "";
        drawMainScreen(colorFromName(col), title, msg);
        beep(col == "green" ? 80 : 200);
        delay(1200);
      }
    }
    renderCurrentModeScreen();
  }

  // 5. Đọc thẻ RFID RC522
  if (rfid.PICC_IsNewCardPresent() && rfid.PICC_ReadCardSerial()) {
    String uid = "";
    for (byte i = 0; i < rfid.uid.size; i++) {
      if (rfid.uid.uidByte[i] < 0x10) uid += "0";
      uid += String(rfid.uid.uidByte[i], HEX);
    }
    uid.toUpperCase();
    rfid.PICC_HaltA();
    rfid.PCD_StopCrypto1();

    // Chống quét lặp cùng 1 thẻ trong 4 giây
    if (uid == lastUid && millis() - lastScanMs < 4000) return;
    lastUid = uid; lastScanMs = millis();

    if (currentMode == "IDLE") {
      beep(250);
      drawMainScreen(TFT_DARKGREY, "CHUA MO PHIEN", "Vui long bao HLV", "UID: " + uid);
      delay(1500);
      renderCurrentModeScreen();
      return;
    }

    if (currentMode == "ASSIGN_CARD") {
      beep(80);
      drawMainScreen(TFT_NAVY, "DA DOC THE", "UID: " + uid, "Dang gui len Web...");
      postCardDetected(uid);
      delay(1500);
      renderCurrentModeScreen();
      return;
    }

    if (currentMode == "ATTENDANCE") {
      beep(70);
      setRingColor(255, 255, 255);
      drawMainScreen(TFT_NAVY, "NHIN VAO CAMERA", "Dang chup anh...", uid);
      delay(800);

      size_t len = captureFromCam();
      setRingColor(0, 0, 0);

      if (len == 0) {
        beep(350);
        drawMainScreen(TFT_RED, "LOI CAMERA", "Vui long quet lai!");
        delay(2000);
        renderCurrentModeScreen();
        return;
      }

      drawMainScreen(TFT_NAVY, "DANG XAC MINH", "Vui long cho...");
      String body = postMultipartImage("/api/v1/device/scan", uid, imgBuf, len);
      Serial.println("[SCAN] Phan hoi server: " + body);

      JsonDocument res;
      if (deserializeJson(res, body) == DeserializationError::Ok) {
        String col   = res["color"]   | "red";
        String title = res["title"]   | "KET QUA";
        String msg   = res["message"] | "";
        drawMainScreen(colorFromName(col), title, msg);
        if (col == "green") { beep(60); delay(60); beep(60); }
        else { beep(350); }
      } else {
        beep(350);
        drawMainScreen(TFT_RED, "LOI KET NOI", "Khong goi duoc server");
      }
      delay(2500);
      renderCurrentModeScreen();
    }
  }
}