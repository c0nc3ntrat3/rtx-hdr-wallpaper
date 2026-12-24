// 在二进制里搜索关键词并打印上下文（ASCII/UTF16）
import fs from "node:fs";

const [file, kw] = process.argv.slice(2);
const buf = fs.readFileSync(file);
const needle = Buffer.from(kw, "latin1");

let hits = 0;
for (let i = 0; i + needle.length < buf.length && hits < 8; i++) {
  if (!buf.subarray(i, i + needle.length).equals(needle)) continue;
  hits++;
  const from = Math.max(0, i - 80);
  const to = Math.min(buf.length, i + 120);
  const slice = buf.subarray(from, to).toString("latin1").replace(/[^\x20-\x7e]/g, ".");
  console.log(`@0x${i.toString(16)}  ...${slice}...`);
}
if (!hits) console.log("no hits");
