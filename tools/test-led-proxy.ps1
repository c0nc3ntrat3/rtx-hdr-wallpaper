# 试试：把官方 led 插件的 CreateWPExtPlugin 返回对象拿来用（代理方案可行性验证）
param([string]$LedDll = 'C:\Program Files (x86)\Steam\steamapps\common\wallpaper_engine\plugins\led\ledextensions64.dll')

$we = 'C:\Program Files (x86)\Steam\steamapps\common\wallpaper_engine'
$env:PATH = "$we\bin;" + $env:PATH

Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public static class LedProxyTest {
  [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
  public static extern IntPtr LoadLibraryW(string p);
  [DllImport("kernel32.dll", CharSet=CharSet.Ansi, SetLastError=true)]
  public static extern IntPtr GetProcAddress(IntPtr h, string name);
  [UnmanagedFunctionPointer(CallingConvention.Cdecl)] public delegate IntPtr CreateFn();
  [UnmanagedFunctionPointer(CallingConvention.Cdecl)] public delegate IntPtr SlotFn(IntPtr self, IntPtr outPtr);

  public static string Run(string path) {
    IntPtr h = LoadLibraryW(path);
    if (h == IntPtr.Zero) return "LoadLibrary failed " + Marshal.GetLastWin32Error();
    IntPtr c = GetProcAddress(h, "CreateWPExtPlugin");
    if (c == IntPtr.Zero) return "no export";
    var create = (CreateFn)Marshal.GetDelegateForFunctionPointer(c, typeof(CreateFn));
    IntPtr obj = create();
    if (obj == IntPtr.Zero) return "Create returned null";
    IntPtr vt = Marshal.ReadIntPtr(obj);
    string info = "obj=0x" + obj.ToInt64().ToString("x") + " vtable=0x" + vt.ToInt64().ToString("x");
    // 试着调用第 3 槽（WE 崩溃处调用的就是它），传一个 64 字节的零缓冲区当 out 参数
    IntPtr fn = Marshal.ReadIntPtr(vt, 3 * IntPtr.Size);
    IntPtr outBuf = Marshal.AllocHGlobal(64);
    for (int i = 0; i < 64; i++) Marshal.WriteByte(outBuf, i, 0);
    var call = (SlotFn)Marshal.GetDelegateForFunctionPointer(fn, typeof(SlotFn));
    IntPtr r = call(obj, outBuf);
    info += " slot3=0x" + r.ToInt64().ToString("x");
    Marshal.FreeHGlobal(outBuf);
    return info;
  }
}
"@

[LedProxyTest]::Run($LedDll)
