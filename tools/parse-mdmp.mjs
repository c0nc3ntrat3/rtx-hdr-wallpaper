// 解析 Windows minidump：定位异常地址、寄存器、以及栈上指向我们插件的返回地址
// 用法: node tools/parse-mdmp.mjs <file.mdmp> [模块名过滤]
import fs from "node:fs";

const file = process.argv[2];
const buf = fs.readFileSync(file);

const SIG = 0x504d444d; // 'MDMP'
if (buf.readUInt32LE(0) !== SIG) {
  console.error("不是 minidump");
  process.exit(1);
}

const numStreams = buf.readUInt32LE(8);
const dirRva = buf.readUInt32LE(12);

const streams = {};
for (let i = 0; i < numStreams; i++) {
  const o = dirRva + i * 12;
  const type = buf.readUInt32LE(o);
  const size = buf.readUInt32LE(o + 4);
  const rva = buf.readUInt32LE(o + 8);
  streams[type] = { size, rva };
}

const MODULE_LIST = 4;
const THREAD_LIST = 3;
const EXCEPTION = 6;
const MEMORY_LIST = 5;
const MEMORY64_LIST = 9;

// ---- modules
const mods = [];
if (streams[MODULE_LIST]) {
  const rva = streams[MODULE_LIST].rva;
  const count = buf.readUInt32LE(rva);
  for (let i = 0; i < count; i++) {
    const o = rva + 4 + i * 108;
    const base = Number(buf.readBigUInt64LE(o));
    const size = buf.readUInt32LE(o + 8);
    const nameRva = buf.readUInt32LE(o + 20);
    const len = buf.readUInt32LE(nameRva);
    const name = buf.toString("utf16le", nameRva + 4, nameRva + 4 + len);
    mods.push({ name: name.split(/[\\/]/).pop(), path: name, base, size });
  }
}

const findMod = (addr) => mods.find((m) => addr >= m.base && addr < m.base + m.size);

// ---- exception + context
let exc = null;
let ctx = null;
if (streams[EXCEPTION]) {
  const rva = streams[EXCEPTION].rva;
  const threadId = buf.readUInt32LE(rva);
  const excRecRva = rva + 8;
  const code = buf.readUInt32LE(excRecRva);
  const flags = buf.readUInt32LE(excRecRva + 4);
  const addr = Number(buf.readBigUInt64LE(excRecRva + 16));
  const ctxSize = buf.readUInt32LE(rva + 160);
  const ctxRva = buf.readUInt32LE(rva + 164);
  exc = { threadId, code, flags, addr };
  if (ctxRva && ctxRva < buf.length) {
    ctx = buf.subarray(ctxRva, ctxRva + Math.min(ctxSize || 1232, 1232));
  }
}

const reg = (name) => {
  const OFF = {
    rax: 0x78, rcx: 0x80, rdx: 0x88, rbx: 0x90, rsp: 0x98, rbp: 0xa0,
    rsi: 0xa8, rdi: 0xb0, r8: 0xb8, r9: 0xc0, r10: 0xc8, r11: 0xd0,
    r12: 0xd8, r13: 0xe0, r14: 0xe8, r15: 0xf0, rip: 0xf8,
  };
  if (!ctx) return null;
  return Number(ctx.readBigUInt64LE(OFF[name.toLowerCase()]));
};

console.log("modules:", mods.filter((m) => /wallpaper|rtx|led/.test(m.name)).map((m) => `${m.name}@${m.base.toString(16)}+${(m.size / 1024) | 0}K`).join(" | "));

if (exc) {
  const codeName = { 0xc0000005: "ACCESS_VIOLATION", 0xc000001d: "ILLEGAL_INSTRUCTION", 0xc0000409: "STACK_BUFFER" }[exc.code] || exc.code.toString(16);
  const m = findMod(exc.addr);
  console.log(`\nexception: 0x${exc.code.toString(16)} (${codeName}) at 0x${exc.addr.toString(16)}` +
    (m ? `  [${m.name}+0x${(exc.addr - m.base).toString(16)}]` : "  [unknown module]"));
}

if (ctx) {
  const regs = ["rax", "rcx", "rdx", "rbx", "rsi", "rdi", "rsp", "rbp", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15"];
  console.log("registers:");
  for (const r of regs) {
    const v = reg(r);
    const m = v ? findMod(v) : null;
    console.log(`  ${r.toUpperCase().padEnd(4)} = 0x${v.toString(16).padStart(12, "0")}${m ? `  [${m.name}+0x${(v - m.base).toString(16)}]` : ""}`);
  }
  console.log(`  RIP  = 0x${reg("rip").toString(16).padStart(12, "0")}`);
}

// ---- 栈扫描：找出落在我们插件模块里的返回地址
const our = mods.find((m) => /rtxhdrext/i.test(m.name));
console.log(`\nour module: ${our ? `${our.name}@0x${our.base.toString(16)} size=${our.size}` : "not found"}`);

function memChunks() {
  const chunks = [];
  if (streams[MEMORY64_LIST]) {
    const rva = streams[MEMORY64_LIST].rva;
    const count = Number(buf.readBigUInt64LE(rva));
    const baseRvaPos = rva + 8;
    let dataOff = Number(buf.readBigUInt64LE(baseRvaPos));
    for (let i = 0; i < count; i++) {
      const o = baseRvaPos + 8 + i * 16;
      const start = Number(buf.readBigUInt64LE(o));
      const size = Number(buf.readBigUInt64LE(o + 8));
      chunks.push({ start, size, dataOff });
      dataOff += size;
    }
  } else if (streams[MEMORY_LIST]) {
    const rva = streams[MEMORY_LIST].rva;
    const count = buf.readUInt32LE(rva);
    for (let i = 0; i < count; i++) {
      const o = rva + 4 + i * 16;
      const start = Number(buf.readBigUInt64LE(o));
      const size = buf.readUInt32LE(o + 8);
      const dataRva = buf.readUInt32LE(o + 12);
      chunks.push({ start, size, dataOff: dataRva });
    }
  }
  return chunks;
}

const chunks = memChunks();
const findChunk = (addr) => chunks.find((c) => addr >= c.start && addr < c.start + c.size);

if (our && ctx) {
  const rsp = reg("rsp");
  const hits = [];
  let addr = rsp;
  const stop = rsp + 0x4000;
  while (addr < stop) {
    const c = findChunk(addr);
    if (!c) { addr += 0x1000; continue; }
    const off = c.dataOff + (addr - c.start);
    const v = Number(buf.readBigUInt64LE(off));
    if (v >= our.base && v < our.base + our.size) hits.push({ at: addr - rsp, v });
    addr += 8;
  }
  console.log(`\nstack refs into our module: ${hits.length}`);
  hits.slice(0, 12).forEach((h) => console.log(`  rsp+0x${h.at.toString(16)} -> 0x${h.v.toString(16)} [${our.name}+0x${(h.v - our.base).toString(16)}]`));
}
