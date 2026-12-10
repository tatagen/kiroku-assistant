"""
記録アシスタント（スマートグラス試作 / ソフトウェア版）ローカルサーバー

- ブラウザUI（static/index.html）を配信
- 文字起こし・写真・メモから Claude で議事録／申し送り／電話記録を生成
- 記録を records/ フォルダに保存（PC内にのみ保存。外部には送らない）
- 将来: ESP32 スマートグラスから /api/device/photo に JPEG を送ると記録に取り込める

起動:  python server.py            -> http://localhost:8000
       python server.py --https    -> https://<PCのIP>:8443（スマホから使う場合。cert.pem/key.pem が必要）
"""

import argparse
import base64
import datetime as dt
import json
import os
import re
import shutil
import ssl
import threading
import time
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlparse

BASE = Path(__file__).resolve().parent
STATIC = BASE / "static"
RECORDS = BASE / "records"
RECORDS.mkdir(exist_ok=True)
_PJ = json.loads((BASE / "prompts.json").read_text(encoding="utf-8"))
MODEL = _PJ["model"]
MAX_IMAGES = _PJ["max_images"]


try:
    import anthropic

    _client = anthropic.Anthropic()  # ANTHROPIC_API_KEY または `ant auth login` の認証情報を使用
    if not (_client.api_key or _client.auth_token or (Path.home() / ".config" / "anthropic").exists()):
        print("[info] Claude APIの認証情報がありません（ANTHROPIC_API_KEY 未設定）。簡易まとめモードで動作します。")
        _client = None
except Exception as e:  # SDK未導入・認証なしでもアプリ自体は動く（簡易まとめモード）
    print(f"[info] Claude API は無効です（{e.__class__.__name__}）。簡易まとめモードで動作します。")
    _client = None

# ESP32 スマートグラスとの中継（メモリ上）
#   グラス → 写真・コマンド（mark / toggle）→ 画面がポーリングして取り込む
#   画面   → 記録状態 → グラスがポーリングして小型パネルに表示
_device_photos: list[dict] = []
_device_cmds: list[dict] = []
_device_state: dict = {"rec": False, "elapsed": 0, "photos": 0, "marks": 0, "msg": "READY", "text": ""}
_device_lock = threading.Lock()
RETENTION_DAYS = 0  # 0 = 期限なし（--retention-days で変更）


# ---------------------------------------------------------------- テンプレート（Cloudflare版と共通）
_P = json.loads((BASE / "prompts.json").read_text(encoding="utf-8"))
TEMPLATES = _P["templates"]
SYSTEM_PROMPT = _P["system"]


# ---------------------------------------------------------------- 生成処理
def build_source_text(data: dict) -> str:
    lines = []
    for item in data.get("timeline", []):
        t = item.get("time", "")
        kind = item.get("kind")
        if kind == "speech":
            who = f"（話者{item['speaker']}）" if item.get("speaker") else ""
            lines.append(f"[{t}] 発言{who}: {item.get('text','')}")
        elif kind == "note":
            lines.append(f"[{t}] メモ: {item.get('text','')}")
        elif kind == "mark":
            lines.append(f"[{t}] ★マーク: {item.get('text','重要')}")
        elif kind == "photo":
            cap = item.get("text") or ""
            lines.append(f"[{t}] 写真{item.get('no','')}を撮影 {cap}".rstrip())
        elif kind == "video":
            lines.append(f"[{t}] 動画を記録（{item.get('text','')}）")
    return "\n".join(lines)


def extra_block(data: dict) -> str:
    """利用者が書いた追加指示（例：家族への説明用に平易に）。"""
    extra = (data.get("instructions") or "").strip()[:1000]
    return f"\n\n<extra_instructions>\n{extra}\n</extra_instructions>" if extra else ""


