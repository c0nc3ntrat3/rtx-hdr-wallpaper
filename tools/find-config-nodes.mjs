// 找到 config.json 里 "user" / "plugins" 的实际位置（WE 的结构不一定是我们以为的那层）
import fs from "node:fs";

const text = fs.readFileSync(process.argv[2], "utf8");
const json = JSON.parse(text);

const paths = [];
function walk(node, trail) {
  if (!node || typeof node !== "object") return;
  for (const [k, v] of Object.entries(node)) {
    const p = trail ? `${trail}.${k}` : k;
    if (k === "user" || k === "plugins") paths.push({ path: p, type: Array.isArray(v) ? "array" : typeof v });
    if (v && typeof v === "object") walk(v, p);
  }
}
walk(json, "");

console.log(JSON.stringify({ bytes: text.length, found: paths }, null, 2));

const userPath = paths.find((p) => p.path.endsWith(".user") || p.path === "user");
if (userPath) {
  const segs = userPath.path.split(".");
  let node = json;
  for (const s of segs) node = node[s];
  console.log("user 子键数量:", Object.keys(node).length);
  if (node.plugins) console.log("plugins:", JSON.stringify(node.plugins));
}
