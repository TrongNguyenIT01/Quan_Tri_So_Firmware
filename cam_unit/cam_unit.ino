#include <Arduino.h>
#include "esp_camera.h"
#include <WiFi.h>

// Cấu hình uart từ cam qua main
// 2 dây trên bo CAM  GPIO 1 (RX) và GPIO 2 (TX)
#define CAM_UART_RX 1   // Nối sang GPIO 17 (TX) của Main
#define CAM_UART_TX 2   // Nối sang GPIO 16 (RX) của Main
#define UART_BAUD   921600

// -------------------------Chân cam ----------
#define PWDN_GPIO_NUM   -1
#define RESET_GPIO_NUM  -1
#define XCLK_GPIO_NUM   15
#define SIOD_GPIO_NUM    4
#define SIOC_GPIO_NUM    5
#define Y9_GPIO_NUM     16
#define Y8_GPIO_NUM     17
#define Y7_GPIO_NUM     18
#define Y6_GPIO_NUM     12
#define Y5_GPIO_NUM     10
#define Y4_GPIO_NUM      8
#define Y3_GPIO_NUM      9
#define Y2_GPIO_NUM     11
#define VSYNC_GPIO_NUM   6
#define HREF_GPIO_NUM    7
#define PCLK_GPIO_NUM   13

HardwareSerial LinkSerial(1);

// Hàm tính CRC32 chuẩn để Main kiểm tra ảnh truyền qua UART không bị mất byte
uint32_t calcCRC32(const uint8_t *data, size_t length) {
  uint32_t crc = 0xFFFFFFFF;
  for (size_t i = 0; i < length; i++) {
    crc ^= data[i];
    for (int j = 0; j < 8; j++) {
      crc = (crc >> 1) ^ (0xEDB88320 & (-(crc & 1)));
    }
  }
  return ~crc;
}

bool initCamera() {
  camera_config_t config;
  config.ledc_channel = LEDC_CHANNEL_0;
  config.ledc_timer   = LEDC_TIMER_0;
  config.pin_d0       = Y2_GPIO_NUM;
  config.pin_d1       = Y3_GPIO_NUM;
  config.pin_d2       = Y4_GPIO_NUM;
  config.pin_d3       = Y5_GPIO_NUM;
  config.pin_d4       = Y6_GPIO_NUM;
  config.pin_d5       = Y7_GPIO_NUM;
  config.pin_d6       = Y8_GPIO_NUM;
  config.pin_d7       = Y9_GPIO_NUM;
  config.pin_xclk     = XCLK_GPIO_NUM;
  config.pin_pclk     = PCLK_GPIO_NUM;
  config.pin_vsync    = VSYNC_GPIO_NUM;
  config.pin_href     = HREF_GPIO_NUM;
  config.pin_sccb_sda = SIOD_GPIO_NUM;
  config.pin_sccb_scl = SIOC_GPIO_NUM;
  config.pin_pwdn     = PWDN_GPIO_NUM;
  config.pin_reset    = RESET_GPIO_NUM;
  config.xclk_freq_hz = 20000000;
  config.pixel_format = PIXFORMAT_JPEG;

  // Chọn 640x480 (VGA), ảnh ~30-50KB: cỡ này đủ nét cho YuNet + SFace, vóiw gửi nhanh
  config.frame_size   = FRAMESIZE_VGA;
  config.jpeg_quality = 12;
  config.fb_count     = 2;
  config.fb_location  = CAMERA_FB_IN_PSRAM;
  config.grab_mode    = CAMERA_GRAB_LATEST;

  esp_err_t err = esp_camera_init(&config);
  if (err != ESP_OK) {
    Serial.printf("[CAM] Loi khoi tao camera: 0x%x\n", err);
    return false;
  }

  // Tinh chỉnh riêng cho cảm biến OV3660 (lật ảnh nếu bị ngược, cân bằng màu)
  sensor_t *s = esp_camera_sensor_get();
  if (s && s->id.PID == OV3660_PID) {
    s->set_vflip(s, 1);       // chỗ này nếu ảnh có ngược thì đổi về 0 nha ae
    s->set_brightness(s, 1);  // Tăng sáng nhẹ
    s->set_saturation(s, -2); // Giảm ám màu
  }
  return true;
}

void handleCapture() {
  // Bỏ 2 frame cũ nằm sẵn trong bộ đệm để lấy đúng ảnh tươi nhất sau khi bật đèn LED
  for (int i = 0; i < 2; i++) {
    camera_fb_t *old_fb = esp_camera_fb_get();
    if (old_fb) esp_camera_fb_return(old_fb);
  }

  camera_fb_t *fb = esp_camera_fb_get();
  if (!fb) {
    LinkSerial.println("ERR CAPTURE_FAIL");
    return;
  }

  uint32_t crc = calcCRC32(fb->buf, fb->len);

  // Gửi dòng tiêu đề: "IMG <do_dai_byte> <crc32_hex>\n"
  LinkSerial.printf("IMG %u %08X\n", (unsigned int)fb->len, crc);
  // Gửi toàn bộ dữ liệu nhị phân ảnh JPEG ngay sau dấu \n
  LinkSerial.write(fb->buf, fb->len);
  LinkSerial.flush();

  Serial.printf("[CAM] Da gui anh: %u bytes, CRC=%08X\n", (unsigned int)fb->len, crc);
  esp_camera_fb_return(fb); // Bắt buộc giải phóng bộ đệm tránh tràn RAM
}

void setup() {
  Serial.begin(115200);
  // Tắt hoàn toàn WiFi/BT trên con CAM để tiết kiệm điện và chống sụt áp
  WiFi.mode(WIFI_OFF);

  LinkSerial.setRxBufferSize(1024);
  LinkSerial.begin(UART_BAUD, SERIAL_8N1, CAM_UART_RX, CAM_UART_TX);

  if (initCamera()) {
    Serial.println("[CAM] OV3660 san sang!");
  }
}

void loop() {
  if (LinkSerial.available()) {
    String cmd = LinkSerial.readStringUntil('\n');
    cmd.trim();
    if (cmd == "PING") {
      LinkSerial.println("PONG");
    } else if (cmd == "CAP") {
      handleCapture();
    }
  }
}