def generate_with_claude(data: dict) -> dict:
    tpl = TEMPLATES.get(data.get("template"), TEMPLATES["meeting"])
    title = data.get("title") or "（無題）"
    source = build_source_text(data)

    content = []
    photos = [i for i in data.get("timeline", []) if i.get("kind") == "photo" and i.get("image")]
    for p in photos[:MAX_IMAGES]:
        m = re.match(r"data:(image/\w+);base64,(.*)", p["image"], re.S)
        if not m:
            continue
        content.append({"type": "text", "text": f"写真{p.get('no','')}（{p.get('time','')} 撮影）"})
        content.append({"type": "image", "source": {"type": "base64", "media_type": m.group(1), "data": m.group(2)}})

    content.append(
        {
            "type": "text",
            "text": f"""次の記録から「{tpl['name']}」を作成してください。
記録日：{data.get('date','')}

<format>
{tpl['format'].format(title=title)}
</format>

<record>
{source or '（文字起こし・メモなし）'}
</record>"""
            + extra_block(data),
        }
    )

    resp = _client.beta.messages.create(
        model=MODEL,
        max_tokens=16000,
        system=SYSTEM_PROMPT,
        output_config={"effort": "medium"},
        betas=["server-side-fallback-2026-07-01"],
        fallbacks="default",  # 安全分類で断られた場合はサーバー側で別モデルに切り替え
        messages=[{"role": "user", "content": content}],
    )
    if resp.stop_reason == "refusal":
        raise RuntimeError("AIが生成を断りました。内容を確認してください。")
    text = "".join(b.text for b in resp.content if b.type == "text").strip()
    if resp.stop_reason == "max_tokens":
        text += "\n\n（※ 長さの上限で途中で切れています）"
    return {"markdown": text, "engine": f"Claude ({resp.model})"}


def generate_local(data: dict) -> dict:
    """APIなしでも使える簡易まとめ（時系列整理＋キーワード抽出）。"""
    tpl = TEMPLATES.get(data.get("template"), TEMPLATES["meeting"])
    title = data.get("title") or "（無題）"
    tl = data.get("timeline", [])
    todo_pat = re.compile(r"(お願い|してください|やる|します|確認|連絡|までに|予定|対応|準備|提出)")
    decide_pat = re.compile(r"(決定|決まり|決め|にする|で行く|でいきます|承認|了解)")
    vital_pat = re.compile(r"(体温|血圧|脈|SpO2|サチュレーション|酸素|服薬|薬|食事|排泄|転倒|痛み|熱)")

    speeches = [i for i in tl if i.get("kind") in ("speech", "note")]
    out = [f"# {tpl['name']}：{title}", f"- 記録日：{data.get('date','')}", "- 作成：簡易まとめモード（AI未接続。内容は必ず確認してください）", ""]
    sec = lambda h, items: out.extend([f"## {h}"] + ([f"- [{i['time']}] {i['text']}" for i in items] or ["- （該当なし）"]) + [""])
    sec("★マークした箇所", [i for i in tl if i.get("kind") == "mark"])
    sec("決定事項の候補", [i for i in speeches if decide_pat.search(i.get("text", ""))])
    sec("ToDo・依頼の候補", [i for i in speeches if todo_pat.search(i.get("text", ""))])
    if data.get("template") == "care":
        sec("観察・バイタル関連の発言", [i for i in speeches if vital_pat.search(i.get("text", ""))])
    out.append("## 時系列記録")
    for i in tl:
        if i.get("kind") == "photo":
            out.append(f"- [{i['time']}] 📷 写真{i.get('no','')} {i.get('text','')}")
        elif i.get("kind") == "mark":
            out.append(f"- [{i['time']}] ★ {i.get('text','')}")
        elif i.get("text"):
            out.append(f"- [{i['time']}] {i['text']}")
    return {"markdown": "\n".join(out), "engine": "簡易まとめ（ローカル）"}


# ---------------------------------------------------------------- 保存
def safe_id(s: str) -> str:
    return re.sub(r"[^0-9A-Za-z_\-]", "", s)[:64] or dt.datetime.now().strftime("%Y%m%d_%H%M%S")


