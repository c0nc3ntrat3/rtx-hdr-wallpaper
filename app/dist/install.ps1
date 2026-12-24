# RTX HDR for Wallpaper Engine - installer
# Run as Administrator:
#   powershell -ExecutionPolicy Bypass -File install.ps1
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$app  = Join-Path $env:LOCALAPPDATA 'Programs\RtxHdrWallpaper'
$cfg  = Join-Path $env:LOCALAPPDATA 'RtxHdrWallpaper'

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

$admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $admin) {
    Write-Host "Requesting administrator rights..."
    $args = '-NoProfile -ExecutionPolicy Bypass -File "' + $PSCommandPath + '"'
    try {
        Start-Process -FilePath 'powershell.exe' -ArgumentList $args -Verb RunAs | Out-Null
    } catch {
        Write-Host "[ERR] Elevation cancelled."
    }
    exit
}
$we = Find-WeDir
if (-not $we) { Write-Host "[ERR] Wallpaper Engine not found. Install the game first."; exit 1 }
Write-Host "[OK] Wallpaper Engine: $we"
if (-not $admin) { Write-Host "[WARN] not running as Administrator - copying into Program Files may fail" }

Get-Process RtxHdrPanel -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
Start-Sleep -Seconds 1
Write-Host "[1/4] Installing program files"
New-Item -ItemType Directory -Force $app | Out-Null
New-Item -ItemType Directory -Force $cfg | Out-Null
Copy-Item (Join-Path $here 'panel\RtxHdrPanel.exe') $app -Force
Copy-Item (Join-Path $here 'repair.ps1')   $app -Force
Copy-Item (Join-Path $here 'uninstall.ps1') $app -Force
Copy-Item (Join-Path $here 'README.md')     $app -Force -ErrorAction SilentlyContinue
Copy-Item (Join-Path $here 'THIRD_PARTY_NOTICES.md') $app -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force (Join-Path $app 'payload') | Out-Null
foreach ($n in @('dxgi.dll','nvngx_truehdr.dll')) {
    Copy-Item (Join-Path $here ('payload\' + $n)) (Join-Path $app 'payload') -Force
}

Write-Host "[2/4] Default config"
$cfgFile = Join-Path $cfg 'config.json'
if (-not (Exist $cfgFile)) {
@'
{
  "hdrEnabled": true,
  "vsrEnabled": false,
  "preset": 1,
  "contrast": 0.500,
  "saturation": 0.500,
  "middleGrayAuto": true,
  "middleGrayNits": 45,
  "peakAuto": true,
  "peakNits": 1260
}
'@ | Set-Content -LiteralPath $cfgFile -Encoding UTF8
}

Write-Host "[3/4] Installing proxy into game folder"
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $app 'repair.ps1')
if ($LASTEXITCODE -ne 0) { Write-Host "[ERR] proxy install failed"; exit 1 }

Write-Host "[4/4] Shortcuts and uninstall entry"
$ws = New-Object -ComObject WScript.Shell
$target = Join-Path $app 'RtxHdrPanel.exe'
$desktop = [Environment]::GetFolderPath('Desktop')
foreach ($lnkPath in @((Join-Path $desktop 'RTX HDR Wallpaper.lnk'),
                       (Join-Path $env:APPDATA 'Microsoft\Windows\Start Menu\Programs\RTX HDR Wallpaper.lnk'))) {
    try { $l = $ws.CreateShortcut($lnkPath); $l.TargetPath = $target; $l.WorkingDirectory = $app; $l.Save() } catch {}
}

$uninst = 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\RtxHdrWallpaper'
if ($admin) {
    New-Item -Path $uninst -Force | Out-Null
    Set-ItemProperty -Path $uninst -Name DisplayName     -Value 'RTX HDR for Wallpaper Engine'
    Set-ItemProperty -Path $uninst -Name DisplayVersion  -Value '1.1.0'
    Set-ItemProperty -Path $uninst -Name Publisher       -Value 'local'
    Set-ItemProperty -Path $uninst -Name InstallLocation -Value $app
    Set-ItemProperty -Path $uninst -Name UninstallString -Value ('powershell.exe -NoProfile -ExecutionPolicy Bypass -File "' + (Join-Path $app 'uninstall.ps1') + '"')
    Set-ItemProperty -Path $uninst -Name NoModify -Value 1 -Type DWord
    Set-ItemProperty -Path $uninst -Name NoRepair -Value 1 -Type DWord
} else {
    Write-Host "[WARN] no admin rights - skip 'Apps & features' entry"
}

Write-Host ""
Write-Host ""
Write-Host "[OPTIONAL] Antivirus note"
Write-Host "  This tool drops an unsigned dxgi.dll proxy into the game folder."
Write-Host "  If Windows Defender flags it, add an exclusion for:"
Write-Host "    $app"
Write-Host "    $we"
$addExcl = Read-Host "  Add Defender exclusions now? (y/N)"
if ($addExcl -match '^[yY]') {
    try {
        Add-MpPreference -ExclusionPath $app -ErrorAction Stop
        Add-MpPreference -ExclusionPath $we -ErrorAction SilentlyContinue
        Write-Host "  [OK] exclusions added"
    } catch { Write-Host "  [WARN] could not add exclusions: $($_.Exception.Message)" }
}

Write-Host "[DONE] Launch 'RTX HDR Wallpaper' from Desktop."
Write-Host "      Settings, post-processing, and per-wallpaper HDR toggles take effect live (within 500ms)."
