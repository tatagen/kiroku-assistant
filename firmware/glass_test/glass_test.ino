// 記録アシスタント スマートグラス 接続テスト（カメラなし版）
//
// 使う部品
//   ・ESP32 開発ボード（ELEGOO ESP-32 / ESP32-WROOM-32 / CP2102）
//   ・OLED 0.96インチ 128x64 SSD1306（I2C）
//   ・圧電振動センサーモジュール（アナログ出力）… グラスを指で叩く「タップスイッチ」として使う
//
// 配線
//   OLED   GND→GND   VCC→3V3   SCL→GPIO22   SDA→GPIO21
//   圧電   -（GND）→GND   +（VCC）→3V3   S（信号）→GPIO34
//          ※ VCC は必ず 3V3 につなぐ（5V だと信号が 3.3V を超え、ESP32 を傷めるおそれ）
//
// 操作
//   1回トン        → ★マーク（画面のタイムラインに「重要（グラス）」）
//   2回トントン    → 記録開始・停止
//   基板の BOOT ボタン：短く押す＝★マーク / 3秒押す＝記録開始・停止（圧電がうまく反応しないとき用）
//   ※ 操作が届くと OLED が一瞬白黒反転する（このセンサーは音が出ないため）
//
// 表示
//   1行目  REC 12:34 / STOP / NO WIFI など
//   2行目  PHOTO n  MARK n（画面側の数）
//   3行目  圧電の強さのバー（叩いたときに伸びる。反応が悪ければ TAP_THRESHOLD を調整）
//
// 必要なライブラリ（Arduino IDE のライブラリマネージャで追加）
//   「Adafruit SSD1306」（一緒に「Adafruit GFX Library」も入れる）
// ボード: 「ESP32 Dev Module」
//
// 設定は secrets.h に書く（secrets.example.h をコピー。secrets.h は Git に入れない）

#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include "secrets.h"   // WIFI_SSID, WIFI_PASS, SERVER_URL, DEVICE_USER, APP_PASSWORD

#define PIN_PIEZO 34          // アナログ入力（ADC1。Wi-Fi 使用中でも読める）
#define PIN_BOOT 0            // 基板の BOOT ボタン
#define PIN_SDA 21
#define PIN_SCL 22
#define OLED_ADDR 0x3C        // 映らないときは 0x3D を試す

#define TAP_THRESHOLD 400     // 0〜4095。叩いてもバーが届かなければ下げる、勝手に反応するなら上げる
#define TAP_GAP_MS 120        // 1回の叩きの揺れが収まるまでの時間
#define DOUBLE_TAP_MS 450     // この時間内に2回叩くと「トントン」
#define POLL_MS 2000

Adafruit_SSD1306 oled(128, 64, &Wire, -1);
bool oledOk = false;

// 画面側の記録状態
bool stRec = false, stKnown = false;
long stElapsed = 0;
int stPhotos = 0, stMarks = 0;
uint32_t stAt = 0;
String note = "";             // 一時的なメッセージ（数秒表示）
uint32_t noteAt = 0;
int level = 0;                // 圧電の最近の最大値（バー表示用。表示のたびに少しずつ下げる）
int peak = 0;                 // シリアル表示用の最大値

// ---------------------------------------------------------------- 表示
void flash() {                // 操作の合図（白黒反転）
  if (!oledOk) return;
  oled.invertDisplay(true); delay(120); oled.invertDisplay(false);
}
void setNote(const String& s) { note = s; noteAt = millis(); Serial.println(s); }

void draw() {
  if (!oledOk) return;
  oled.clearDisplay();
  oled.setTextColor(SSD1306_WHITE);
  oled.setTextSize(2);
  oled.setCursor(0, 0);
  if (WiFi.status() != WL_CONNECTED) oled.print("NO WIFI");
  else if (!stKnown) oled.print("READY");
  else {
    long s = stElapsed + (stRec ? (long)((millis() - stAt) / 1000) : 0);
    char l1[16];
    snprintf(l1, sizeof l1, "%s %02ld:%02ld", stRec ? "REC" : "STOP", s / 60, s % 60);
    oled.print(l1);
  }
  oled.setTextSize(1);
  oled.setCursor(0, 22);
  if (note.length() && millis() - noteAt < 3000) oled.print(note);
  else { char l2[32]; snprintf(l2, sizeof l2, "PHOTO %d  MARK %d", stPhotos, stMarks); oled.print(l2); }
  // 圧電の強さバー（縦線がしきい値）
  int w = map(constrain(level, 0, 4095), 0, 4095, 0, 127);
  int th = map(TAP_THRESHOLD, 0, 4095, 0, 127);
  oled.drawRect(0, 40, 128, 10, SSD1306_WHITE);
  oled.fillRect(0, 40, w, 10, SSD1306_WHITE);
  oled.drawFastVLine(th, 36, 18, SSD1306_WHITE);
  oled.setCursor(0, 56);
  oled.print("TAP:MARK  2xTAP:REC");
  oled.display();
}

