# RTX HDR for Wallpaper Engine - uninstaller
$ErrorActionPreference = 'Continue'
$admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $admin) {
    Write-Host "Requesting administrator rights..."
    $a = '-NoProfile -ExecutionPolicy Bypass -File "' + $PSCommandPath + '"'
    try { Start-Process -FilePath 'powershell.exe' -ArgumentList $a -Verb RunAs | Out-Null } catch { Write-Host "[ERR] Elevation cancelled." }
    exit
}

$app = Split-Path -Parent $MyInvocation.MyCommand.Path
$cfg = Join-Path $env:LOCALAPPDATA 'RtxHdrWallpaper'

function Exist([string]$p) {
    try { return (Test-Path -LiteralPath $p -ErrorAction Stop) } catch { return $false }
}

function Find-WeDir {
    $libs = @()
    try {
        $sp = (Get-ItemProperty 'HKCU:\Software\Valve\Steam' -ErrorAction Stop).SteamPath
        if ($sp) { $libs += $sp }
    } catch {}
    foreach ($f in @('C:\Program Files (x86)\Steam','C:\Program Files\Steam','D:\Steam','E:\Steam')) {
        if (Exist ($f + '\steamapps\libraryfolders.vdf')) { $libs += $f }
    }
    foreach ($l in @($libs)) {
        $vdf = $l + '\steamapps\libraryfolders.vdf'
        if (Exist $vdf) {
            $txt = Get-Content -LiteralPath $vdf -Raw
            foreach ($m in [regex]::Matches($txt, '"path"\s+"([^"]+)"')) {
                $libs += ($m.Groups[1].Value -replace '\\\\','\')
            }
        }
    }
    foreach ($l in ($libs | Select-Object -Unique)) {
        $cand = $l + '\steamapps\common\wallpaper_engine'
        if (Exist ($cand + '\wallpaper64.exe')) { return $cand }
    }
    return $null
}

Write-Host "[1/3] Stopping Wallpaper Engine"
Get-Process wallpaper64, wallpaperui, RtxHdrPanel -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
Start-Sleep -Seconds 3

Write-Host "[2/3] Removing proxy files"
$we = Find-WeDir
if ($we) {
    foreach ($n in @('dxgi.dll','nvngx_truehdr.dll','nvngx_vsr.dll','ngx_hdr.log')) {
        $p = $we + '\' + $n
        if (Exist $p) { Remove-Item -LiteralPath $p -Force -ErrorAction SilentlyContinue; Write-Host "  removed $n" }
    }
    # restore a true original if one was backed up (size > 1MB means real dxgi.dll)
    $orig = $we + '\dxgi.dll.original'
    if (Exist $orig) {
        if ((Get-Item -LiteralPath $orig).Length -gt 1000000) {
            Copy-Item -LiteralPath $orig -Destination ($we + '\dxgi.dll') -Force
            Write-Host "  restored original dxgi.dll"
        }
        Remove-Item -LiteralPath $orig -Force -ErrorAction SilentlyContinue
    }
} else {
    Write-Host "  Wallpaper Engine not found, skipped"
}

Write-Host "[3/3] Cleaning up"
foreach ($lnk in @((Join-Path ([Environment]::GetFolderPath('Desktop')) 'RTX HDR Wallpaper.lnk'),
                   (Join-Path $env:APPDATA 'Microsoft\Windows\Start Menu\Programs\RTX HDR Wallpaper.lnk'))) {
    Remove-Item -LiteralPath $lnk -Force -ErrorAction SilentlyContinue
}
$uninst = 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\RtxHdrWallpaper'
if (Exist $uninst) { Remove-Item -Path $uninst -Recurse -Force -ErrorAction SilentlyContinue }

if ($app -and $app -ne $cfg) { Remove-Item -LiteralPath $app -Recurse -Force -ErrorAction SilentlyContinue }
Write-Host "[DONE] Config kept at: $cfg"
Write-Host "       Delete it manually if you want a clean state."
