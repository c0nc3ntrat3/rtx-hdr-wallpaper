// 只读检查 WE config.json 的结构（避免 PowerShell 内联引号把脚本弄坏）
import fs from "node:fs";

const p = process.argv[2];
const text = fs.readFileSync(p, "utf8");
let json = null;
let err = null;
try {
  json = JSON.parse(text);
} catch (e) {
  err = e.message;
}

const info = {
  bytes: text.length,
  jsonOk: !err,
  jsonError: err,
  textHasUser: text.includes('"user"'),
  textHasRtx: text.includes("rtxhdrext"),
};

if (json) {
  const holders = Object.keys(json).filter((k) => !k.startsWith("?"));
  info.holders = holders;
  const h = holders[0];
  info.holderKeys = Object.keys(json[h]);
  info.userKeys = json[h].user ? Object.keys(json[h].user).length : 0;
  info.plugins = json[h].user ? json[h].user.plugins : null;
}

console.log(JSON.stringify(info, null, 2));
