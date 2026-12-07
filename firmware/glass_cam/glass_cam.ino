// 記録アシスタント スマートグラス用ファームウェア（試作）
// 対象: ESP32-CAM (AI-Thinker)   Arduino IDE: ボード「AI Thinker ESP32-CAM」
//
// 動作（ボタン1つ）
//   短く押す   → 撮影して /api/device/photo に JPEG を送信（成功ピッ／失敗ブーッ）
//   1秒押す    → ★マーク（/api/device/command  {"cmd":"mark"}）       ピピッ
//   3秒押す    → 記録開始・停止（{"cmd":"toggle"}）                   ピー
//   2秒ごとに /api/device/state を読み、小型OLEDに「REC 12:34 / 写真数 / ★数」を表示。
//   記録の開始・停止を検知したら音で知らせる。
// 画面側（ブラウザ）で「👓 スマートグラスと連携」をオンにしておくこと。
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
#include "secrets.h"   // WIFI_SSID, WIFI_PASS, SERVER_URL, DEVICE_USER, APP_PASSWORD

#define USE_OLED 0
#define PIN_BUTTON 13
#define PIN_PIEZO 2

#if USE_OLED
#include <Wire.h>
#include <Adafruit_SSD1306.h>   // ライブラリマネージャで「Adafruit SSD1306」を追加
Adafruit_SSD1306 oled(128, 64, &Wire, -1);
#endif

#define LONG_MS 1000
#define VLONG_MS 3000
#define POLL_MS 2000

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

// 共通：HTTP 接続（https なら試作用に証明書検証なし）
bool beginHttp(HTTPClient& http, WiFiClientSecure& tls, const String& path) {
  String url = String(SERVER_URL) + path;
  bool ok;
  if (url.startsWith("https")) { tls.setInsecure(); ok = http.begin(tls, url); }  // 本番では setCACert() を使う
  else ok = http.begin(url);
  if (ok) { http.setAuthorization(DEVICE_USER, APP_PASSWORD); http.setTimeout(15000); }
  return ok;
}

bool sendCommand(const char* cmd) {
  HTTPClient http; WiFiClientSecure tls;
  if (!beginHttp(http, tls, "/api/device/command")) return false;
  http.addHeader("Content-Type", "application/json");
  int code = http.POST(String("{\"cmd\":\"") + cmd + "\"}");
  http.end();
  return code == 200;
}

// 画面側の記録状態（OLED表示用）
bool stRec = false; long stElapsed = 0; int stPhotos = 0, stMarks = 0; uint32_t stAt = 0; bool stKnown = false;

long jsonInt(const String& j, const char* key) {          // 小さなJSONから数値を取り出す（ライブラリ不要の簡易版）
  int i = j.indexOf(String("\"") + key + "\":"); if (i < 0) return 0;
  return j.substring(i + strlen(key) + 3).toInt();
}
void pollState() {
  HTTPClient http; WiFiClientSecure tls;
  if (!beginHttp(http, tls, "/api/device/state")) return;
  if (http.GET() == 200) {
    String j = http.getString();
    bool rec = j.indexOf("\"rec\":true") >= 0;
    if (stKnown && rec != stRec) { if (rec) { tone2(1500, 80); tone2(2000, 80); } else tone2(1000, 300); }
    stRec = rec; stElapsed = jsonInt(j, "elapsed"); stPhotos = jsonInt(j, "photos"); stMarks = jsonInt(j, "marks");
    stAt = millis(); stKnown = true;
  }
  http.end();
}
void showStatus() {
  long s = stElapsed + (stRec ? (millis() - stAt) / 1000 : 0);
  char l1[16], l2[32];
  snprintf(l1, sizeof l1, "%s %02ld:%02ld", stRec ? "REC" : "STOP", s / 60, s % 60);
  snprintf(l2, sizeof l2, "PHOTO %d  MARK %d", stPhotos, stMarks);
  show(l1, l2);
}

bool sendPhoto() {
  camera_fb_t* fb = esp_camera_fb_get();
  if (!fb) { show("CAM ERR"); return false; }

  HTTPClient http;
  WiFiClientSecure tls;
  bool ok = beginHttp(http, tls, "/api/device/photo");
  if (ok) {
    http.addHeader("Content-Type", "image/jpeg");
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
  static uint32_t lastPoll = 0;
  if (digitalRead(PIN_BUTTON) == LOW) {
    delay(30);                                                     // チャタリング対策
    uint32_t t0 = millis(); bool cue1 = false, cue3 = false;
    while (digitalRead(PIN_BUTTON) == LOW) {                       // 押している長さを測る（区切りで音を出す）
      uint32_t d = millis() - t0;
      if (!cue1 && d >= LONG_MS) { tone2(1800, 40); cue1 = true; }
      if (!cue3 && d >= VLONG_MS) { tone2(1800, 40); tone2(1800, 40); cue3 = true; }
      delay(10);
    }
    uint32_t held = millis() - t0;
    connectWiFi();
    if (held >= VLONG_MS) {
      show("REC/STOP"); if (sendCommand("toggle")) tone2(2000, 200); else beepFail();
    } else if (held >= LONG_MS) {
      show("MARK *"); if (sendCommand("mark")) { beepOk(); beepOk(); } else beepFail();
    } else {
      show("SHOT...");
      tone2(1500, 30);                                             // シャッター音
      if (sendPhoto()) beepOk(); else beepFail();
    }
    lastPoll = 0;                                                  // すぐ状態を取り直す
  }
  if (millis() - lastPoll > POLL_MS) {
    lastPoll = millis();
    if (WiFi.status() == WL_CONNECTED) pollState();
  }
  if (stKnown) showStatus();
  delay(20);
}
