// 粗略逆向 WE 插件 DLL：找 .rdata 里的 vtable，并把每个槽位函数的头几个字节打出来
// 用法: node tools/re-vtable.mjs <dll>
import fs from "node:fs";

const file = process.argv[2];
const buf = fs.readFileSync(file);

const peOff = buf.readUInt32LE(0x3c);
const numSec = buf.readUInt16LE(peOff + 6);
const optSize = buf.readUInt16LE(peOff + 20);
const optOff = peOff + 24;
const magic = buf.readUInt16LE(optOff);
const pe32plus = magic === 0x20b;
const imageBase = pe32plus ? Number(buf.readBigUInt64LE(optOff + 24)) : buf.readUInt32LE(optOff + 28);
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

const r2o = (rva) => {
  for (const s of secs) {
    const span = Math.max(s.vsize, s.rawSize);
    if (rva >= s.va && rva < s.va + span) {
      const delta = rva - s.va;
      if (delta < s.rawSize) return s.rawPtr + delta;
    }
  }
  return -1;
};
const o2r = (off) => {
  for (const s of secs) {
    if (off >= s.rawPtr && off < s.rawPtr + s.rawSize) return s.va + (off - s.rawPtr);
  }
  return -1;
};

const text = secs.find((s) => s.name === ".text");
const rdata = secs.find((s) => s.name === ".rdata") || secs.find((s) => s.name === ".data");
console.log("sections:", secs.map((s) => `${s.name}@${s.va.toString(16)}+${s.rawSize.toString(16)}`).join(" "));

// 在 .rdata/.data 里找最长的“函数指针连续数组”
const candidates = [];
for (const sec of [rdata].filter(Boolean)) {
  const start = sec.rawPtr;
  const end = Math.min(sec.rawPtr + sec.rawSize, buf.length);
  let i = start;
  while (i + 8 <= end) {
    const p = Number(buf.readBigUInt64LE(i));
    const rva = p - imageBase;
    if (rva > 0 && rva >= text.va && rva < text.va + text.vsize) {
      // 开始一段
      const runStart = i;
      const slots = [];
      while (i + 8 <= end) {
        const q = Number(buf.readBigUInt64LE(i));
        const qrva = q - imageBase;
        if (qrva <= 0 || qrva < text.va || qrva >= text.va + text.vsize) break;
        slots.push(qrva);
        i += 8;
      }
      if (slots.length >= 4) candidates.push({ rva: o2r(runStart), count: slots.length, slots });
      continue;
    }
    i += 8;
  }
}

candidates.sort((a, b) => b.count - a.count);
console.log("vtable candidates:", candidates.map((c) => `${c.rva.toString(16)}x${c.count}`).join(" "));

const best = candidates[0];
if (!best) process.exit(0);

console.log(`\n=== vtable @rva ${best.rva.toString(16)}, ${best.count} slots ===`);
best.slots.forEach((rva, idx) => {
  const off = r2o(rva);
  if (off < 0) return console.log(`${idx}: ${rva.toString(16)} <unmapped>`);
  const head = buf.subarray(off, off + 24);
  console.log(`${idx}: ${rva.toString(16)}  ${head.toString("hex").match(/../g).join(" ")}`);
});
