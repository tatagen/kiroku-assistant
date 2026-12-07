"""PC版サーバーのAPIテスト（AIは使わず簡易まとめで確認）。  実行: python -m unittest discover tests"""
import base64
import json
import sys
import tempfile
import threading
import unittest
import urllib.request
from http.server import ThreadingHTTPServer
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
import server  # noqa: E402

# 1x1 の JPEG
JPEG = base64.b64decode(
    "/9j/4AAQSkZJRgABAQEASABIAAD/2wBDAP//////////////////////////////////////////////////////////////////////////////////////wgALCAABAAEBAREA/8QAFBABAAAAAAAAAAAAAAAAAAAAAP/aAAgBAQABPxA="
)


class ServerTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        server.RECORDS = Path(cls.tmp.name)
        server._client = None
        cls.srv = ThreadingHTTPServer(("127.0.0.1", 0), server.Handler)
        cls.base = f"http://127.0.0.1:{cls.srv.server_address[1]}"
        threading.Thread(target=cls.srv.serve_forever, daemon=True).start()

    @classmethod
    def tearDownClass(cls):
        cls.srv.shutdown()
        cls.tmp.cleanup()

    def call(self, path, data=None, raw=None):
        body = raw if raw is not None else (json.dumps(data).encode() if data is not None else None)
        req = urllib.request.Request(self.base + path, body, {"Content-Type": "application/json"})
        with urllib.request.urlopen(req) as r:
            return json.loads(r.read())

    def test_status(self):
        st = self.call("/api/status")
        self.assertFalse(st["ai"])
        self.assertEqual(set(st["templates"]), {"meeting", "care", "phone", "work"})

    def test_local_minutes(self):
        r = self.call("/api/minutes", {"template": "care", "title": "申し送り", "timeline": [
            {"kind": "speech", "time": "09:00:00", "text": "体温37.8度", "speaker": "A"},
            {"kind": "speech", "time": "09:00:05", "text": "昼に再検温お願いします"},
            {"kind": "mark", "time": "09:00:06", "text": "重要"},
        ]})
        md = r["markdown"]
        self.assertIn("申し送り", md)
        self.assertIn("体温37.8度", md.split("## 観察・バイタル関連の発言")[1])
        self.assertIn("昼に再検温", md.split("## ToDo・依頼の候補")[1])

    def test_source_text_has_speaker(self):
        s = server.build_source_text({"timeline": [{"kind": "speech", "time": "1", "text": "x", "speaker": "B"}]})
        self.assertIn("話者B", s)

    def test_save_list_open(self):
        img = "data:image/jpeg;base64," + base64.b64encode(JPEG).decode()
        sid = self.call("/api/save", {"id": "20261207_090000", "title": "テスト", "template": "meeting",
                                      "markdown": "# doc", "timeline": [
                                          {"kind": "photo", "no": 1, "time": "09:00", "image": img}]})["id"]
        self.call(f"/api/media?id={sid}&name=audio_1.webm", raw=b"abc")
        recs = self.call("/api/records")["records"]
        self.assertTrue(any(r["id"] == sid and r["title"] == "テスト" for r in recs))
        rec = self.call(f"/api/records/{sid}")
        self.assertEqual(rec["markdown"], "# doc")
        self.assertEqual(rec["media"], ["audio_1.webm"])
        url = rec["timeline"][0]["url"]
        with urllib.request.urlopen(self.base + url) as r:
            self.assertEqual(r.read(), JPEG)

    def test_path_traversal_blocked(self):
        with self.assertRaises(urllib.error.HTTPError):
            self.call("/api/records/..%2F..%2Fserver.py")

    def test_device_photo_roundtrip(self):
        self.call("/api/device/photo", raw=JPEG)
        photos = self.call("/api/device/poll")["photos"]
        self.assertEqual(len(photos), 1)
        self.assertTrue(photos[0]["image"].startswith("data:image/jpeg;base64,"))
        self.assertEqual(self.call("/api/device/poll")["photos"], [])

    def test_device_commands_and_state(self):
        self.call("/api/device/command", {"cmd": "mark"})
        self.call("/api/device/command", {"cmd": "toggle"})
        with self.assertRaises(urllib.error.HTTPError):
            self.call("/api/device/command", {"cmd": "rm -rf"})
        got = self.call("/api/device/poll")["commands"]
        self.assertEqual([c["cmd"] for c in got], ["mark", "toggle"])
        # 画面は ts（ミリ秒）を見て古い操作を捨てるので、受け付けた時刻が入っていること
        import time
        self.assertTrue(all(abs(c["ts"] / 1000 - time.time()) < 5 for c in got))
        self.call("/api/device/state", {"rec": True, "elapsed": 75, "photos": 2, "marks": 1, "msg": "REC"})
        # グラスは "rec":true を文字列検索するので、空白なしのJSONであること
        with urllib.request.urlopen(self.base + "/api/device/state") as r:
            raw = r.read().decode()
        self.assertIn('"rec":true', raw)
        self.assertIn('"elapsed":75', raw)

    def test_delete_record(self):
        sid = self.call("/api/save", {"id": "20261207_100000", "title": "消す", "timeline": []})["id"]
        req = urllib.request.Request(f"{self.base}/api/records/{sid}", method="DELETE")
        with urllib.request.urlopen(req) as r:
            self.assertTrue(json.loads(r.read())["ok"])
        self.assertFalse(any(r["id"] == sid for r in self.call("/api/records")["records"]))
        with self.assertRaises(urllib.error.HTTPError):
            urllib.request.urlopen(urllib.request.Request(f"{self.base}/api/records/{sid}", method="DELETE"))

    def test_retention_purge(self):
        import os
        import time
        sid = self.call("/api/save", {"id": "20200101_000000", "title": "古い", "timeline": []})["id"]
        old = time.time() - 100 * 86400
        os.utime(server.RECORDS / sid / "record.json", (old, old))
        server.RETENTION_DAYS = 90
        try:
            self.assertEqual(server.purge_expired(), 1)
        finally:
            server.RETENTION_DAYS = 0
        self.assertFalse((server.RECORDS / sid).exists())

    def test_extra_instructions(self):
        self.assertEqual(server.extra_block({}), "")
        self.assertIn("<extra_instructions>\nやさしく\n</extra_instructions>", server.extra_block({"instructions": " やさしく "}))


if __name__ == "__main__":
    unittest.main()
