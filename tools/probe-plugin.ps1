# Verify a Wallpaper Engine style plugin DLL: LoadLibrary + exports + version string.
param([Parameter(Mandatory = $true)][string]$DllPath, [switch]$CallCreate)

Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public static class PeProbe {
  [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
  public static extern IntPtr LoadLibraryW(string p);
  [DllImport("kernel32.dll", CharSet=CharSet.Ansi, SetLastError=true)]
  public static extern IntPtr GetProcAddress(IntPtr h, string name);
  [UnmanagedFunctionPointer(CallingConvention.Cdecl)] public delegate IntPtr VerFn();
  [UnmanagedFunctionPointer(CallingConvention.Cdecl)] public delegate IntPtr CreateFn();
  public static string Probe(string path, bool callCreate) {
    IntPtr h = LoadLibraryW(path);
    if (h == IntPtr.Zero) return "LoadLibrary failed: " + Marshal.GetLastWin32Error();
    IntPtr v = GetProcAddress(h, "GetWPExtPluginVersion");
    IntPtr c = GetProcAddress(h, "CreateWPExtPlugin");
    if (v == IntPtr.Zero) return "missing GetWPExtPluginVersion";
    if (c == IntPtr.Zero) return "missing CreateWPExtPlugin";
    var f = (VerFn)Marshal.GetDelegateForFunctionPointer(v, typeof(VerFn));
    string ver = Marshal.PtrToStringAnsi(f());
    string extra = "";
    if (callCreate) {
      var g = (CreateFn)Marshal.GetDelegateForFunctionPointer(c, typeof(CreateFn));
      IntPtr r = g();
      extra = ", create()->" + (r == IntPtr.Zero ? "null" : "0x" + r.ToInt64().ToString("x"));
    }
    return "loaded, version=" + ver + extra;
  }
}
"@

[PeProbe]::Probe($DllPath, [bool]$CallCreate)
