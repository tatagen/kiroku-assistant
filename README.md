# 記録アシスタント（スマートグラス試作・ソフトウェア版）

> 公開リポジトリです。APIキー・パスワード・記録データはコミットしないでください（`.gitignore` 済み）。

カメラ・マイク・スピーカーで現場を記録し、議事録／申し送り／電話記録／作業記録を作るアプリ。
PCやスマホのブラウザで動作を確認したあと、ESP32 スマートグラスを入力デバイスとしてつなぐ。

## 構成

```
[ブラウザ (PC/スマホ)]  カメラ・マイク・スピーカー・画面
   │  音声認識 (Web Speech API, ja-JP) → タイムライン
   │  撮影 / 録画 / 録音 / ★マーク / 手入力メモ
   ▼
[server.py (PC)]  records/ に保存、Claude API で文書を作成
   ▲
[ESP32 グラス (今後)]  JPEG を POST /api/device/photo → 画面のタイムラインに入る
```

## Cloudflare 版（スマホからそのまま使える）
`worker/index.js` が `server.py` と同じAPIを Cloudflare Workers で提供します。https で公開されるので、スマホのカメラもそのまま使えます。
記録は Workers KV（`kiroku-records`）に保存されます（1ファイル25MBまで）。

```powershell
npm install
npx wrangler login
npx wrangler secret put APP_PASSWORD        # 画面を開くときのパスワード（必須）
npx wrangler secret put ANTHROPIC_API_KEY   # AIで文書を作る場合
npx wrangler deploy
```
開くとパスワードを聞かれます（ユーザー名は何でもよい）。ESP32 からは Basic 認証ヘッダーを付けて `POST /api/device/photo` へ送ります。

テンプレートとAIへの指示は `prompts.json` にあり、PC版とCloudflare版の両方がこれを読みます。

## 起動（PC）

```powershell
C:\Users\User\.sgvenv\Scripts\python.exe -X utf8 server.py
```
ブラウザ（Chrome か Edge）で http://localhost:8000 を開く。

### AIで文書を作る場合
APIキーを設定してから起動する（設定しない場合は「簡易まとめ」モードで動く）。
```powershell
$env:ANTHROPIC_API_KEY = "（Claude Console で作ったキー）"
```

## 使い方
1. 「カメラ起動」でカメラとマイクを許可する
2. 件名とテンプレートを選び、「● 記録開始」を押す → 話した内容がタイムラインに入る
   - 会議などでは「話者」をA〜Dに切り替えると、発言者を区別して記録できる
3. 手を使わない操作（音声コマンド。10文字以内の短い発話）
   - 「写真」「撮影」→ 撮影 ／「マーク」「重要」→ ★マーク
   - 「記録終了」「ストップ」→ 記録停止 ／「まとめて」「議事録作って」→ 文書作成
4. 「📝 文書を作成」→ 内容を確認・修正 →「💾 記録を保存」
5. 「📂 過去の記録」から保存した記録を開き直し、追記・文書の作り直しができる

### 現場向けの安全策
- 記録中の内容はブラウザに自動保存。再読み込みや電池切れのあとに開くと復元を確認する
- 記録中は画面が消えない（Wake Lock）
- 読み上げ中は音声認識を止め、自分の案内音声を記録しない
- 記録停止時に話し途中の内容も取りこぼさない

## テスト
```powershell
C:\Users\User\.sgvenv\Scripts\python.exe -X utf8 -m unittest discover tests
```

## スマホで使う場合
スマホのブラウザは、https でないとカメラが使えない。
1. Git Bash で自己署名証明書を作る
   `openssl req -x509 -newkey rsa:2048 -nodes -keyout key.pem -out cert.pem -days 365 -subj "/CN=kiroku"`
2. `python server.py --https` → スマホで `https://<PCのIPアドレス>:8443`（警告が出たら続行）

## ESP32 グラスの接続
試作ファームウェア: [firmware/glass_cam/glass_cam.ino](firmware/glass_cam/glass_cam.ino)（ESP32-CAM 用）
1. `secrets.example.h` を `secrets.h` にコピーし、Wi-Fi・サーバーURL・パスワードを書く
2. Arduino IDE でボード「AI Thinker ESP32-CAM」を選んで書き込む
3. ボタンで撮影 → 記録アシスタントの画面に「グラスから」の写真が入る。ピエゾで成功／失敗を知らせる

### 仕組み
- ESP32-CAM 等で撮った JPEG を `POST http://<PC>:8000/api/device/photo`（本文は JPEG そのまま）
- ボタン → 撮影、ピエゾ → 撮影完了・記録開始の通知音、小型パネル → 記録中表示
- マイク音声は初めのうちは PC/スマホ側で拾う（ESP32 で音声をストリームするのは後の段階）

## 注意（医療・介護で使う場合）
- AIで作った文書は必ず人が確認する。不確かな箇所には【要確認】が付く
- Chrome/Edge の音声認識は、音声を Google/Microsoft のサーバーで処理する。AI 文書作成では、文字起こしと写真が Anthropic に送信される
- 患者・利用者の個人情報を扱う前に、施設の規程と同意の取り方を確認する
