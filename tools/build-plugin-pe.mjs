// Hand-built PE32+ plugin DLL for Wallpaper Engine (no C/C++ toolchain needed).
//
// Exports:
//   GetWPExtPluginVersion() -> "pluginAlphaDev0007"
//   CreateWPExtPlugin()     -> object | nullptr
//
// Modes (env RTX_MODE):
//   null  : return nullptr (WE marks "not loaded"); still spawns the agent
//   proxy : LoadLibraryA(ledextensions64.dll) -> CreateWPExtPlugin() -> return that object.
//           WE gets a *real* implementation of its plugin interface (the LED one), so it marks
//           the plugin loaded; our WinExec side effect still runs first. If the LED plugin cannot
//           be loaded, we return nullptr and nothing breaks.
//
// env RTX_CMD      command line for WinExec
// env RTX_LEDDLL   path to ledextensions64.dll
//
// CLI: node tools/build-plugin-pe.mjs <out.dll>

import fs from "node:fs";
import path from "node:path";

const outPath = process.argv[2] || "rtxhdrextensions64.dll";
const cmdLine = process.env.RTX_CMD || "cmd.exe /c echo hello";
const MODE = (process.env.RTX_MODE || "null").toLowerCase() === "proxy" ? "proxy" : "null";
const LED_DLL = process.env.RTX_LEDDLL || "C:\\Program Files (x86)\\Steam\\steamapps\\common\\wallpaper_engine\\plugins\\led\\ledextensions64.dll";
const VERSION = "pluginAlphaDev0007";
const IMAGE_BASE = 0x180000000n;

const align = (v, a) => (v + a - 1) & ~(a - 1);

// ---------------------------------------------------------------- code
const code = [];
const put = (...bytes) => code.push(...bytes);
const pad = (n) => { while (code.length < n) code.push(0x90); };

if (MODE === "proxy") {
  // CreateWPExtPlugin
  put(0x48, 0x83, 0xec, 0x28); // 0  sub rsp,28h
  put(0x48, 0x8d, 0x0d, 0, 0, 0, 0); // 4  lea rcx,[rip+cmd]
  put(0x31, 0xd2); // 11 xor edx,edx
  put(0xff, 0x15, 0, 0, 0, 0); // 13 call [IAT+0]   WinExec
  put(0x48, 0x8d, 0x0d, 0, 0, 0, 0); // 19 lea rcx,[rip+ledPath]
  put(0xff, 0x15, 0, 0, 0, 0); // 26 call [IAT+8]   LoadLibraryA
  put(0x48, 0x85, 0xc0); // 32 test rax,rax
  put(0x74, 0x1c); // 35 jz +0x1c -> 65 (fail)
  put(0x48, 0x89, 0xc1); // 37 mov rcx,rax
  put(0x48, 0x8d, 0x15, 0, 0, 0, 0); // 40 lea rdx,[rip+procName]
  put(0xff, 0x15, 0, 0, 0, 0); // 47 call [IAT+16]  GetProcAddress
  put(0x48, 0x85, 0xc0); // 53 test rax,rax
  put(0x74, 0x07); // 56 jz +7 -> 65 (fail)
  put(0xff, 0xd0); // 58 call rax
  put(0x48, 0x83, 0xc4, 0x28); // 60 add rsp,28h
  put(0xc3); // 64 ret
  put(0x31, 0xc0); // 65 fail: xor eax,eax
  put(0x48, 0x83, 0xc4, 0x28); // 67 add rsp,28h
  put(0xc3); // 71 ret
} else {
  put(0x48, 0x83, 0xec, 0x28); // 0  sub rsp,28h
  put(0x48, 0x8d, 0x0d, 0, 0, 0, 0); // 4  lea rcx,[rip+cmd]
  put(0x31, 0xd2); // 11 xor edx,edx
  put(0xff, 0x15, 0, 0, 0, 0); // 13 call [IAT+0]   WinExec
  put(0x48, 0x83, 0xc4, 0x28); // 19 add rsp,28h
  put(0x31, 0xc0); // 23 xor eax,eax
  put(0xc3); // 25 ret
}

// GetWPExtPluginVersion（紧跟 Create 之后，按 16 字节对齐）
pad(align(code.length, 16));
const VER_OFF = code.length;
put(0x48, 0x8d, 0x05, 0, 0, 0, 0); // lea rax,[rip+ver]
put(0xc3); // ret
pad(48);

const CODE = Buffer.from(code);

// ---------------------------------------------------------------- layout
const verStr = Buffer.from(VERSION + "\0", "latin1");
const cmdStr = Buffer.from(cmdLine + "\0", "latin1");
const ledStr = Buffer.from(LED_DLL + "\0", "latin1");
const procStr = Buffer.from("CreateWPExtPlugin\0", "latin1");
const expDllNameStr = Buffer.from("rtxhdrextensions64.dll\0", "latin1");
const fn1 = Buffer.from("CreateWPExtPlugin\0", "latin1");
const fn2 = Buffer.from("GetWPExtPluginVersion\0", "latin1");
const kernelStr = Buffer.from("KERNEL32.dll\0", "latin1");

