// 在 PE 里定位字符串的 VA，再扫描 .text 中引用它的 RIP 相对指令
// 用法: node tools/find-xref.mjs <dll> <关键字>
import fs from "node:fs";

const [file, kw] = process.argv.slice(2);
const buf = fs.readFileSync(file);
const pe = buf.readUInt32LE(0x3c);
const numSec = buf.readUInt16LE(pe + 6);
const optSize = buf.readUInt16LE(pe + 20);
const opt = pe + 24;
const plus = buf.readUInt16LE(opt) === 0x20b;
const imageBase = plus ? Number(buf.readBigUInt64LE(opt + 24)) : buf.readUInt32LE(opt + 28);
const secOff = opt + optSize;
const secs = [];
for (let i = 0; i < numSec; i++) {
  const o = secOff + i * 40;
  secs.push({
    name: buf.toString("latin1", o, o + 8).replace(/\0/g, ""),
    vs: buf.readUInt32LE(o + 8),
    va: buf.readUInt32LE(o + 12),
    rs: buf.readUInt32LE(o + 16),
    raw: buf.readUInt32LE(o + 20),
  });
}
const o2r = (off) => { for (const s of secs) if (off >= s.raw && off < s.raw + s.rs) return s.va + (off - s.raw); return -1; };
const r2o = (rva) => { for (const s of secs) if (rva >= s.va && rva < s.va + Math.max(s.rs, s.vs)) return s.raw + (rva - s.va); return -1; };

// 找字符串
const needle = Buffer.from(kw, "latin1");
const strs = [];
for (let i = 0; i + needle.length < buf.length; i++) {
  if (buf.subarray(i, i + needle.length).equals(needle)) {
    const rva = o2r(i);
    if (rva > 0) strs.push({ off: i, rva, va: imageBase + rva });
  }
}
console.log("strings found:", strs.length);
for (const s of strs.slice(0, 4)) console.log(`  ${kw} @rva 0x${s.rva.toString(16)} va 0x${s.va.toString(16)}`);

// 扫描 text 中的 RIP 相对引用
const text = secs.find((s) => s.name === ".text");
const hits = [];
for (let o = text.raw; o < text.raw + text.rs - 7; o++) {
  const op = buf[o];
  // lea r64,[rip+disp32] = 48/4C 8D xx ; mov r64,[rip+..] = 48/4C 8B xx
  if ((op === 0x48 || op === 0x4c) && (buf[o + 1] === 0x8d || buf[o + 1] === 0x8b)) {
    const modrm = buf[o + 2];
    if ((modrm & 0xc7) !== 0x05) continue; // rip-relative
    const disp = buf.readInt32LE(o + 3);
    const insnRva = o2r(o);
    if (insnRva < 0) continue;
    const target = imageBase + insnRva + 7 + disp;
    if (strs.some((s) => s.va === target)) {
      hits.push({ rva: insnRva, kind: buf[o + 1] === 0x8d ? "lea" : "mov", target });
    }
  }
}
console.log("xrefs in .text:", hits.length);
for (const h of hits.slice(0, 20)) console.log(`  va 0x${(imageBase + h.rva).toString(16)} ${h.kind} -> "${kw}"`);
