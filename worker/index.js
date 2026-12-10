// 記録アシスタント — Cloudflare Workers 版
// server.py と同じAPIを提供する。画面は static/ を配信。保存先は Workers KV（RECORDS）。
// 秘密情報（ダッシュボードか wrangler secret put で設定）:
//   APP_PASSWORD      … 共用パスワード（Basic認証。ユーザー名は何でもよい）
//   USERS             … スタッフごとのログイン（任意）。「名前:パスワード,名前2:パスワード2」
//                        設定すると記録に作成者が残り、グラスの中継もスタッフごとに分かれる
//   ANTHROPIC_API_KEY … 未設定なら「簡易まとめ」で動く
// 変数（wrangler.jsonc の vars）:
//   RETENTION_DAYS    … 記録の保存日数。過ぎると自動で消える（0 = 期限なし）
import { DurableObject } from "cloudflare:workers";
import Anthropic from "@anthropic-ai/sdk";
import P from "../prompts.json";

const json = (obj, status = 200) =>
  new Response(JSON.stringify(obj), { status, headers: { "Content-Type": "application/json; charset=utf-8" } });

const now = () =>
  new Date().toLocaleTimeString("ja-JP", { timeZone: "Asia/Tokyo", hour12: false });
const safeId = (s) => (s || "").replace(/[^0-9A-Za-z_-]/g, "").slice(0, 64) || Date.now().toString();