const at = {};
let off = 0;
at.code = off; off += align(CODE.length, 16);
at.ver = off; off += align(verStr.length, 8);
at.cmd = off; off += align(cmdStr.length, 8);
at.led = off; off += align(ledStr.length, 8);
at.proc = off; off += align(procStr.length, 8);
at.impDesc = off; off += 20 * 2;
at.ilt = off; off += 8 * 4;
at.iat = off; off += 8 * 4;
at.hint1 = off; off += 2 + "WinExec\0".length; off = align(off, 2);
at.hint2 = off; off += 2 + "LoadLibraryA\0".length; off = align(off, 2);
at.hint3 = off; off += 2 + "GetProcAddress\0".length; off = align(off, 2);
at.dllImport = off; off += align(kernelStr.length, 4);
at.expDir = off; off += 40;
at.expFuncs = off; off += 4 * 2;
at.expNames = off; off += 4 * 2;
at.expOrds = off; off += 2 * 2;
at.expDllName = off; off += align(expDllNameStr.length, 4);
at.expName1 = off; off += align(fn1.length, 4);
at.expName2 = off; off += align(fn2.length, 4);

const RVA_BASE = 0x1000;
const rva = (o) => RVA_BASE + o;
const secData = Buffer.alloc(align(off, 16), 0);

CODE.copy(secData, at.code);
verStr.copy(secData, at.ver);
cmdStr.copy(secData, at.cmd);
ledStr.copy(secData, at.led);
procStr.copy(secData, at.proc);

// import descriptor + ILT/IAT (3 个 kernel32 函数)
secData.writeUInt32LE(rva(at.ilt), at.impDesc + 0);
secData.writeUInt32LE(rva(at.dllImport), at.impDesc + 12);
secData.writeUInt32LE(rva(at.iat), at.impDesc + 16);

const hints = [
  { at: at.hint1, name: "WinExec\0" },
  { at: at.hint2, name: "LoadLibraryA\0" },
  { at: at.hint3, name: "GetProcAddress\0" },
];
hints.forEach((h, i) => {
  secData.writeUInt16LE(0, h.at);
  Buffer.from(h.name, "latin1").copy(secData, h.at + 2);
  secData.writeUInt32LE(rva(h.at), at.ilt + i * 8);
  secData.writeUInt32LE(rva(h.at), at.iat + i * 8);
});

kernelStr.copy(secData, at.dllImport);
expDllNameStr.copy(secData, at.expDllName);
fn1.copy(secData, at.expName1);
fn2.copy(secData, at.expName2);

const p = at.expDir;
secData.writeUInt32LE(rva(at.expDllName), p + 12);
secData.writeUInt32LE(1, p + 16);
secData.writeUInt32LE(2, p + 20);
secData.writeUInt32LE(2, p + 24);
secData.writeUInt32LE(rva(at.expFuncs), p + 28);
secData.writeUInt32LE(rva(at.expNames), p + 32);
secData.writeUInt32LE(rva(at.expOrds), p + 36);

secData.writeUInt32LE(rva(at.code), at.expFuncs + 0);
secData.writeUInt32LE(rva(at.code) + VER_OFF, at.expFuncs + 4);
secData.writeUInt32LE(rva(at.expName1), at.expNames + 0);
secData.writeUInt32LE(rva(at.expName2), at.expNames + 4);
secData.writeUInt16LE(0, at.expOrds + 0);
secData.writeUInt16LE(1, at.expOrds + 2);

// ---------------------------------------------------------------- rip fixups
const codeRva = rva(at.code);
const disp = (instrRva, instrLen, target) => target - (instrRva + instrLen);

// lea rcx,[cmd] @4
secData.writeInt32LE(disp(codeRva + 4, 7, rva(at.cmd)), at.code + 7);
// call [IAT+0] @13
secData.writeInt32LE(disp(codeRva + 13, 6, rva(at.iat)), at.code + 15);
if (MODE === "proxy") {
  // lea rcx,[ledPath] @19
  secData.writeInt32LE(disp(codeRva + 19, 7, rva(at.led)), at.code + 22);
  // call [IAT+8] @26
  secData.writeInt32LE(disp(codeRva + 26, 6, rva(at.iat) + 8), at.code + 28);
  // lea rdx,[procName] @40
  secData.writeInt32LE(disp(codeRva + 40, 7, rva(at.proc)), at.code + 43);
  // call [IAT+16] @47
  secData.writeInt32LE(disp(codeRva + 47, 6, rva(at.iat) + 16), at.code + 49);
}
// lea rax,[ver] @32
secData.writeInt32LE(disp(codeRva + VER_OFF, 7, rva(at.ver)), at.code + VER_OFF + 3);

