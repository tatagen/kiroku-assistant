// 記録アシスタント — Cloudflare Workers 版
// server.py と同じAPIを提供する。画面は static/ を配信。保存先は Workers KV（RECORDS）。
// 秘密情報（wrangler secret put で設定）:
//   APP_PASSWORD      … 画面・API・グラスから使うパスワード（Basic認証。ユーザー名は何でもよい）
//   ANTHROPIC_API_KEY … 未設定なら「簡易まとめ」で動く
import Anthropic from "@anthropic-ai/sdk";
import P from "../prompts.json";

const json = (obj, status = 200) =>
  new Response(JSON.stringify(obj), { status, headers: { "Content-Type": "application/json; charset=utf-8" } });

const now = () =>
  new Date().toLocaleTimeString("ja-JP", { timeZone: "Asia/Tokyo", hour12: false });
const safeId = (s) => (s || "").replace(/[^0-9A-Za-z_-]/g, "").slice(0, 64) || Date.now().toString();

// ---------------------------------------------------------------- 認証
function authorized(req, env) {
  if (!env.APP_PASSWORD) return false; // パスワード未設定のまま公開しない
  const h = req.headers.get("Authorization") || "";
  if (!h.startsWith("Basic ")) return false;
  let decoded = "";
  try { decoded = atob(h.slice(6)); } catch { return false; }
  const pass = decoded.slice(decoded.indexOf(":") + 1);
  const a = new TextEncoder().encode(pass), b = new TextEncoder().encode(env.APP_PASSWORD);
  if (a.length !== b.length) return false;
  let diff = 0;
  for (let i = 0; i < a.length; i++) diff |= a[i] ^ b[i];
  return diff === 0;
}
const unauthorized = () =>
  new Response("パスワードが必要です", { status: 401, headers: { "WWW-Authenticate": 'Basic realm="kiroku", charset="UTF-8"' } });

// ---------------------------------------------------------------- 生成
function sourceText(data) {
  return (data.timeline || []).map((i) => {
    const t = i.time || "";
    switch (i.kind) {
      case "speech": return `[${t}] 発言${i.speaker ? `（話者${i.speaker}）` : ""}: ${i.text || ""}`;
      case "note": return `[${t}] メモ: ${i.text || ""}`;
      case "mark": return `[${t}] ★マーク: ${i.text || "重要"}`;
      case "photo": return `[${t}] 写真${i.no ?? ""}を撮影 ${i.text || ""}`.trimEnd();
      case "video": return `[${t}] 動画を記録（${i.text || ""}）`;
      default: return "";
    }
  }).filter(Boolean).join("\n");
}

async function generateWithClaude(data, env) {
  const tpl = P.templates[data.template] || P.templates.meeting;
  const title = data.title || "（無題）";
  const content = [];
  const photos = (data.timeline || []).filter((i) => i.kind === "photo" && i.image).slice(0, P.max_images);
  for (const p of photos) {
    const m = /^data:(image\/\w+);base64,(.*)$/s.exec(p.image);
    if (!m) continue;
    content.push({ type: "text", text: `写真${p.no ?? ""}（${p.time || ""} 撮影）` });
    content.push({ type: "image", source: { type: "base64", media_type: m[1], data: m[2] } });
  }
  content.push({
    type: "text",
    text: `次の記録から「${tpl.name}」を作成してください。
記録日：${data.date || ""}

<format>
${tpl.format.replaceAll("{title}", title)}
</format>

<record>
${sourceText(data) || "（文字起こし・メモなし）"}
</record>`,
  });

  const client = new Anthropic({ apiKey: env.ANTHROPIC_API_KEY });
  const resp = await client.beta.messages.create({
    model: P.model,
    max_tokens: 16000,
    system: P.system,
    output_config: { effort: "medium" },
    betas: ["server-side-fallback-2026-07-01"],
    fallbacks: "default", // 安全分類で断られた場合はサーバー側で別モデルに切り替え
    messages: [{ role: "user", content }],
  });
  if (resp.stop_reason === "refusal") throw new Error("AIが生成を断りました。内容を確認してください。");
  let text = resp.content.filter((b) => b.type === "text").map((b) => b.text).join("").trim();
  if (resp.stop_reason === "max_tokens") text += "\n\n（※ 長さの上限で途中で切れています）";
  return { markdown: text, engine: `Claude (${resp.model})` };
}

