# Call the first N vtable slots of the object returned by CreateWPExtPlugin, to prove they are callable.
param(
  [Parameter(Mandatory = $true)][string]$DllPath,
  [int]$Slots = 12
)

Add-Type -TypeDefinition @"
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
public static class VtProbe {
  [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
  public static extern IntPtr LoadLibraryW(string p);
  [DllImport("kernel32.dll", CharSet=CharSet.Ansi, SetLastError=true)]
  public static extern IntPtr GetProcAddress(IntPtr h, string name);
  [UnmanagedFunctionPointer(CallingConvention.Cdecl)] public delegate IntPtr CreateFn();
  [UnmanagedFunctionPointer(CallingConvention.Cdecl)] public delegate IntPtr SlotFn(IntPtr self);

  public static List<string> Run(string path, int slots) {
    var log = new List<string>();
    IntPtr h = LoadLibraryW(path);
    if (h == IntPtr.Zero) { log.Add("LoadLibrary failed " + Marshal.GetLastWin32Error()); return log; }
    IntPtr c = GetProcAddress(h, "CreateWPExtPlugin");
    if (c == IntPtr.Zero) { log.Add("no CreateWPExtPlugin"); return log; }
    var create = (CreateFn)Marshal.GetDelegateForFunctionPointer(c, typeof(CreateFn));
    IntPtr obj = create();
    if (obj == IntPtr.Zero) { log.Add("Create returned null"); return log; }
    log.Add("object=0x" + obj.ToInt64().ToString("x"));
    IntPtr vt = Marshal.ReadIntPtr(obj);
    log.Add("vtable=0x" + vt.ToInt64().ToString("x"));
    for (int i = 0; i < slots; i++) {
      IntPtr fn = Marshal.ReadIntPtr(vt, i * IntPtr.Size);
      if (fn == IntPtr.Zero) { log.Add("slot " + i + ": null"); continue; }
      var call = (SlotFn)Marshal.GetDelegateForFunctionPointer(fn, typeof(SlotFn));
      IntPtr r = call(obj);
      log.Add("slot " + i + ": ret=0x" + r.ToInt64().ToString("x"));
    }
    return log;
  }
}
"@

[VtProbe]::Run($DllPath, $Slots) | ForEach-Object { $_ }
