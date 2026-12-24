// Pictures and measurements of the designs, with a headless Edge or Chrome. No packages needed.
//
//   node capture.mjs <out folder> [design] [name filter]    writes the PNGs
//   node capture.mjs --check [design]                       measures every screen, text size and window size
//
// --check fails on text under 4.5 to 1 against the pixels behind it, text cut off or outside its
// panel, text outside the window, two panels on top of each other, and letters under 11.5 px.
import { spawn } from "node:child_process";
import { existsSync, mkdirSync, mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";

const HERE = dirname(fileURLToPath(import.meta.url));
const DESIGNS = ["enamel-signs", "wood-and-brass", "map-and-notebook"];
const SCREENS = ["normal", "lift", "build", "finance", "problems", "save"];
// The six screens, two of them at 200 % text, two at 1280 x 720, and the button states.
const SHOTS = [
  ...SCREENS.map((s, i) => ({ name: `${i + 1}-${s}`, hash: `screen=${s}` })),
  { name: "7-lift-text-200", hash: "screen=lift&text=200" },
  { name: "8-problems-text-200", hash: "screen=problems&text=200" },
  { name: "9-normal-1280x720", hash: "screen=normal&size=720", size: 720 },
  { name: "10-build-1280x720", hash: "screen=build&size=720&valid=1", size: 720 },
  { name: "11-button-states", hash: "screen=states" },
];
const args = process.argv.slice(2), check = args[0] === "--check";
const only = args[1], filter = args[2] || "";

const browser = ["C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe", "C:/Program Files/Google/Chrome/Application/chrome.exe",
  "/usr/bin/chromium", "/usr/bin/google-chrome"].find(existsSync);
const profile = mkdtempSync(join(tmpdir(), "kestrel-ui-"));
const child = spawn(browser, ["--headless=new", "--disable-gpu", "--hide-scrollbars", "--force-device-scale-factor=1", "--allow-file-access-from-files",
  "--no-first-run", "--remote-debugging-port=0", `--user-data-dir=${profile}`, "about:blank"], { stdio: ["ignore", "ignore", "pipe"], windowsHide: true });
const endpoint = await new Promise((done, fail) => {
  let text = "";
  child.stderr.on("data", (d) => { text += d; const m = text.match(/ws:\/\/\S+/); if (m) done(m[0]); });
  child.on("exit", () => fail(new Error("the browser ended: " + text)));
});
const port = new URL(endpoint).port;
const page = (await (await fetch(`http://127.0.0.1:${port}/json`)).json()).find((t) => t.type === "page");
const socket = new WebSocket(page.webSocketDebuggerUrl);
await new Promise((r) => socket.addEventListener("open", r));
let next = 0;
const waiting = new Map();
socket.addEventListener("message", (m) => {
  const { id, result, error } = JSON.parse(m.data);
  if (waiting.has(id)) { const [ok, bad] = waiting.get(id); waiting.delete(id); error ? bad(new Error(error.message)) : ok(result); }
});
const send = (method, params = {}) => new Promise((ok, bad) => { waiting.set(++next, [ok, bad]); socket.send(JSON.stringify({ id: next, method, params })); });
const run = async (expression) => {
  const r = await send("Runtime.evaluate", { expression, awaitPromise: true, returnByValue: true });
  if (r.exceptionDetails) throw new Error(r.exceptionDetails.exception?.description || r.exceptionDetails.text);
  return r.result.value;
};
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

async function open(design, hash, size = 1080) {
  const [width, height] = size === 720 ? [1280, 720] : [1920, 1080];
  await send("Emulation.setDeviceMetricsOverride", { width, height, deviceScaleFactor: 1, mobile: false });
  await send("Page.navigate", { url: "about:blank" });
  await send("Page.navigate", { url: `${pathToFileURL(join(HERE, design + ".html"))}#${hash}&shot=1` });
  for (let i = 0; i < 100; ++i) {
    await sleep(60);
    if (await run(`document.body?.dataset.ready === "1" && [...document.images].every(i => i.complete)`)) break;
    if (i === 99) throw new Error(`${design} ${hash} did not get ready`);
  }
  await sleep(120);
}
const shot = async () => Buffer.from((await send("Page.captureScreenshot", { format: "png" })).data, "base64");

// Runs in the page: every piece of text with its colour and boxes, and every panel's box.
const COLLECT = `(() => {
  const out = [], seen = new Set();
  const walk = document.createTreeWalker(document.querySelector("#stage"), NodeFilter.SHOW_TEXT);
  const scale = new DOMMatrix(getComputedStyle(document.querySelector("#stage")).transform).a;
  while (walk.nextNode()) {
    const node = walk.currentNode, text = node.textContent.trim(), el = node.parentElement;
    if (!text || el.closest("style,script")) continue;
    const style = getComputedStyle(el), range = document.createRange();
    range.selectNodeContents(node);
    if (style.visibility === "hidden" || +style.opacity === 0) continue;
    const svg = el.closest("svg");
    const matrix = svg && el.getScreenCTM ? el.getScreenCTM() : null;
    let clip = null, hidden = false;
    for (let p = el; p && p.id !== "stage"; p = p.parentElement) {
      const s = getComputedStyle(p);
      if (/auto|scroll|hidden|clip/.test(s.overflowX + s.overflowY)) { const r = p.getBoundingClientRect(); clip = { l: r.left, t: r.top, r: r.right, b: r.bottom, scrolls: /auto|scroll/.test(s.overflowY), long: p.classList.contains("long") }; break; }
    }
    const host = el.closest("[data-f],.panel");
    const h = host?.getBoundingClientRect();
    for (const r of range.getClientRects()) {
      if (r.width < 1) continue;
      const top = document.elementFromPoint(Math.min(innerWidth - 1, Math.max(0, (r.left + r.right) / 2)), Math.min(innerHeight - 1, Math.max(0, (r.top + r.bottom) / 2)));
      if (top?.closest(".dim, .panel") && !top.closest(".dim, .panel").contains(el)) continue;
      out.push({ text: text.slice(0, 40), l: r.left, t: r.top, r: r.right, b: r.bottom, color: svg ? style.fill : style.color,
        px: parseFloat(style.fontSize) * (matrix ? Math.hypot(matrix.a, matrix.b) : scale), clip, host: h && { l: h.left, t: h.top, r: h.right, b: h.bottom, name: host.dataset.f || host.className } });
    }
  }
  const modal = document.querySelector(".dim");
  const boxes = [...document.querySelectorAll("[data-box]")].filter(e => !modal || e.classList.contains("panel")).map(e => { const r = e.getBoundingClientRect(); return { name: e.dataset.box, l: r.left, t: r.top, r: r.right, b: r.bottom }; });
  return { out, boxes };
})()`;
// Runs in the page: the contrast of each text against what is behind its letters. The letters are
// the pixels that differ between a picture with text and one without.
const CONTRAST = (full, bare, items) => `(async () => {
  const pixels = async (png) => {
    const image = new Image(); image.src = "data:image/png;base64," + png; await image.decode();
    const c = document.createElement("canvas"); c.width = image.width; c.height = image.height;
    const g = c.getContext("2d", { willReadFrequently: true }); g.drawImage(image, 0, 0);
    return g;
  };
  const f = await pixels("${full}"), g = await pixels("${bare}"), c = g.canvas;
  const lin = (v) => (v /= 255) <= 0.04045 ? v / 12.92 : ((v + 0.055) / 1.055) ** 2.4;
  const lum = (r, gg, b) => 0.2126 * lin(r) + 0.7152 * lin(gg) + 0.0722 * lin(b);
  return ${JSON.stringify(items)}.map((i) => {
    const m = i.color.match(/[\\d.]+/g).map(Number), text = lum(m[0], m[1], m[2]);
    const x = Math.max(0, Math.floor(i.l)), y = Math.max(0, Math.floor(i.t)), w = Math.min(c.width - x, Math.ceil(i.r - i.l)), h = Math.min(c.height - y, Math.ceil(i.b - i.t));
    if (w < 1 || h < 1) return null;
    const d = g.getImageData(x, y, w, h).data, e = f.getImageData(x, y, w, h).data, all = [];
    for (let p = 0; p < d.length; p += 4) {
      if (Math.abs(d[p] - e[p]) + Math.abs(d[p + 1] - e[p + 1]) + Math.abs(d[p + 2] - e[p + 2]) < 60) continue;
      const l = lum(d[p], d[p + 1], d[p + 2]); all.push((Math.max(l, text) + 0.05) / (Math.min(l, text) + 0.05)); }
    if (!all.length) return 1;
    all.sort((a, b) => a - b);
    return all[Math.floor(all.length * 0.03)];
  });
})()`;

let faults = 0;
try {
  await send("Page.enable");
  for (const design of DESIGNS.filter((d) => !only || only === "all" || d === only)) {
    if (!existsSync(join(HERE, design + ".html"))) continue;
    if (!check) {
      const out = resolve(args[0], design);
      mkdirSync(out, { recursive: true });
      for (const s of SHOTS.filter((s) => s.name.includes(filter))) {
        await open(design, s.hash, s.size);
        writeFileSync(join(out, s.name + ".png"), await shot());
        console.log(join(out, s.name + ".png"));
      }
      continue;
    }
    for (const screen of [...SCREENS, "states"].filter((s) => s.includes(filter))) for (const text of [100, 200]) for (const size of [1080, 720]) {
      const hash = `screen=${screen}&text=${text}&size=${size}`, where = `${design} ${screen} ${text} % ${size}`;
      await open(design, hash, size);
      const { out, boxes } = await run(COLLECT);
      const full = (await shot()).toString("base64");
      await run(`document.head.insertAdjacentHTML("beforeend", "<style id=hide>#stage *{color:transparent!important;-webkit-text-stroke:0!important;text-shadow:none!important}#stage svg text{fill:transparent!important;stroke:none!important}#stage input{caret-color:transparent}</style>")`);
      const bare = (await shot()).toString("base64");
      const [W, H] = size === 720 ? [1280, 720] : [1920, 1080];
      // Text scrolled out of view is reached by scrolling, also a line fading out at the lower edge.
      const fade = 26 * (text / 100);
      const shown = out.filter((i) => !(i.clip?.scrolls && (i.b > i.clip.b + 1 || i.t < i.clip.t - 1 || (i.clip.long && i.b > i.clip.b - fade))));
      const contrast = await run(CONTRAST(full, bare, shown));
      const problems = [];
      shown.forEach((i, k) => {
        const at = `"${i.text}" at ${Math.round(i.l)},${Math.round(i.t)}`;
        if (contrast[k] !== null && contrast[k] < 4.5) problems.push(`contrast ${contrast[k].toFixed(2)}: ${at} ${i.color}`);
        if (i.px < 11.5) problems.push(`${i.px.toFixed(1)} px letters: ${at}`);
        if (i.l < -1 || i.t < -1 || i.r > W + 1 || i.b > H + 1) problems.push(`outside the window: ${at}`);
        if (i.clip && (i.l < i.clip.l - 2 || i.r > i.clip.r + 2 || (!i.clip.scrolls && (i.b > i.clip.b + 3 || i.t < i.clip.t - 3)))) problems.push(`cut off: ${at}`);
        if (i.host && (i.l < i.host.l - 2 || i.r > i.host.r + 2 || i.t < i.host.t - 4 || i.b > i.host.b + 4)) problems.push(`outside its ${i.host.name}: ${at}`);
      });
      boxes.forEach((a, n) => boxes.slice(n + 1).forEach((b) => {
        const x = Math.min(a.r, b.r) - Math.max(a.l, b.l), y = Math.min(a.b, b.b) - Math.max(a.t, b.t);
        if (x > 2 && y > 2) problems.push(`${a.name} and ${b.name} overlap by ${Math.round(x)} x ${Math.round(y)}`);
      }));
      const least = Math.min(...contrast.filter((c) => c !== null));
      faults += problems.length;
      console.log(`${problems.length ? "FAIL" : "ok  "} ${where}: ${shown.length} texts, least contrast ${least.toFixed(2)}, smallest ${Math.min(...shown.map((i) => i.px)).toFixed(1)} px`);
      for (const p of [...new Set(problems)]) console.log("       " + p);
    }
  }
} finally {
  socket.close();
  child.kill();
  await sleep(400);
  try { rmSync(profile, { recursive: true, force: true }); } catch { /* the browser may still hold a file */ }
}
if (faults) console.log(`${faults} faults`);
process.exit(faults ? 1 : 0);