function generateLocal(data) {
  const tpl = P.templates[data.template] || P.templates.meeting;
  const tl = data.timeline || [];
  const todo = /(お願い|してください|やる|します|確認|連絡|までに|予定|対応|準備|提出)/;
  const decide = /(決定|決まり|決め|にする|で行く|でいきます|承認|了解)/;
  const vital = /(体温|血圧|脈|SpO2|サチュレーション|酸素|服薬|薬|食事|排泄|転倒|痛み|熱)/;
  const speeches = tl.filter((i) => i.kind === "speech" || i.kind === "note");
  const out = [`# ${tpl.name}：${data.title || "（無題）"}`, `- 記録日：${data.date || ""}`,
    "- 作成：簡易まとめモード（AI未接続。内容は必ず確認してください）", ""];
  const sec = (h, items) => out.push(`## ${h}`, ...(items.length ? items.map((i) => `- [${i.time}] ${i.text}`) : ["- （該当なし）"]), "");
  sec("★マークした箇所", tl.filter((i) => i.kind === "mark"));
  sec("決定事項の候補", speeches.filter((i) => decide.test(i.text || "")));
  sec("ToDo・依頼の候補", speeches.filter((i) => todo.test(i.text || "")));
  if (data.template === "care") sec("観察・バイタル関連の発言", speeches.filter((i) => vital.test(i.text || "")));
  out.push("## 時系列記録");
  for (const i of tl) {
    if (i.kind === "photo") out.push(`- [${i.time}] 📷 写真${i.no ?? ""} ${i.text || ""}`);
    else if (i.kind === "mark") out.push(`- [${i.time}] ★ ${i.text || ""}`);
    else if (i.text) out.push(`- [${i.time}] ${i.text}`);
  }
  return { markdown: out.join("\n"), engine: "簡易まとめ（ローカル）" };
}

// ---------------------------------------------------------------- 保存（Workers KV）
const MIME = { jpg: "image/jpeg", jpeg: "image/jpeg", png: "image/png", webp: "image/webp", webm: "video/webm",
  mp4: "video/mp4", ogg: "audio/ogg", json: "application/json; charset=utf-8", md: "text/markdown; charset=utf-8" };
const KV_MAX = 25 * 1024 * 1024; // KV の1件あたり上限
async function put(env, key, value, metadata, ttl) {
  const size = typeof value === "string" ? new TextEncoder().encode(value).length : value.byteLength;
  if (size > KV_MAX) throw new Error(`ファイルが大きすぎます（${Math.round(size / 1048576)}MB）。25MB以下にしてください（長い録画は分けてください）`);
  await env.RECORDS.put(key, value, { ...(metadata && { metadata }), ...(ttl && { expirationTtl: ttl }) });
}
function b64ToBytes(b64) {
  const bin = atob(b64);
  const u = new Uint8Array(bin.length);
  for (let i = 0; i < bin.length; i++) u[i] = bin.charCodeAt(i);
  return u;
}
function bytesToB64(buf) {
  const u = new Uint8Array(buf);
  let s = "";
  for (let i = 0; i < u.length; i += 0x8000) s += String.fromCharCode(...u.subarray(i, i + 0x8000));
  return btoa(s);
}

async function saveSession(data, env) {
  const sid = safeId(data.id);
  const tl = [];
  for (const raw of data.timeline || []) {
    const { image, ...item } = raw;
    const m = image && /^data:image\/(\w+);base64,(.*)$/s.exec(image);
    if (m) {
      const fn = `photo_${item.no ?? tl.length}.${m[1] === "jpeg" ? "jpg" : m[1]}`;
      await put(env, `records/${sid}/${fn}`, b64ToBytes(m[2]));
      item.file = fn;
    }
    tl.push(item);
  }
  const { timeline, ...meta } = data;
  await put(env, `records/${sid}/record.json`, JSON.stringify({ ...meta, timeline: tl }, null, 2),
    { title: meta.title || "", template: meta.template || "", date: meta.date || "", items: tl.length });
  if (data.markdown)
    await put(env, `records/${sid}/document.md`, data.markdown);
  return sid;
}

