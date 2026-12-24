# Read what the official led plugin returns from GetWPExtPluginVersion (exact expected version string)
param([string]$DllPath = 'C:\Program Files (x86)\Steam\steamapps\common\wallpaper_engine\plugins\led\ledextensions64.dll')

Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public static class VerProbe {
  [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
  public static extern IntPtr LoadLibraryW(string p);
  [DllImport("kernel32.dll", CharSet=CharSet.Ansi, SetLastError=true)]
  public static extern IntPtr GetProcAddress(IntPtr h, string name);
  [UnmanagedFunctionPointer(CallingConvention.Cdecl)] public delegate IntPtr Fn();
  public static string Run(string path) {
    IntPtr h = LoadLibraryW(path);
    if (h == IntPtr.Zero) return "LoadLibrary failed " + Marshal.GetLastWin32Error();
    IntPtr f = GetProcAddress(h, "GetWPExtPluginVersion");
    if (f == IntPtr.Zero) return "no export";
    var d = (Fn)Marshal.GetDelegateForFunctionPointer(f, typeof(Fn));
    IntPtr r = d();
    string ansi = Marshal.PtrToStringAnsi(r);
    string wide = Marshal.PtrToStringUni(r);
    return "ansi='" + ansi + "' wide='" + wide + "' raw=" + r.ToInt64().ToString("x");
  }
}
"@

[VerProbe]::Run($DllPath)
