# Enumerate ALL display paths and print per-target query results (helps when only some targets fail)
Add-Type -TypeDefinition @"
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
public static class DcAll {
  [StructLayout(LayoutKind.Sequential)] public struct LUID { public uint LowPart; public int HighPart; }
  [StructLayout(LayoutKind.Sequential)] public struct Header { public uint type; public LUID adapterId; public uint id; public uint size; }
  [StructLayout(LayoutKind.Sequential)] public struct SourceInfo { public LUID adapterId; public uint id; public uint modeInfoIdx; public uint statusFlags; }
  [StructLayout(LayoutKind.Sequential)] public struct Rational { public uint num; public uint den; }
  [StructLayout(LayoutKind.Sequential)] public struct TargetInfo {
    public LUID adapterId; public uint id; public uint modeInfoIdx; public uint outputTechnology;
    public uint rotation; public uint scaling; public Rational refreshRate;
    public uint scanLineOrdering; public int targetAvailable; public uint statusFlags; }
  [StructLayout(LayoutKind.Sequential)] public struct PathInfo { public SourceInfo sourceInfo; public TargetInfo targetInfo; public uint flags; }
  [StructLayout(LayoutKind.Sequential, Size = 64)] public struct ModeInfo { public uint infoType; public uint id; public LUID adapterId; }
  [StructLayout(LayoutKind.Sequential)] public struct AdvColor { public Header header; public uint value; public uint colorEncoding; public uint bits; }
  [StructLayout(LayoutKind.Sequential)] public struct SdrWhite { public Header header; public uint level; }
  [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] public struct TargetName {
    public Header header; public uint flags; public uint outputTechnology; public ushort mfg; public ushort product;
    public uint connector; [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 64)] public string name;
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)] public string path; }

  [DllImport("user32.dll")] static extern int GetDisplayConfigBufferSizes(uint f, out uint np, out uint nm);
  [DllImport("user32.dll")] static extern int QueryDisplayConfig(uint f, ref uint np, [Out] PathInfo[] p, ref uint nm, [Out] ModeInfo[] m, IntPtr t);
  [DllImport("user32.dll")] static extern int DisplayConfigGetDeviceInfo(ref AdvColor i);
  [DllImport("user32.dll")] static extern int DisplayConfigGetDeviceInfo(ref SdrWhite i);
  [DllImport("user32.dll")] static extern int DisplayConfigGetDeviceInfo(ref TargetName i);

  public static List<string> Run() {
    var log = new List<string>();
    foreach (uint flags in new uint[] { 2u, 1u }) {
      uint np, nm;
      int e = GetDisplayConfigBufferSizes(flags, out np, out nm);
      var p = new PathInfo[Math.Max(np, 1)];
      var m = new ModeInfo[Math.Max(nm, 1)];
      uint np2 = np, nm2 = nm;
      int q = QueryDisplayConfig(flags, ref np2, p, ref nm2, m, IntPtr.Zero);
      log.Add("flags=" + flags + " sizes=" + e + " paths=" + np2 + " query=" + q);
      for (int k = 0; k < (int)np2 && k < p.Length; k++) {
        var tn = new TargetName();
        tn.header.type = 2; tn.header.adapterId = p[k].targetInfo.adapterId; tn.header.id = p[k].targetInfo.id;
        tn.header.size = (uint)Marshal.SizeOf(typeof(TargetName));
        tn.name = ""; tn.path = "";
        int e4 = DisplayConfigGetDeviceInfo(ref tn);

        var ac = new AdvColor();
        ac.header.type = 9; ac.header.adapterId = p[k].targetInfo.adapterId; ac.header.id = p[k].targetInfo.id;
        ac.header.size = (uint)Marshal.SizeOf(typeof(AdvColor));
        int e2 = DisplayConfigGetDeviceInfo(ref ac);

        var sw = new SdrWhite();
        sw.header.type = 11; sw.header.adapterId = p[k].targetInfo.adapterId; sw.header.id = p[k].targetInfo.id;
        sw.header.size = (uint)Marshal.SizeOf(typeof(SdrWhite));
        int e3 = DisplayConfigGetDeviceInfo(ref sw);

        log.Add(string.Format("  tgt={0} src={1} avail={2} nameErr={3} name='{4}' advErr={5} advVal={6} enc={7} bits={8} sdrErr={9} sdr={10}",
          p[k].targetInfo.id, p[k].sourceInfo.id, p[k].targetInfo.targetAvailable, e4, tn.name, e2, ac.value, ac.colorEncoding, ac.bits, e3, sw.level));
      }
    }
    return log;
  }
}
"@
[DcAll]::Run() | ForEach-Object { $_ }
