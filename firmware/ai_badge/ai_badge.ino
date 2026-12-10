// AI名札（試作1号：今ある部品で作る版）
//
// 胸に付ける名札。ふだんは名前を表示し、トントンと叩くと記録アシスタント（スマホ/PCの画面）が
// 記録を始める。記録中は「● 記録中 12:34」と、AIが聞き取った最新の発言を日本語で表示する。
// 記録を止めて文書を作ると「文書ができました・要確認n箇所」と名札に出る。
//
// 使う部品（glass_test と同じ配線）
//   ・ESP32 開発ボード（ELEGOO ESP-32 / CP2102）
//   ・OLED 0.96インチ 128x64 SSD1306（I2C）   GND→GND VCC→3V3 SCL→GPIO22 SDA→GPIO21
//   ・圧電振動センサー                         -→GND  +→3V3  S→GPIO34
//
// 操作
//   1回トン      → ★マーク        2回トントン → 記録開始・停止
//   BOOT ボタン  → 短く＝★マーク / 3秒＝記録開始・停止
//
// ライブラリ: LovyanGFX（日本語フォント入り）
// ボード: ESP32 Dev Module、Partition Scheme は「Huge APP (3MB No OTA)」（日本語フォントが大きいため）
//
// 設定は secrets.h（secrets.example.h をコピー。Git に入れない）
//   WIFI_SSID, WIFI_PASS, SERVER_URL, DEVICE_USER, APP_PASSWORD, BADGE_NAME, BADGE_ROLE

#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#define LGFX_USE_V1
#include <LovyanGFX.hpp>
#include "secrets.h"

#ifndef BADGE_NAME
#define BADGE_NAME "山田 花子"
#endif
#ifndef BADGE_ROLE
#define BADGE_ROLE "記録アシスタント"
#endif

#define PIN_PIEZO 34
#define PIN_BOOT 0
#define TAP_THRESHOLD 400
#define TAP_GAP_MS 120
#define DOUBLE_TAP_MS 450
#define POLL_MS 2000

// ---------------------------------------------------------------- 画面（後で丸型カラー液晶 GC9A01 に替えるときはここだけ変える）
class LGFX : public lgfx::LGFX_Device {
  lgfx::Panel_SSD1306 _panel;
  lgfx::Bus_I2C _bus;
 public:
  LGFX() {
    auto b = _bus.config();
    b.i2c_port = 0; b.freq_write = 400000; b.freq_read = 400000;
    b.pin_sda = 21; b.pin_scl = 22; b.i2c_addr = 0x3C;   // 映らないときは 0x3D
    _bus.config(b);
    _panel.setBus(&_bus);
    auto p = _panel.config();
    p.panel_width = 128; p.panel_height = 64;
    _panel.config(p);
    setPanel(&_panel);
  }
};
LGFX lcd;
LGFX_Sprite spr(&lcd);
const lgfx::IFont* JP = &fonts::lgfxJapanGothic_12;
const int W = 128, H = 64, LH = 13;   // 1行の高さ

// ---------------------------------------------------------------- 状態
bool stRec = false, stKnown = false;
long stElapsed = 0;
uint32_t stAt = 0;
String stText = "";           // 画面側から届く日本語の1文（最新の発言など）
String note = "";             // 一時的なお知らせ（3秒）
uint32_t noteAt = 0;
uint32_t invertUntil = 0;     // 操作の合図（白黒反転）

void setNote(const String& s) { note = s; noteAt = millis(); Serial.println(s); }
void flash() { invertUntil = millis() + 150; }

// UTF-8 の文字列を幅 W で折り返し、行に分ける
int wrap(const String& s, String* lines, int maxLines) {
  int n = 0; String cur = "";
  for (int i = 0; i < (int)s.length();) {
    uint8_t c = s[i];
    int len = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
    String ch = s.substring(i, i + len); i += len;
    if (spr.textWidth(cur + ch) > W) {
      if (n < maxLines) lines[n] = cur; else { for (int k = 1; k < maxLines; k++) lines[k - 1] = lines[k]; lines[maxLines - 1] = cur; }
      n++; cur = "";
    }
    cur += ch;
  }
  if (cur.length()) {
    if (n < maxLines) lines[n] = cur; else { for (int k = 1; k < maxLines; k++) lines[k - 1] = lines[k]; lines[maxLines - 1] = cur; }
    n++;
  }
  return n < maxLines ? n : maxLines;   // 長いときは最後の maxLines 行（最新の部分）を残す
}

void centered(const String& s, int y) { spr.drawString(s, (W - spr.textWidth(s)) / 2, y); }

void draw() {
  spr.fillScreen(0);
  spr.setTextColor(1, 0);
  spr.setFont(JP); spr.setTextSize(1);
  bool showNote = note.length() && millis() - noteAt < 3000;

  if (stKnown && stRec) {
    // 記録中：上に帯、下に最新の発言
    long s = stElapsed + (long)((millis() - stAt) / 1000);
    char hdr[32]; snprintf(hdr, sizeof hdr, "● 記録中  %02ld:%02ld", s / 60, s % 60);
    spr.fillRect(0, 0, W, LH + 1, 1);
    spr.setTextColor(0, 1); spr.drawString(hdr, 2, 1); spr.setTextColor(1, 0);
    String lines[4];
    int n = wrap(showNote ? note : (stText.length() ? stText : String("お話しください…")), lines, 4);
    for (int i = 0; i < n; i++) spr.drawString(lines[i], 0, LH + 2 + i * LH);
  } else {
    // ふだん：役割・名前・お知らせ
    centered(BADGE_ROLE, 0);
    spr.setTextSize(2); centered(BADGE_NAME, 14); spr.setTextSize(1);
    String msg;
    if (showNote) msg = note;
    else if (WiFi.status() != WL_CONNECTED) msg = "Wi-Fi 接続中…";
    else if (!stKnown) msg = "画面とつながっていません";
    else if (stText.length()) msg = stText;
    else msg = "トントンで記録開始";
    String lines[2];
    int n = wrap(msg, lines, 2);
    for (int i = 0; i < n; i++) spr.drawString(lines[i], 0, 40 + i * LH);
  }
  if (millis() < invertUntil) spr.fillRect(0, 0, W, H, 1);   // 合図：一瞬、全面を光らせる
  spr.pushSprite(0, 0);
}

