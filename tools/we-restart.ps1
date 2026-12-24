# 优雅重启 Wallpaper Engine：先 WM_CLOSE 主窗口，必要时 taskkill（不带 /F）
# 用法: powershell -File tools\we-restart.ps1 [-Start]
param([switch]$Start = $true)

Add-Type -TypeDefinition @"
using System; using System.Text; using System.Runtime.InteropServices;
public class WeCtl {
  [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc cb, IntPtr p);
  [DllImport("user32.dll")] public static extern int GetClassName(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint msg, IntPtr w, IntPtr l);
  public delegate bool EnumProc(IntPtr h, IntPtr p);
  public static int CloseUi() {
    int n = 0;
    EnumWindows((h, p) => {
      var cn = new StringBuilder(256); GetClassName(h, cn, 256);
      var s = cn.ToString();
      if (s == "WPEUI" || s == "WPETrayWindow") { PostMessage(h, 0x0010, IntPtr.Zero, IntPtr.Zero); n++; }
      return true;
    }, IntPtr.Zero);
    return n;
  }
}
"@

$sent = [WeCtl]::CloseUi()
Write-Host "WM_CLOSE sent to $sent window(s)"
for ($i = 0; $i -lt 20; $i++) {
  Start-Sleep -Milliseconds 500
  if (-not (Get-Process wallpaper64, wallpaperui -ErrorAction SilentlyContinue)) { break }
}
$left = Get-Process wallpaper64, wallpaperui -ErrorAction SilentlyContinue
if ($left) {
  Write-Host "still running: $($left.ProcessName -join ',') -> taskkill (graceful)"
  $left | ForEach-Object { taskkill /PID $_.Id 2>&1 | Out-Null }
  Start-Sleep -Seconds 6
}
$left = Get-Process wallpaper64, wallpaperui -ErrorAction SilentlyContinue
if ($left) {
  Write-Host "force kill"
  $left | Stop-Process -Force
  Start-Sleep -Seconds 3
}
Write-Host ("remaining: " + ((Get-Process wallpaper64, wallpaperui -ErrorAction SilentlyContinue | Measure-Object).Count))

if ($Start) {
  & 'C:\Program Files (x86)\Steam\steam.exe' -applaunch 431960 | Out-Null
  Write-Host "launch requested; waiting 22s"
  Start-Sleep -Seconds 22
  Get-Process wallpaper64 -ErrorAction SilentlyContinue | Select-Object Id,StartTime | Format-Table -AutoSize
}
