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
記録は Workers KV に保存されます（1ファイル25MBまで）。グラスと画面の短いやり取りは Durable Object（`DeviceHub`）が中継します。

```powershell
npm install
npx wrangler login
npx wrangler secret put APP_PASSWORD        # 画面を開くときのパスワード（必須）
npx wrangler secret put ANTHROPIC_API_KEY   # AIで文書を作る場合
npx wrangler deploy
```
開くとパスワードを聞かれます（ユーザー名は何でもよい）。パスワード類はダッシュボードの「Workers & Pages → kiroku-assistant → 設定 → 変数とシークレット」でも設定できます。

| 設定 | 種類 | 内容 |
|---|---|---|
| `APP_PASSWORD` | シークレット | 共用パスワード |
| `USERS` | シークレット（任意） | スタッフごとのログイン。`名前:パスワード,名前2:パスワード2`。記録に作成者が残り、グラスの中継もスタッフごとに分かれる |
| `ANTHROPIC_API_KEY` | シークレット（任意） | AIで文書を作る場合 |
| `RETENTION_DAYS` | `wrangler.jsonc` の vars | 記録の保存日数。過ぎると自動で消える（0 = 期限なし）。変更後に `npx wrangler deploy` |

テンプレートとAIへの指示は `prompts.json` にあり、PC版とCloudflare版の両方がこれを読みます。

## 起動（PC）

```powershell
C:\Users\User\.sgvenv\Scripts\python.exe -X utf8 server.py
```
ブラウザ（Chrome か Edge）で http://localhost:8000 を開く。

保存期限を付ける場合は `--retention-days 90` のように指定する（起動時と保存時に古い記録を削除）。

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
5. 「📂 過去の記録」から保存した記録を開き直し、追記・文書の作り直しができる（検索・削除もここ）

### 現場で使いやすくする機能
- **🔆 現場モード**：暗い背景に大きな文字とボタンだけの画面。記録状態・経過時間・直近の発言を大きく表示（キー `F`）
- **クイック入力**：テンプレートごとの項目ボタン（介護なら 体温・血圧・SpO2・食事量 など）。押すと値を聞かれ、「体温：36.8」のようにメモに入る
- **キーボード・リモコン**：`Space`/`R` 記録開始・停止、`P`/`↑` 撮影、`M`/`↓` ★マーク。ページめくり用 Bluetooth リモコンで手を使わず操作できる
- **AIへの追加指示**：「家族への説明用にやさしく」など、その回だけの注文を付けられる
- **【要確認】へ移動**：文書の中の【要確認】を順に選択して、確認漏れを防ぐ
- **伏せ字**：「田中さん」「090-…」を〔人物1〕〔電話1〕に置き換えてAIへ送り、できた文書をこの端末上で元に戻す（既定でオン。写真はそのまま送られる。判定は完全ではない）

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

### まず試す：カメラなしの接続テスト（ESP32 開発ボード＋OLED＋圧電センサー）
[firmware/glass_test/glass_test.ino](firmware/glass_test/glass_test.ino)。圧電振動センサーを「叩くスイッチ」として使う（1回トン＝★マーク、2回トントン＝記録開始・停止）。OLED に記録状態と経過時間、叩いた強さのバーを表示する。配線と手順はファイル冒頭のコメントを参照。

### カメラ付き（ESP32-CAM）
試作ファームウェア: [firmware/glass_cam/glass_cam.ino](firmware/glass_cam/glass_cam.ino)（ESP32-CAM 用）
1. `secrets.example.h` を `secrets.h` にコピーし、Wi-Fi・サーバーURL・ログイン名・パスワードを書く
2. Arduino IDE でボード「AI Thinker ESP32-CAM」を選んで書き込む（OLED を使うなら `USE_OLED` を 1 に）
3. 画面で「👓 スマートグラスと連携」をオンにする（同じログイン名で開いた画面とつながる）

| グラスの操作 | 動き | 音 |
|---|---|---|
| ボタンを短く押す | 撮影して画面のタイムラインへ | ピッ（失敗はブーッ） |
| 1秒押す | ★マーク | 1秒で合図 → ピピッ |
| 3秒押す | 記録開始・停止 | 3秒で合図 → ピー |
| ― | 小型パネルに `REC 12:34` / `PHOTO 3  MARK 1` を表示。画面側で記録を始める・止めると音で知らせる | |

### 仕組み
- グラス → `POST /api/device/photo`（JPEG）、`POST /api/device/command`（`{"cmd":"mark"}` / `{"cmd":"toggle"}`）
- 画面 → `POST /api/device/state`（記録状態）→ グラスが `GET /api/device/state` を2秒ごとに読む
- 画面は連携オンのときだけ `GET /api/device/poll` を2秒ごとに呼び、写真とボタン操作を取り込む
- マイク音声は初めのうちは PC/スマホ側で拾う（ESP32-CAM はマイクがない。I2S マイクの追加は後の段階）

## 注意（医療・介護で使う場合）
- AIで作った文書は必ず人が確認する。不確かな箇所には【要確認】が付く
- Chrome/Edge の音声認識は、音声を Google/Microsoft のサーバーで処理する。AI 文書作成では、文字起こしと写真が Anthropic に送信される
- 患者・利用者の個人情報を扱う前に、施設の規程と同意の取り方を確認する

## AI名札（firmware/ai_badge）

胸に付ける名札型の試作です。配線は「カメラなしの接続テスト」と同じ（ESP32＋0.96インチOLED＋圧電センサー）。

- ふだん：役割と名前（`secrets.h` の `BADGE_ROLE` / `BADGE_NAME`。日本語可）と、お知らせを表示
- トントン：記録開始・停止。トン：★マーク
- 記録中：「● 記録中 mm:ss」と、聞き取った最新の発言を日本語で表示
- 文書を作ると「文書ができました・要確認n箇所」と最初の一文を表示

画面側は `/api/device/state` の `text` に表示用の1文を入れて送ります。
ライブラリは LovyanGFX（日本語フォント入り）。ボードは ESP32 Dev Module、Partition Scheme は「Huge APP (3MB No OTA)」。