def save_session(data: dict) -> str:
    sid = safe_id(data.get("id", ""))
    d = RECORDS / sid
    d.mkdir(parents=True, exist_ok=True)
    tl = []
    for item in data.get("timeline", []):
        item = dict(item)
        img = item.pop("image", None)
        if img:
            m = re.match(r"data:image/(\w+);base64,(.*)", img, re.S)
            if m:
                fn = f"photo_{item.get('no', len(tl))}.{ 'jpg' if m.group(1)=='jpeg' else m.group(1)}"
                (d / fn).write_bytes(base64.b64decode(m.group(2)))
                item["file"] = fn
        tl.append(item)
    meta = {k: v for k, v in data.items() if k != "timeline"}
    meta["timeline"] = tl
    (d / "record.json").write_text(json.dumps(meta, ensure_ascii=False, indent=2), encoding="utf-8")
    if data.get("markdown"):
        (d / "document.md").write_text(data["markdown"], encoding="utf-8")
    return sid


def purge_expired() -> int:
    """保存期限を過ぎた記録を削除する（RETENTION_DAYS が 0 なら何もしない）。"""
    if RETENTION_DAYS <= 0:
        return 0
    limit = time.time() - RETENTION_DAYS * 86400
    n = 0
    for d in RECORDS.iterdir():
        f = d / "record.json"
        if d.is_dir() and f.is_file() and f.stat().st_mtime < limit:
            shutil.rmtree(d, ignore_errors=True)
            n += 1
    return n


