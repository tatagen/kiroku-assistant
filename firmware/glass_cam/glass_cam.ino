// 記録アシスタント スマートグラス用ファームウェア（試作）
// 対象: ESP32-CAM (AI-Thinker)   Arduino IDE: ボード「AI Thinker ESP32-CAM」
//
// 動作: ボタンを押す → 撮影 → サーバーの /api/device/photo に JPEG を送信
//       → 成功で短いピッ、失敗でブーッ（ピエゾ）。小型OLEDに状態を表示（任意）。
//
// 配線（例）
//   ボタン   : GPIO13 と GND の間（内部プルアップ使用）
//   ピエゾ   : GPIO2  と GND の間（パッシブ型なら直結可。大きな音にはトランジスタ経由）
//   OLED     : SSD1306 128x64 I2C  SDA=GPIO14  SCL=GPIO15  （USE_OLED を 1 にする）
//
// 設定は secrets.h に書く（secrets.example.h をコピー。secrets.h は Git に入れない）

#include "esp_camera.h"
#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include "secrets.h"   // WIFI_SSID, WIFI_PASS, SERVER_URL, APP_PASSWORD

#define USE_OLED 0
#define PIN_BUTTON 13
#define PIN_PIEZO 2

#if USE_OLED
#include <Wire.h>
#include <Adafruit_SSD1306.h>   // ライブラリマネージャで「Adafruit SSD1306」を追加
Adafruit_SSD1306 oled(128, 64, &Wire, -1);
#endif

// ---- AI-Thinker ESP32-CAM のカメラ配線
#define PWDN_GPIO_NUM 32
#define RESET_GPIO_NUM -1
#define XCLK_GPIO_NUM 0
#define SIOD_GPIO_NUM 26
#define SIOC_GPIO_NUM 27
#define Y9_GPIO_NUM 35
#define Y8_GPIO_NUM 34
#define Y7_GPIO_NUM 39
#define Y6_GPIO_NUM 36
#define Y5_GPIO_NUM 21
#define Y4_GPIO_NUM 19
#define Y3_GPIO_NUM 18
#define Y2_GPIO_NUM 5
#define VSYNC_GPIO_NUM 25
#define HREF_GPIO_NUM 23
#define PCLK_GPIO_NUM 22

void show(const char* l1, const char* l2 = "") {
  Serial.printf("%s %s\n", l1, l2);
#if USE_OLED
  oled.clearDisplay();
  oled.setTextSize(2); oled.setCursor(0, 0); oled.print(l1);
  oled.setTextSize(1); oled.setCursor(0, 40); oled.print(l2);
  oled.display();
#endif
}

void tone2(int freq, int ms) { tone(PIN_PIEZO, freq, ms); delay(ms + 20); }
void beepOk()   { tone2(2000, 60); }
void beepFail() { tone2(400, 400); }

bool initCamera() {
  camera_config_t c = {};
  c.ledc_channel = LEDC_CHANNEL_0; c.ledc_timer = LEDC_TIMER_0;
  c.pin_d0 = Y2_GPIO_NUM; c.pin_d1 = Y3_GPIO_NUM; c.pin_d2 = Y4_GPIO_NUM; c.pin_d3 = Y5_GPIO_NUM;
  c.pin_d4 = Y6_GPIO_NUM; c.pin_d5 = Y7_GPIO_NUM; c.pin_d6 = Y8_GPIO_NUM; c.pin_d7 = Y9_GPIO_NUM;
  c.pin_xclk = XCLK_GPIO_NUM; c.pin_pclk = PCLK_GPIO_NUM; c.pin_vsync = VSYNC_GPIO_NUM; c.pin_href = HREF_GPIO_NUM;
  c.pin_sccb_sda = SIOD_GPIO_NUM; c.pin_sccb_scl = SIOC_GPIO_NUM;
  c.pin_pwdn = PWDN_GPIO_NUM; c.pin_reset = RESET_GPIO_NUM;
  c.xclk_freq_hz = 20000000;
  c.pixel_format = PIXFORMAT_JPEG;
  c.frame_size = FRAMESIZE_XGA;      // 1024x768（AIに送るのにちょうどよい大きさ）
  c.jpeg_quality = 12;               // 小さいほど高画質・大きいファイル
  c.fb_count = psramFound() ? 2 : 1;
  c.fb_location = psramFound() ? CAMERA_FB_IN_PSRAM : CAMERA_FB_IN_DRAM;
  c.grab_mode = CAMERA_GRAB_LATEST;
  return esp_camera_init(&c) == ESP_OK;
}

void connectWiFi() {
  if (WiFi.status() == WL_CONNECTED) return;
  show("WiFi...", WIFI_SSID);
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  for (int i = 0; i < 40 && WiFi.status() != WL_CONNECTED; i++) delay(250);
  if (WiFi.status() == WL_CONNECTED) show("READY", WiFi.localIP().toString().c_str());
  else show("NO WIFI", "check secrets.h");
}

bool sendPhoto() {
  camera_fb_t* fb = esp_camera_fb_get();
  if (!fb) { show("CAM ERR"); return false; }

  String url = String(SERVER_URL) + "/api/device/photo";
  HTTPClient http;
  WiFiClientSecure tls;
  bool ok;
  if (url.startsWith("https")) {
    tls.setInsecure();               // 試作用：証明書を検証しない。本番では setCACert() を使う
    ok = http.begin(tls, url);
  } else {
    ok = http.begin(url);
  }
  if (ok) {
    http.setAuthorization("glass", APP_PASSWORD);   // Cloudflare版のBasic認証（PC版では無視される）
    http.addHeader("Content-Type", "image/jpeg");
    http.setTimeout(15000);
    int code = http.POST(fb->buf, fb->len);
    ok = (code == 200);
    show(ok ? "SENT" : "SEND ERR", String(code).c_str());
    http.end();
  }
  esp_camera_fb_return(fb);
  return ok;
}

void setup() {
  Serial.begin(115200);
  pinMode(PIN_BUTTON, INPUT_PULLUP);
  pinMode(PIN_PIEZO, OUTPUT);
#if USE_OLED
  Wire.begin(14, 15);
  oled.begin(SSD1306_SWITCHCAPVCC, 0x3C);
  oled.setTextColor(SSD1306_WHITE);
#endif
  if (!initCamera()) { show("CAM FAIL"); beepFail(); return; }
  connectWiFi();
  beepOk(); delay(80); beepOk();
}

void loop() {
  static uint32_t last = 0;
  if (digitalRead(PIN_BUTTON) == LOW && millis() - last > 800) {   // 押しっぱなし・チャタリング対策
    last = millis();
    connectWiFi();
    show("SHOT...");
    tone2(1500, 30);                                               // シャッター音
    if (sendPhoto()) beepOk(); else beepFail();
  }
  delay(20);
}
