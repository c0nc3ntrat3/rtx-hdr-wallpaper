# 试验：能否把 WE 的动态壁纸窗口抓成位图，以及帧率大致多少
# 抓取对象：wallpaper64.exe 下的 WPE*Wallpaper 子窗口（视频/场景壁纸）
Add-Type -AssemblyName System.Drawing
Add-Type -TypeDefinition @"
using System;
using System.Text;
using System.Collections.Generic;
using System.Runtime.InteropServices;

public class Cap {
  [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc cb, IntPtr p);
  [DllImport("user32.dll")] public static extern bool EnumChildWindows(IntPtr parent, EnumProc cb, IntPtr p);
  [DllImport("user32.dll")] public static extern int GetClassName(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr hdc, uint flags);
  [DllImport("user32.dll")] public static extern IntPtr GetDC(IntPtr h);
  [DllImport("user32.dll")] public static extern int ReleaseDC(IntPtr h, IntPtr dc);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L,T,R,B; }
  public delegate bool EnumProc(IntPtr h, IntPtr p);

  public static IntPtr[] FindWallpaperWindows() {
    var list = new List<IntPtr>();
    EnumWindows((h,p) => {
      EnumChildWindows(h, (ch, cp) => {
        var cn = new StringBuilder(256); GetClassName(ch, cn, 256);
        var s = cn.ToString();
        if (s.StartsWith("WPE") && s.EndsWith("Wallpaper")) list.Add(ch);
        return true;
      }, IntPtr.Zero);
      return true;
    }, IntPtr.Zero);
    return list.ToArray();
  }

  public static string Info(IntPtr h) {
    var cn = new StringBuilder(256); GetClassName(h, cn, 256);
    RECT r; GetWindowRect(h, out r);
    return cn + " " + (r.R-r.L) + "x" + (r.B-r.T);
  }
}
"@

$wins = [Cap]::FindWallpaperWindows()
if ($wins.Count -eq 0) { "没有找到 WPE*Wallpaper 窗口（WE 没在渲染？）"; exit }

foreach ($w in $wins) { "window: " + [Cap]::Info($w) }
$hwnd = $wins[0]

$rect = New-Object Cap+RECT
[void][Cap]::GetWindowRect($hwnd, [ref]$rect)
$w = $rect.R - $rect.L; $h = $rect.B - $rect.T
"size: ${w}x${h}"

$bmp = New-Object System.Drawing.Bitmap $w, $h
$g = [System.Drawing.Graphics]::FromImage($bmp)
$hdc = $g.GetHdc()
$sw = [System.Diagnostics.Stopwatch]::StartNew()
$ok = [Cap]::PrintWindow($hwnd, $hdc, 2)   # 2 = PW_RENDERFULLCONTENT
$sw.Stop()
$g.ReleaseHdc($hdc)
"PrintWindow ok=$ok  first frame ${($sw.ElapsedMilliseconds)}ms"

# 连续抓 5 帧看耗时
$times = @()
for ($i = 0; $i -lt 5; $i++) {
  $g2 = [System.Drawing.Graphics]::FromImage($bmp)
  $dc = $g2.GetHdc()
  $t = [System.Diagnostics.Stopwatch]::StartNew()
  [void][Cap]::PrintWindow($hwnd, $dc, 2)
  $t.Stop()
  $g2.ReleaseHdc($dc); $g2.Dispose()
  $times += $t.ElapsedMilliseconds
}
$g.Dispose()
"per-frame ms: " + ($times -join ', ')

# 画面是否非全黑
$sample = 0
for ($y = 100; $y -lt $h; $y += 400) { for ($x = 100; $x -lt $w; $x += 400) { $c = $bmp.GetPixel($x, $y); $sample += ($c.R + $c.G + $c.B) } }
"brightness sum (0 表示全黑): $sample"

$out = Join-Path (Get-Location) 'capture-test.png'
$bmp.Save($out, [System.Drawing.Imaging.ImageFormat]::Png)
$bmp.Dispose()
"saved: $out"
