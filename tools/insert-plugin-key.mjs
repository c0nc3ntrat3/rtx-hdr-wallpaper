// 以文本方式在 WE config.json 的 "plugins" 对象里插入一个插件开关。
// 不做 JSON 重新序列化，避免把 WE 的格式/未知字段洗掉。
// 用法: node tools/insert-plugin-key.mjs <config.json> <pluginKey> [enable|disable]
import fs from "node:fs";

const [cfgPath, key, mode = "enable"] = process.argv.slice(2);
if (!cfgPath || !key) {
  console.error("usage: node tools/insert-plugin-key.mjs <config.json> <pluginKey> [enable|disable]");
  process.exit(2);
}

let text = fs.readFileSync(cfgPath, "utf8");
if (text.includes(`"${key}"`)) {
  console.log(JSON.stringify({ already: true, key }));
  process.exit(0);
}

const idx = text.indexOf('"plugins"');
if (idx < 0) {
  console.error("config 里没有 plugins 节");
  process.exit(1);
}

const brace = text.indexOf("{", idx);
if (brace < 0) {
  console.error("plugins 节结构异常");
  process.exit(1);
}

const enabled = mode !== "disable";
const line = `\n\t\t\t\t\t"${key}" : { "enabled" : ${enabled} },`;
const next = text.slice(0, brace + 1) + line + text.slice(brace + 1);

// 写入前验证仍是合法 JSON
try {
  JSON.parse(next);
} catch (e) {
  console.error("插入后 JSON 非法，已放弃：" + e.message);
  process.exit(1);
}

fs.writeFileSync(cfgPath, next, "utf8");
console.log(JSON.stringify({ inserted: true, key, enabled, bytes: next.length }));
