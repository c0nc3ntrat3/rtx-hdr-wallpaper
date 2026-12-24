// 从 PE 里按 RVA 取字节并打印（配合手工反汇编判断崩溃指令）
// 用法: node tools/pe-bytes.mjs <exe|dll> <rva-hex> [字节数]
import fs from "node:fs";

const [file, rvaHex, nStr] = process.argv.slice(2);
const rva = parseInt(rvaHex.replace(/^0x/, ""), 16);
const n = Number(nStr || 64);

const buf = fs.readFileSync(file);
const peOff = buf.readUInt32LE(0x3c);
const numSec = buf.readUInt16LE(peOff + 6);
const optSize = buf.readUInt16LE(peOff + 20);
const optOff = peOff + 24;
const secOff = optOff + optSize;

const secs = [];
for (let i = 0; i < numSec; i++) {
  const o = secOff + i * 40;
  secs.push({
    name: buf.toString("latin1", o, o + 8).replace(/\0/g, ""),
    vsize: buf.readUInt32LE(o + 8),
    va: buf.readUInt32LE(o + 12),
    rawSize: buf.readUInt32LE(o + 16),
    rawPtr: buf.readUInt32LE(o + 20),
  });
}

const sec = secs.find((s) => rva >= s.va && rva < s.va + Math.max(s.vsize, s.rawSize));
if (!sec) {
  console.error("RVA 不在任何节里");
  process.exit(1);
}
const off = sec.rawPtr + (rva - sec.va);
const data = buf.subarray(off, off + n);

console.log(`${sec.name} @rva 0x${rva.toString(16)} -> file 0x${off.toString(16)}`);
console.log(data.toString("hex").match(/../g).join(" "));

// 简单的“可疑指令”提示
const hex = data.toString("hex");
const patterns = [
  { re: /488b4118/, hint: "mov rax,[rcx+18h]" },
  { re: /488b4908/, hint: "mov rcx,[rcx+8]" },
  { re: /ff5018/, hint: "call qword [rax+18h]" },
  { re: /ff10/, hint: "call qword [rax]" },
  { re: /488b00/, hint: "mov rax,[rax]" },
  { re: /8b4118/, hint: "mov eax,[rcx+18h]" },
];
for (const p of patterns) {
  const idx = hex.indexOf(p.re.source ? p.re.source : "");
  if (idx >= 0) console.log(`  hit: ${p.hint}`);
}
