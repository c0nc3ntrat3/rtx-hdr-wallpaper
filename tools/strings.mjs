// 从 PE 里提取可读字符串（ASCII + UTF-16LE），可以按关键词过滤
import fs from "node:fs";

const file = process.argv[2];
const filter = process.argv[3] ? new RegExp(process.argv[3], "i") : null;
const min = Number(process.argv[4] || 6);
const buf = fs.readFileSync(file);

const ascii = [];
const utf16 = [];

let cur = "";
for (const b of buf) {
  if (b >= 0x20 && b < 0x7f) cur += String.fromCharCode(b);
  else {
    if (cur.length >= min) ascii.push(cur);
    cur = "";
  }
}
if (cur.length >= min) ascii.push(cur);

cur = "";
for (let i = 0; i + 1 < buf.length; i += 2) {
  const lo = buf[i];
  const hi = buf[i + 1];
  if (hi === 0 && lo >= 0x20 && lo < 0x7f) cur += String.fromCharCode(lo);
  else {
    if (cur.length >= min) utf16.push(cur);
    cur = "";
  }
}
if (cur.length >= min) utf16.push(cur);

const all = [...new Set([...ascii.map((s) => "A " + s), ...utf16.map((s) => "W " + s)])];
const out = filter ? all.filter((s) => filter.test(s)) : all;
console.log(out.slice(0, 400).join("\n"));
