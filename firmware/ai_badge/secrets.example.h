// このファイルを secrets.h という名前でコピーして書き換える（secrets.h は Git に入れない）
#define WIFI_SSID    "your-wifi"
#define WIFI_PASS    "your-wifi-password"
// PC版: "http://192.168.x.x:8000"   Cloudflare版: "https://kiroku-assistant.<あなた>.workers.dev"
#define SERVER_URL   "http://192.168.1.10:8000"
// Cloudflare版で USERS（スタッフごとのログイン）を使う場合は、その名前とパスワードを書く。
// 共用パスワード（APP_PASSWORD）だけの場合、DEVICE_USER は何でもよい。PC版では両方とも無視される。
#define DEVICE_USER  "glass"
#define APP_PASSWORD "Cloudflare版で設定したパスワード"
// 名札に出す名前と役割（日本語OK）
#define BADGE_NAME   "山田 花子"
#define BADGE_ROLE   "記録アシスタント"
