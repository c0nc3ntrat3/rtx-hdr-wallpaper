// 用 Edge/Chrome 的 DevTools 协议截图（--screenshot 在部分 Edge 版本不生效）
// 用法: node tools/shot.mjs <url> <out.png> [width] [height] [dpr] [waitMs]
import { spawn } from "node:child_process";
import fs from "node:fs";
import path from "node:path";
import os from "node:os";

const [url, out, w = "332", h = "752", dpr = "2", wait = "2500", expr = ""] = process.argv.slice(2);
if (!url || !out) {
  console.error("usage: node tools/shot.mjs <url> <out.png> [w] [h] [dpr] [waitMs]");
  process.exit(2);
}

const CANDIDATES = [
  "C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe",
  "C:/Program Files/Microsoft/Edge/Application/msedge.exe",
  "C:/Program Files/Google/Chrome/Application/chrome.exe",
];
const exe = CANDIDATES.find((p) => fs.existsSync(p));
if (!exe) {
  console.error("未找到 Edge/Chrome");
  process.exit(2);
}

const PORT = 9333;
const profile = path.join(os.tmpdir(), "hdrshot-profile");
fs.mkdirSync(profile, { recursive: true });

const child = spawn(
  exe,
  [
    "--headless=new",
    `--remote-debugging-port=${PORT}`,
    `--user-data-dir=${profile}`,
    "--no-first-run",
    "--no-default-browser-check",
    "--hide-scrollbars",
    "--enable-unsafe-swiftshader",
    "--use-angle=swiftshader",
    "--force-device-scale-factor=1",
    "about:blank",
  ],
  { stdio: "ignore", detached: false }
);

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

async function getWs() {
  for (let i = 0; i < 40; i++) {
    try {
      const res = await fetch(`http://127.0.0.1:${PORT}/json/list`);
      const list = await res.json();
      const page = list.find((t) => t.type === "page");
      if (page && page.webSocketDebuggerUrl) return page.webSocketDebuggerUrl;
    } catch {
      /* retry */
    }
    await sleep(250);
  }
  throw new Error("DevTools 未就绪");
}

function rpc(ws) {
  let id = 0;
  const pending = new Map();
  ws.addEventListener("message", (ev) => {
    const msg = JSON.parse(ev.data);
    if (msg.id && pending.has(msg.id)) {
      const { resolve, reject } = pending.get(msg.id);
      pending.delete(msg.id);
      msg.error ? reject(new Error(JSON.stringify(msg.error))) : resolve(msg.result);
    }
  });
  return (method, params = {}) =>
    new Promise((resolve, reject) => {
      const mid = ++id;
      pending.set(mid, { resolve, reject });
      ws.send(JSON.stringify({ id: mid, method, params }));
    });
}

try {
  const wsUrl = await getWs();
  const ws = new WebSocket(wsUrl);
  await new Promise((res, rej) => {
    ws.addEventListener("open", res, { once: true });
    ws.addEventListener("error", rej, { once: true });
  });
  const send = rpc(ws);

  await send("Page.enable");
  await send("Runtime.enable");
  const logs = [];
  ws.addEventListener("message", (ev) => {
    const m = JSON.parse(ev.data);
    if (m.method === "Runtime.consoleAPICalled") {
      logs.push("console." + m.params.type + ": " + m.params.args.map((a) => a.value ?? a.description).join(" "));
    }
    if (m.method === "Runtime.exceptionThrown") {
      logs.push("exception: " + (m.params.exceptionDetails.exception?.description || m.params.exceptionDetails.text));
    }
  });
  await send("Emulation.setDeviceMetricsOverride", {
    width: Number(w),
    height: Number(h),
    deviceScaleFactor: Number(dpr),
    mobile: false,
  });
  await send("Page.navigate", { url });
  await sleep(Number(wait));

  const info = await send("Runtime.evaluate", {
    expression: `JSON.stringify({ready:document.body.className, title:document.title, hasPanel:!!document.querySelector('#panel'), cfg: window.__HDR_WALLPAPER__ ? window.__HDR_WALLPAPER__.config : null})`,
    returnByValue: true,
  });

  const shot = await send("Page.captureScreenshot", { format: "png", captureBeyondViewport: false });
  fs.mkdirSync(path.dirname(path.resolve(out)), { recursive: true });
  fs.writeFileSync(out, Buffer.from(shot.data, "base64"));
  console.log("saved", out);
  console.log("page", info.result.value);

  if (expr) {
    const r = await send("Runtime.evaluate", { expression: expr, awaitPromise: true, returnByValue: true });
    console.log("eval", JSON.stringify(r.result?.value ?? r.result));
  }
  if (logs.length) console.log("logs", logs.slice(0, 20).join("\n"));
  ws.close();
} finally {
  child.kill();
}