// ---------------------------------------------------------------- 通信
void connectWiFi() {
  static bool started = false;
  if (WiFi.status() == WL_CONNECTED || started) return;
  started = true;
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  for (int i = 0; i < 40 && WiFi.status() != WL_CONNECTED; i++) delay(250);
  setNote(WiFi.status() == WL_CONNECTED ? "Wi-Fi OK " + WiFi.localIP().toString() : String("Wi-Fi NG：SSIDと2.4GHzを確認"));
}

bool beginHttp(HTTPClient& http, WiFiClientSecure& tls, const char* path) {
  String url = String(SERVER_URL) + path;
  bool ok;
  if (url.startsWith("https")) { tls.setInsecure(); ok = http.begin(tls, url); }  // 試作用
  else ok = http.begin(url);
  if (ok) { http.setAuthorization(DEVICE_USER, APP_PASSWORD); http.setTimeout(8000); }
  return ok;
}

long jsonInt(const String& j, const char* key) {
  int i = j.indexOf(String("\"") + key + "\":");
  return i < 0 ? 0 : j.substring(i + strlen(key) + 3).toInt();
}

// "key":"文字列" を取り出す（\" \\ \n \uXXXX に対応した簡易版）
String jsonStr(const String& j, const char* key) {
  int i = j.indexOf(String("\"") + key + "\":\"");
  if (i < 0) return "";
  String out = "";
  for (i += strlen(key) + 4; i < (int)j.length(); i++) {
    char c = j[i];
    if (c == '"') break;
    if (c != '\\') { out += c; continue; }
    char e = j[++i];
    if (e == 'n' || e == 't') out += ' ';
    else if (e == 'u') {
      uint32_t cp = strtoul(j.substring(i + 1, i + 5).c_str(), nullptr, 16); i += 4;
      if (cp < 0x80) out += (char)cp;
      else if (cp < 0x800) { out += (char)(0xC0 | cp >> 6); out += (char)(0x80 | (cp & 0x3F)); }
      else { out += (char)(0xE0 | cp >> 12); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F)); }
    } else out += e;
  }
  return out;
}

void pollState() {
  HTTPClient http; WiFiClientSecure tls;
  if (!beginHttp(http, tls, "/api/device/state")) return;
  int code = http.GET();
  if (code == 200) {
    String j = http.getString();
    bool rec = j.indexOf("\"rec\":true") >= 0;
    if (stKnown && rec != stRec) { setNote(rec ? "記録を始めました" : "記録を止めました"); flash(); }
    stRec = rec; stElapsed = jsonInt(j, "elapsed"); stAt = millis(); stKnown = true;
    stText = jsonStr(j, "text");
  } else if (code == 401) setNote("401：パスワードを確認");
  else setNote("サーバーエラー " + String(code));
  http.end();
}

void sendCommand(const char* cmd) {
  connectWiFi();
  HTTPClient http; WiFiClientSecure tls;
  if (!beginHttp(http, tls, "/api/device/command")) { setNote("送信できません"); return; }
  http.addHeader("Content-Type", "application/json");
  int code = http.POST(String("{\"cmd\":\"") + cmd + "\"}");
  http.end();
  if (code == 200) { setNote(strcmp(cmd, "mark") == 0 ? "★ マークしました" : "記録の開始/停止を送信"); flash(); }
  else setNote("送信エラー " + String(code));
}

// ---------------------------------------------------------------- 入力（glass_test と同じ）
int tapCount = 0;
uint32_t lastTapAt = 0, quietSince = 0;
bool inTap = false;

void readPiezo() {
  int v = analogRead(PIN_PIEZO);
  uint32_t now = millis();
  if (v >= TAP_THRESHOLD) {
    if (!inTap) { inTap = true; tapCount++; lastTapAt = now; Serial.printf("tap %d (%d)\n", tapCount, v); }
    quietSince = now;
  } else if (inTap && now - quietSince > TAP_GAP_MS) inTap = false;
  if (tapCount && !inTap && now - lastTapAt > DOUBLE_TAP_MS) {
    sendCommand(tapCount >= 2 ? "toggle" : "mark");
    tapCount = 0;
  }
}

void readBoot() {
  if (digitalRead(PIN_BOOT) != LOW) return;
  uint32_t t0 = millis();
  while (digitalRead(PIN_BOOT) == LOW) {
    if (millis() - t0 > 3000) { setNote("離すと記録の開始/停止"); draw(); }
    delay(10);
  }
  if (millis() - t0 > 3000) sendCommand("toggle"); else if (millis() - t0 > 30) sendCommand("mark");
}

// ---------------------------------------------------------------- 本体
void setup() {
  Serial.begin(115200);
  pinMode(PIN_BOOT, INPUT_PULLUP);
  analogReadResolution(12);
  analogSetPinAttenuation(PIN_PIEZO, ADC_11db);
  lcd.init();
  spr.setColorDepth(1);
  spr.createSprite(W, H);
  setNote("起動中…");
  draw();
  connectWiFi();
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
  if (millis() - lastDraw > 200) { lastDraw = millis(); draw(); }
  delay(2);
}