# ---------------------------------------------------------------- HTTP
class Handler(SimpleHTTPRequestHandler):
    def __init__(self, *a, **kw):
        super().__init__(*a, directory=str(STATIC), **kw)

    def log_message(self, fmt, *args):
        if "/api/device/poll" not in str(args[0] if args else ""):
            super().log_message(fmt, *args)

    def _json(self, obj, code=200):
        body = json.dumps(obj, ensure_ascii=False, separators=(",", ":")).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def _body(self) -> bytes:
        return self.rfile.read(int(self.headers.get("Content-Length", 0)))

    def do_GET(self):
        u = urlparse(self.path)
        if u.path == "/api/status":
            return self._json({"ai": _client is not None, "model": MODEL, "user": "", "retention_days": RETENTION_DAYS,
                               "templates": {k: v["name"] for k, v in TEMPLATES.items()}})
        if u.path == "/api/device/poll":
            with _device_lock:
                items, cmds = list(_device_photos), list(_device_cmds)
                _device_photos.clear()
                _device_cmds.clear()
            return self._json({"photos": items, "commands": cmds})
        if u.path == "/api/device/state":  # グラスが読む
            with _device_lock:
                return self._json(dict(_device_state))
        if u.path == "/api/records":  # 保存済み記録の一覧（新しい順）
            out = []
            for d in sorted(RECORDS.iterdir(), reverse=True):
                f = d / "record.json"
                if f.is_file():
                    try:
                        m = json.loads(f.read_text(encoding="utf-8"))
                    except ValueError:
                        continue
                    out.append({"id": d.name, "title": m.get("title", ""), "template": m.get("template", ""),
                                "date": m.get("date", ""), "items": len(m.get("timeline", [])),
                                "author": m.get("author", "")})
            return self._json({"records": out})
        m = re.fullmatch(r"/api/records/([0-9A-Za-z_\-]+)(?:/([0-9A-Za-z_.\-]+))?", u.path)
        if m:
            d = RECORDS / m.group(1)
            if m.group(2):  # 写真・音声などのファイル
                f = d / m.group(2)
                if not f.is_file():
                    return self._json({"error": "not found"}, 404)
                body = f.read_bytes()
                self.send_response(200)
                self.send_header("Content-Type", self.guess_type(str(f)))
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            f = d / "record.json"
            if not f.is_file():
                return self._json({"error": "not found"}, 404)
            rec = json.loads(f.read_text(encoding="utf-8"))
            for it in rec.get("timeline", []):
                if it.get("file"):
                    it["url"] = f"/api/records/{m.group(1)}/{it['file']}"
            rec["media"] = sorted(p.name for p in d.iterdir() if p.suffix in (".webm", ".mp4", ".ogg"))
            return self._json(rec)
        return super().do_GET()

    def do_DELETE(self):
        m = re.fullmatch(r"/api/records/([0-9A-Za-z_\-]+)", urlparse(self.path).path)
        if not m:
            return self._json({"error": "not found"}, 404)
        d = RECORDS / m.group(1)
        if not (d / "record.json").is_file():
            return self._json({"error": "not found"}, 404)
        shutil.rmtree(d)
        return self._json({"ok": True})

    def do_POST(self):
        u = urlparse(self.path)
        try:
            if u.path == "/api/minutes":
                data = json.loads(self._body())
                if _client is not None and not data.get("local"):
                    try:
                        return self._json(generate_with_claude(data))
                    except Exception as e:
                        r = generate_local(data)
                        r["warning"] = f"AI生成に失敗したため簡易まとめを表示しています（{e.__class__.__name__}: {e}）"
                        return self._json(r)
                return self._json(generate_local(data))

            if u.path == "/api/save":
                sid = save_session(json.loads(self._body()))
                purge_expired()
                return self._json({"id": sid})

            if u.path == "/api/media":  # 録音・録画ファイル（バイナリ）
                q = parse_qs(u.query)
                sid = safe_id(q.get("id", [""])[0])
                name = re.sub(r"[^0-9A-Za-z_.\-]", "", q.get("name", ["media.webm"])[0])
                d = RECORDS / sid
                d.mkdir(parents=True, exist_ok=True)
                (d / name).write_bytes(self._body())
                return self._json({"ok": True, "file": f"{sid}/{name}"})

            if u.path == "/api/device/state":  # 画面が記録状態を書く
                st = json.loads(self._body())
                with _device_lock:
                    _device_state.update({k: st[k] for k in ("rec", "elapsed", "photos", "marks", "msg", "text") if k in st})
                return self._json({"ok": True})

            if u.path == "/api/device/command":  # グラスのボタン操作（mark / toggle）
                cmd = json.loads(self._body()).get("cmd")
                if cmd not in ("mark", "toggle", "photo"):
                    return self._json({"error": "unknown command"}, 400)
                with _device_lock:
                    _device_cmds.append({"cmd": cmd, "time": dt.datetime.now().strftime("%H:%M:%S"), "ts": int(time.time() * 1000)})
                return self._json({"ok": True})

            if u.path == "/api/device/photo":  # ESP32 などから JPEG をそのまま POST
                raw = self._body()
                with _device_lock:
                    _device_photos.append({
                        "time": dt.datetime.now().strftime("%H:%M:%S"),
                        "image": "data:image/jpeg;base64," + base64.b64encode(raw).decode(),
                    })
                return self._json({"ok": True})
        except Exception as e:
            return self._json({"error": f"{e.__class__.__name__}: {e}"}, 500)
        self._json({"error": "not found"}, 404)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=None)
    ap.add_argument("--https", action="store_true", help="cert.pem / key.pem を使って HTTPS で起動（スマホ用）")
    ap.add_argument("--retention-days", type=int, default=0, help="この日数を過ぎた記録を自動削除（0=削除しない）")
    a = ap.parse_args()
    global RETENTION_DAYS
    RETENTION_DAYS = a.retention_days
    if purge_expired():
        print(f"保存期限（{RETENTION_DAYS}日）を過ぎた記録を削除しました")
    port = a.port or (8443 if a.https else 8000)
    srv = ThreadingHTTPServer(("0.0.0.0", port), Handler)
    scheme = "http"
    if a.https:
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.load_cert_chain(BASE / "cert.pem", BASE / "key.pem")
        srv.socket = ctx.wrap_socket(srv.socket, server_side=True)
        scheme = "https"
    print(f"記録アシスタント起動: {scheme}://localhost:{port}  (AI: {'有効 ' + MODEL if _client else '無効・簡易まとめ'})")
    print(f"記録の保存先: {RECORDS}")
    srv.serve_forever()


if __name__ == "__main__":
    main()
