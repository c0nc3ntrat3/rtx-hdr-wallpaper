# Simulate WE: load official LED plugin and create its instance first, then load OUR plugin and
# create its object, then call its vtable slots the same way WE does (rcx=obj, rdx=out buffer).
# Purpose: prove our returned object does not fault when used alongside the real LED instance.
param(
  [string]$OurDll = 'C:\Program Files (x86)\Steam\steamapps\common\wallpaper_engine\plugins\rtxhdrext\rtxhdrextensions64.dll',
  [string]$LedDll = 'C:\Program Files (x86)\Steam\steamapps\common\wallpaper_engine\plugins\led\ledextensions64.dll',
  [int]$Slots = 8
)

$we = 'C:\Program Files (x86)\Steam\steamapps\common\wallpaper_engine'
$env:PATH = "$we\bin;" + $env:PATH

Add-Type -TypeDefinition @"
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
public static class Sim {
  [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
  public static extern IntPtr LoadLibraryW(string p);
  [DllImport("kernel32.dll", CharSet=CharSet.Ansi, SetLastError=true)]
  public static extern IntPtr GetProcAddress(IntPtr h, string n);
  [UnmanagedFunctionPointer(CallingConvention.Cdecl)] public delegate IntPtr CreateFn();
  [UnmanagedFunctionPointer(CallingConvention.Cdecl)] public delegate IntPtr SlotFn(IntPtr self, IntPtr arg);

  static IntPtr Create(string dll, List<string> log) {
    IntPtr h = LoadLibraryW(dll);
    if (h == IntPtr.Zero) { log.Add("LoadLibrary " + dll + " failed " + Marshal.GetLastWin32Error()); return IntPtr.Zero; }
    IntPtr p = GetProcAddress(h, "CreateWPExtPlugin");
    if (p == IntPtr.Zero) { log.Add("no Create in " + dll); return IntPtr.Zero; }
    var f = (CreateFn)Marshal.GetDelegateForFunctionPointer(p, typeof(CreateFn));
    return f();
  }

  public static List<string> Run(string led, string ours, int slots) {
    var log = new List<string>();
    IntPtr a = Create(led, log);
    log.Add("official led obj = 0x" + a.ToInt64().ToString("x"));
    IntPtr b = Create(ours, log);
    log.Add("our plugin obj   = 0x" + b.ToInt64().ToString("x"));
    if (b == IntPtr.Zero) { log.Add("our plugin returned null"); return log; }

    IntPtr vt = Marshal.ReadIntPtr(b);
    log.Add("our vtable       = 0x" + vt.ToInt64().ToString("x"));

    IntPtr buf = Marshal.AllocHGlobal(128);
    for (int i = 0; i < slots; i++) {
      IntPtr fn = Marshal.ReadIntPtr(vt, i * IntPtr.Size);
      if (fn == IntPtr.Zero) { log.Add("slot " + i + ": null"); continue; }
      for (int k = 0; k < 128; k++) Marshal.WriteByte(buf, k, 0);
      try {
        var call = (SlotFn)Marshal.GetDelegateForFunctionPointer(fn, typeof(SlotFn));
        IntPtr r = call(b, buf);
        log.Add("slot " + i + ": ok ret=0x" + r.ToInt64().ToString("x"));
      } catch (Exception e) {
        log.Add("slot " + i + ": EXCEPTION " + e.GetType().Name);
        break;
      }
    }
    Marshal.FreeHGlobal(buf);
    return log;
  }
}
"@

[Sim]::Run($LedDll, $OurDll, $Slots) | ForEach-Object { $_ }