// ---------------------------------------------------------------- PE headers
const fileAlign = 0x200;
const secAlign = 0x1000;
const headers = Buffer.alloc(fileAlign, 0);
const sizeOfRaw = align(secData.length, fileAlign);
const textEnd = align(RVA_BASE + secData.length, secAlign);
const relocRva = textEnd;
const relocRawLen = fileAlign;
const relocData = Buffer.alloc(relocRawLen, 0);
relocData.writeUInt32LE(RVA_BASE, 0);
relocData.writeUInt32LE(12, 4);
const sizeOfImage = textEnd + secAlign;

const w64 = (b, o, v) => {
  const big = BigInt(v);
  b.writeUInt32LE(Number(big & 0xffffffffn), o);
  b.writeUInt32LE(Number((big >> 32n) & 0xffffffffn), o + 4);
};

headers.writeUInt16LE(0x5a4d, 0);
headers.writeUInt32LE(0x80, 0x3c);
headers.writeUInt32LE(0x00004550, 0x80);

const coff = 0x84;
headers.writeUInt16LE(0x8664, coff);
headers.writeUInt16LE(2, coff + 2);
headers.writeUInt32LE(0, coff + 4);
headers.writeUInt32LE(0, coff + 8);
headers.writeUInt32LE(0, coff + 12);
const optSize = 0xf0;
headers.writeUInt16LE(optSize, coff + 16);
headers.writeUInt16LE(0x2002, coff + 18);
headers.writeUInt16LE(0x2102, coff + 20);

const opt = coff + 20;
headers.writeUInt16LE(0x20b, opt);
headers.writeUInt8(1, opt + 2);
headers.writeUInt8(0, opt + 3);
headers.writeUInt32LE(sizeOfRaw, opt + 4);
headers.writeUInt32LE(0, opt + 8);
headers.writeUInt32LE(0, opt + 12);
headers.writeUInt32LE(0, opt + 16);
headers.writeUInt32LE(RVA_BASE, opt + 20);
w64(headers, opt + 24, IMAGE_BASE);
headers.writeUInt32LE(secAlign, opt + 32);
headers.writeUInt32LE(fileAlign, opt + 36);
headers.writeUInt16LE(6, opt + 40);
headers.writeUInt16LE(0, opt + 42);
headers.writeUInt16LE(0, opt + 44);
headers.writeUInt16LE(0, opt + 46);
headers.writeUInt16LE(6, opt + 48);
headers.writeUInt16LE(0, opt + 50);
headers.writeUInt32LE(0, opt + 52);
headers.writeUInt32LE(sizeOfImage, opt + 56);
headers.writeUInt32LE(fileAlign, opt + 60);
headers.writeUInt32LE(0, opt + 64);
headers.writeUInt16LE(2, opt + 68);
headers.writeUInt16LE(0, opt + 70);
w64(headers, opt + 72, 0x100000n);
w64(headers, opt + 80, 0x1000n);
w64(headers, opt + 88, 0x100000n);
w64(headers, opt + 96, 0x1000n);
headers.writeUInt32LE(0, opt + 104);
headers.writeUInt32LE(16, opt + 108);

const dd = opt + 112;
headers.writeUInt32LE(rva(at.expDir), dd + 0 * 8);
headers.writeUInt32LE(40, dd + 0 * 8 + 4);
headers.writeUInt32LE(rva(at.impDesc), dd + 1 * 8);
headers.writeUInt32LE(40, dd + 1 * 8 + 4);
headers.writeUInt32LE(relocRva, dd + 5 * 8);
headers.writeUInt32LE(12, dd + 5 * 8 + 4);

const sec = opt + optSize;
Buffer.from(".text\0\0\0", "latin1").copy(headers, sec);
headers.writeUInt32LE(secData.length, sec + 8);
headers.writeUInt32LE(RVA_BASE, sec + 12);
headers.writeUInt32LE(sizeOfRaw, sec + 16);
headers.writeUInt32LE(fileAlign, sec + 20);
headers.writeUInt32LE(0xe0000020, sec + 36);

const sec2 = sec + 40;
Buffer.from(".reloc\0\0", "latin1").copy(headers, sec2);
headers.writeUInt32LE(relocRawLen, sec2 + 8);
headers.writeUInt32LE(relocRva, sec2 + 12);
headers.writeUInt32LE(relocRawLen, sec2 + 16);
headers.writeUInt32LE(fileAlign + sizeOfRaw, sec2 + 20);
headers.writeUInt32LE(0x42000040, sec2 + 36);

const textPadded = Buffer.concat([secData, Buffer.alloc(sizeOfRaw - secData.length, 0)]);
const out = Buffer.concat([headers, textPadded, relocData]);

fs.mkdirSync(path.dirname(path.resolve(outPath)), { recursive: true });
fs.writeFileSync(outPath, out);

console.log(JSON.stringify({ out: outPath, bytes: out.length, mode: MODE, led: LED_DLL }, null, 2));