// ---------------------------------------------------------------- 通信
void connectWiFi() {                 // 最初の1回だけ接続を始め、あとは自動再接続に任せる
  static bool started = false;
  static bool reported = false;
  if (WiFi.status() == WL_CONNECTED) {
    if (!reported) { setNote("IP " + WiFi.localIP().toString()); reported = true; }
    return;
  }
  reported = false;
  if (started) return;
  started = true;
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  for (int i = 0; i < 40 && WiFi.status() != WL_CONNECTED; i++) { delay(250); }
  if (WiFi.status() == WL_CONNECTED) { setNote("IP " + WiFi.localIP().toString()); reported = true; }
  else setNote("WiFi NG: check SSID/2.4GHz");
}

bool beginHttp(HTTPClient& http, WiFiClientSecure& tls, const char* path) {
  String url = String(SERVER_URL) + path;
  bool ok;
  if (url.startsWith("https")) { tls.setInsecure(); ok = http.begin(tls, url); }  // 試作用。本番では setCACert()
  else ok = http.begin(url);
  if (ok) { http.setAuthorization(DEVICE_USER, APP_PASSWORD); http.setTimeout(8000); }
  return ok;
}

long jsonInt(const String& j, const char* key) {   // 小さな JSON から数値を取り出す（簡易版）
  int i = j.indexOf(String("\"") + key + "\":");
  if (i < 0) return 0;
  return j.substring(i + strlen(key) + 3).toInt();
}

void pollState() {
  HTTPClient http; WiFiClientSecure tls;
  if (!beginHttp(http, tls, "/api/device/state")) return;
  int code = http.GET();
  if (code == 200) {
    String j = http.getString();
    bool rec = j.indexOf("\"rec\":true") >= 0;
    if (stKnown && rec != stRec) { setNote(rec ? "RECORDING START" : "RECORDING STOP"); flash(); delay(80); flash(); }
    stRec = rec; stElapsed = jsonInt(j, "elapsed");
    stPhotos = jsonInt(j, "photos"); stMarks = jsonInt(j, "marks");
    stAt = millis(); stKnown = true;
  } else if (code == 401) setNote("401: check password");
  else setNote("server err " + String(code));
  http.end();
}

void sendCommand(const char* cmd) {
  connectWiFi();
  HTTPClient http; WiFiClientSecure tls;
  if (!beginHttp(http, tls, "/api/device/command")) { setNote("send NG"); return; }
  http.addHeader("Content-Type", "application/json");
  int code = http.POST(String("{\"cmd\":\"") + cmd + "\"}");
  http.end();
  if (code == 200) { setNote(String("SENT ") + cmd); flash(); }
  else setNote(String("send NG ") + code);
}

// ---------------------------------------------------------------- 入力
int tapCount = 0;
uint32_t lastTapAt = 0, quietSince = 0;
bool inTap = false;

void readPiezo() {
  int v = analogRead(PIN_PIEZO);
  if (v > level) level = v;
  if (v > peak) peak = v;
  uint32_t now = millis();
  if (v >= TAP_THRESHOLD) {
    if (!inTap) { inTap = true; tapCount++; lastTapAt = now; Serial.printf("tap %d (%d)\n", tapCount, v); }
    quietSince = now;
  } else if (inTap && now - quietSince > TAP_GAP_MS) {
    inTap = false;
  }
  if (tapCount && !inTap && now - lastTapAt > DOUBLE_TAP_MS) {   // 叩き終わったら判定
    if (tapCount >= 2) sendCommand("toggle"); else sendCommand("mark");
    tapCount = 0;
  }
}

void readBoot() {
  if (digitalRead(PIN_BOOT) != LOW) return;
  uint32_t t0 = millis();
  while (digitalRead(PIN_BOOT) == LOW) {
    if (millis() - t0 > 3000) { setNote("release -> REC/STOP"); draw(); }
    delay(10);
  }
  if (millis() - t0 > 3000) sendCommand("toggle"); else if (millis() - t0 > 30) sendCommand("mark");
}

// ---------------------------------------------------------------- 本体
void setup() {
  Serial.begin(115200);
  pinMode(PIN_BOOT, INPUT_PULLUP);
  analogReadResolution(12);
  analogSetPinAttenuation(PIN_PIEZO, ADC_11db);  // 0〜3.3V を読む
  Wire.begin(PIN_SDA, PIN_SCL);
  Wire.setClock(400000);                       // 表示を速く（叩きの取りこぼしを減らす）
  oledOk = oled.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR);
  if (!oledOk) Serial.println("OLED not found (配線と I2C アドレス 0x3C/0x3D を確認)");
  setNote("WiFi...");
  draw();
  connectWiFi();
  flash();
}

void loop() {
  static uint32_t lastPoll = 0, lastDraw = 0;
  readPiezo();
  readBoot();
  if (millis() - lastPoll > POLL_MS) {
    lastPoll = millis();
    connectWiFi();
    if (WiFi.status() == WL_CONNECTED) pollState();
  }
  if (millis() - lastDraw > 100) { lastDraw = millis(); draw(); level = level * 0.8; }
  static uint32_t lastLog = 0;
  if (millis() - lastLog > 250) {               // 圧電の値をシリアルに出す（しきい値調整用）
    lastLog = millis();
    if (peak > 40) Serial.printf("piezo peak %d (threshold %d)\n", peak, TAP_THRESHOLD);
    peak = 0;
  }
  delay(2);
}