// ---------------------------------------------------------------- 認証
function same(x, y) { // 時間差で推測されにくい比較
  const a = new TextEncoder().encode(x), b = new TextEncoder().encode(y);
  let diff = a.length ^ b.length;
  for (let i = 0; i < Math.max(a.length, b.length); i++) diff |= (a[i] ?? 0) ^ (b[i] ?? 0);
  return diff === 0;
}
// ログインできたら利用者名（共用パスワードなら ""）、できなければ null
function authorize(req, env) {
  const h = req.headers.get("Authorization") || "";
  if (!h.startsWith("Basic ")) return null;
  let decoded = "";
  try { decoded = new TextDecoder().decode(b64ToBytes(h.slice(6))); } catch { return null; }
  const i = decoded.indexOf(":");
  const name = decoded.slice(0, i), pass = decoded.slice(i + 1);
  let user = null;
  for (const pair of (env.USERS || "").split(",")) {
    const j = pair.indexOf(":");
    if (j > 0 && same(pair.slice(0, j).trim(), name) && same(pair.slice(j + 1).trim(), pass)) user = name;
  }
  if (user === null && env.APP_PASSWORD && same(env.APP_PASSWORD, pass)) user = "";
  return user; // パスワードが1つも設定されていなければ誰も入れない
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

function extraBlock(data) { // 利用者が書いた追加指示
  const extra = (data.instructions || "").trim().slice(0, 1000);
  return extra ? `

<extra_instructions>
${extra}
</extra_instructions>` : "";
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
</record>${extraBlock(data)}`,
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
const retentionTtl = (env) => (Number(env.RETENTION_DAYS) > 0 ? Number(env.RETENTION_DAYS) * 86400 : undefined);
async function put(env, key, value, metadata, ttl = retentionTtl(env)) {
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

async function saveSession(data, env, user) {
  if (user) data.author = user;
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
    { title: meta.title || "", template: meta.template || "", date: meta.date || "", items: tl.length,
      author: meta.author || "" });
  if (data.markdown)
    await put(env, `records/${sid}/document.md`, data.markdown);
  return sid;
}

// ---------------------------------------------------------------- グラス中継（Durable Object）
// グラス ⇄ 画面 の短いやり取りを KV ではなくここで受ける（KV は無料枠の書き込み・一覧回数が少ないため）。
// スタッフごと（USERS のログイン名ごと）に1つ。
export class DeviceHub extends DurableObject {
  async pushPhoto(b64, time) {
    const keys = [...(await this.ctx.storage.list({ prefix: "p:" })).keys()];
    if (keys.length >= 20) await this.ctx.storage.delete(keys.slice(0, keys.length - 19)); // 取り込まれない写真はためすぎない
    await this.ctx.storage.put(`p:${Date.now()}`, { time, image: "data:image/jpeg;base64," + b64 });
  }
  async pushCommand(cmd, time) {
    const cmds = (await this.ctx.storage.get("cmds")) || [];
    cmds.push({ cmd, time, ts: Date.now() });
    await this.ctx.storage.put("cmds", cmds.slice(-20));
  }
  async poll() {
    const m = await this.ctx.storage.list({ prefix: "p:" });
    const commands = (await this.ctx.storage.get("cmds")) || [];
    await this.ctx.storage.delete([...m.keys(), "cmds"]);
    return { photos: [...m.values()], commands };
  }
  async setState(st) {
    const cur = (await this.ctx.storage.get("state")) || {};
    for (const k of ["rec", "elapsed", "photos", "marks", "msg", "text"]) if (k in st) cur[k] = st[k];
    await this.ctx.storage.put("state", cur);
  }
  async getState() {
    return (await this.ctx.storage.get("state")) || { rec: false, elapsed: 0, photos: 0, marks: 0, msg: "READY", text: "" };
  }
}

// ---------------------------------------------------------------- ルーティング
export default {
  async fetch(req, env) {
    const user = authorize(req, env);
    if (user === null) return unauthorized();
    const url = new URL(req.url);
    const p = url.pathname;
    const hub = () => env.DEVICE_HUB.get(env.DEVICE_HUB.idFromName(user || "default"));
    try {
      if (req.method === "GET" && p === "/api/status") {
        return json({ ai: !!env.ANTHROPIC_API_KEY, model: P.model, user, retention_days: Number(env.RETENTION_DAYS) || 0,
          templates: Object.fromEntries(Object.entries(P.templates).map(([k, v]) => [k, v.name])) });
      }
      // ---- グラス連携
      if (req.method === "GET" && p === "/api/device/poll") return json(await hub().poll());
      if (req.method === "GET" && p === "/api/device/state") return json(await hub().getState());
      if (req.method === "POST" && p === "/api/device/state") { await hub().setState(await req.json()); return json({ ok: true }); }
      if (req.method === "POST" && p === "/api/device/command") {
        const { cmd } = await req.json();
        if (!["mark", "toggle", "photo"].includes(cmd)) return json({ error: "unknown command" }, 400);
        await hub().pushCommand(cmd, now());
        return json({ ok: true });
      }
      if (req.method === "POST" && p === "/api/device/photo") {
        const buf = await req.arrayBuffer();
        if (buf.byteLength > 1_500_000) return json({ error: "写真が大きすぎます（1.5MBまで）" }, 413);
        await hub().pushPhoto(bytesToB64(buf), now());
        return json({ ok: true });
      }
      // ---- 記録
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
      if (req.method === "DELETE" && rm && !rm[2]) {
        const l = await env.RECORDS.list({ prefix: `records/${rm[1]}/` });
        if (!l.keys.length) return json({ error: "not found" }, 404);
        await Promise.all(l.keys.map((k) => env.RECORDS.delete(k.name)));
        return json({ ok: true });
      }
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
        return json({ id: await saveSession(await req.json(), env, user) });
      }
      if (req.method === "POST" && p === "/api/media") {
        const sid = safeId(url.searchParams.get("id"));
        const name = (url.searchParams.get("name") || "media.webm").replace(/[^0-9A-Za-z_.-]/g, "");
        await put(env, `records/${sid}/${name}`, await req.arrayBuffer());
        return json({ ok: true, file: `${sid}/${name}` });
      }
      if (p.startsWith("/api/")) return json({ error: "not found" }, 404);
      return env.ASSETS.fetch(req);
    } catch (e) {
      return json({ error: `${e.name}: ${e.message}` }, 500);
    }
  },
};