// ---------------------------------------------------------------- ルーティング
export default {
  async fetch(req, env) {
    if (!authorized(req, env)) return unauthorized();
    const url = new URL(req.url);
    const p = url.pathname;
    try {
      if (req.method === "GET" && p === "/api/status") {
        return json({ ai: !!env.ANTHROPIC_API_KEY, model: P.model,
          templates: Object.fromEntries(Object.entries(P.templates).map(([k, v]) => [k, v.name])) });
      }
      if (req.method === "GET" && p === "/api/device/poll") {
        const list = await env.RECORDS.list({ prefix: "device/" });
        const photos = [];
        for (const k of list.keys) {
          const buf = await env.RECORDS.get(k.name, "arrayBuffer");
          if (buf) photos.push({ time: k.metadata?.time || "", image: "data:image/jpeg;base64," + bytesToB64(buf) });
          await env.RECORDS.delete(k.name);
        }
        return json({ photos });
      }
      if (req.method === "GET" && p === "/api/records") {
        const records = [];
        let cursor;
        do {
          const l = await env.RECORDS.list({ prefix: "records/", cursor });
          for (const k of l.keys)
            if (k.name.endsWith("/record.json")) records.push({ id: k.name.split("/")[1], ...(k.metadata || {}) });
          cursor = l.list_complete ? null : l.cursor;
        } while (cursor);
        records.sort((a, b) => (a.id < b.id ? 1 : -1));
        return json({ records });
      }
      const rm = /^\/api\/records\/([0-9A-Za-z_-]+)(?:\/([0-9A-Za-z_.-]+))?$/.exec(p);
      if (req.method === "GET" && rm) {
        if (rm[2]) {
          const buf = await env.RECORDS.get(`records/${rm[1]}/${rm[2]}`, "arrayBuffer");
          if (!buf) return json({ error: "not found" }, 404);
          return new Response(buf, { headers: { "Content-Type": MIME[rm[2].split(".").pop()] || "application/octet-stream" } });
        }
        const rec = await env.RECORDS.get(`records/${rm[1]}/record.json`, "json");
        if (!rec) return json({ error: "not found" }, 404);
        for (const it of rec.timeline || []) if (it.file) it.url = `/api/records/${rm[1]}/${it.file}`;
        const l = await env.RECORDS.list({ prefix: `records/${rm[1]}/` });
        rec.media = l.keys.map((k) => k.name.split("/").pop()).filter((n) => /\.(webm|mp4|ogg)$/.test(n));
        return json(rec);
      }
      if (req.method === "POST" && p === "/api/minutes") {
        const data = await req.json();
        if (env.ANTHROPIC_API_KEY && !data.local) {
          try { return json(await generateWithClaude(data, env)); }
          catch (e) {
            return json({ ...generateLocal(data), warning: `AI生成に失敗したため簡易まとめを表示しています（${e.name}: ${e.message}）` });
          }
        }
        return json(generateLocal(data));
      }
      if (req.method === "POST" && p === "/api/save") {
        return json({ id: await saveSession(await req.json(), env) });
      }
      if (req.method === "POST" && p === "/api/media") {
        const sid = safeId(url.searchParams.get("id"));
        const name = (url.searchParams.get("name") || "media.webm").replace(/[^0-9A-Za-z_.-]/g, "");
        await put(env, `records/${sid}/${name}`, await req.arrayBuffer());
        return json({ ok: true, file: `${sid}/${name}` });
      }
      if (req.method === "POST" && p === "/api/device/photo") {
        await put(env, `device/${Date.now()}.jpg`, await req.arrayBuffer(), { time: now() }, 3600);
        return json({ ok: true });
      }
      if (p.startsWith("/api/")) return json({ error: "not found" }, 404);
      return env.ASSETS.fetch(req);
    } catch (e) {
      return json({ error: `${e.name}: ${e.message}` }, 500);
    }
  },
};
