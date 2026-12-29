# RTX HDR for Wallpaper Engine v1.2.7 - installer
# Run as Administrator (or double-click "一键安装.bat"):
#   powershell -NoProfile -ExecutionPolicy Bypass -File install.ps1
param(
    [string]$WeDir = '',
    [switch]$NoPause
)

$ErrorActionPreference = 'Stop'
$Version = '1.2.7'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$app  = Join-Path $env:LOCALAPPDATA 'Programs\RtxHdrWallpaper'
$cfg  = Join-Path $env:LOCALAPPDATA 'RtxHdrWallpaper'
$logsDir = Join-Path $cfg 'logs'
$logFile = Join-Path $logsDir 'install.log'
$errCopy = Join-Path $here 'install-error.log'

function Exist([string]$p) {
    if ([string]::IsNullOrWhiteSpace($p)) { return $false }
    try { return (Test-Path -LiteralPath $p -ErrorAction Stop) } catch { return $false }
}

function Pause-IfInteractive {
    if (-not $NoPause) {
        Write-Host ""
        try { Read-Host "Press Enter to close this window" | Out-Null } catch {}
    }
}

$admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $admin) {
    Write-Host "Requesting administrator rights..."
    $argList = '-NoProfile -ExecutionPolicy Bypass -File "' + $PSCommandPath + '"'
    if (-not [string]::IsNullOrWhiteSpace($WeDir)) {
        $argList += ' -WeDir "' + $WeDir + '"'
    }
    if ($NoPause) { $argList += ' -NoPause' }
    try {
        Start-Process -FilePath 'powershell.exe' -ArgumentList $argList -Verb RunAs | Out-Null
    } catch {
        Write-Host "[ERR] Administrator elevation was cancelled or blocked: $($_.Exception.Message)"
        Pause-IfInteractive
    }
    exit
}

New-Item -ItemType Directory -Force $logsDir | Out-Null
$transcriptStarted = $false
try {
    Start-Transcript -Path $logFile -Append -Force | Out-Null
    $transcriptStarted = $true
} catch {}

function Write-Diagnostics {
    Write-Host "============================================================"
    Write-Host " RTX HDR for Wallpaper Engine v$Version Installer"
    Write-Host "============================================================"
    Write-Host "[INFO] Time         : $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')"
    Write-Host "[INFO] Script Dir   : $here"
    Write-Host "[INFO] Install Dir  : $app"
    Write-Host "[INFO] Data Dir     : $cfg"
    Write-Host "[INFO] User / Admin : $env:USERNAME / $admin"
    Write-Host "[INFO] PowerShell   : $($PSVersionTable.PSVersion)"
    try {
        $cv = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion' -ErrorAction Stop
        Write-Host "[INFO] Windows      : $($cv.ProductName) $($cv.DisplayVersion) (Build $($cv.CurrentBuildNumber).$($cv.UBR))"
    } catch {
        Write-Host "[INFO] Windows      : $([Environment]::OSVersion.VersionString)"
    }
    try {
        $gpus = Get-CimInstance Win32_VideoController -ErrorAction Stop
        foreach ($g in $gpus) {
            Write-Host "[INFO] GPU          : $($g.Name) | Driver=$($g.DriverVersion)"
        }
    } catch {}
    try {
        $sac = (Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\CI\Policy' -Name VerifiedAndReputablePolicyState -ErrorAction Stop).VerifiedAndReputablePolicyState
        if ($sac -eq 1) {
            Write-Host "[WARN] Smart App Control (SAC) is ON (state=1) - Windows may block unsigned dxgi.dll/EXE!"
        } else {
            Write-Host "[INFO] Smart App Control state: $sac"
        }
    } catch {}
}

function Find-WeDir {
    param([string]$Hint)
    if (-not [string]::IsNullOrWhiteSpace($Hint)) {
        $h = $Hint.Trim('"').TrimEnd('\')
        if (Exist ([System.IO.Path]::Combine($h, 'wallpaper64.exe'))) { return $h }
        if (Exist ([System.IO.Path]::Combine($h, 'wallpaper32.exe'))) { return $h }
    }
    $libs = New-Object System.Collections.Generic.List[string]
    foreach ($regPath in @(
        'HKCU:\Software\Valve\Steam',
        'HKLM:\SOFTWARE\WOW6432Node\Valve\Steam',
        'HKLM:\SOFTWARE\Valve\Steam'
    )) {
        try {
            $props = Get-ItemProperty $regPath -ErrorAction Stop
            foreach ($propName in @('SteamPath','InstallPath')) {
                $val = $props.$propName
                if ($val -and (Exist $val)) { [void]$libs.Add(($val -replace '/','\')) }
            }
        } catch {}
    }
    $readyDrives = @()
    try {
        $readyDrives = @([System.IO.DriveInfo]::GetDrives() | Where-Object { $_.IsReady } | ForEach-Object { $_.Name.TrimEnd('\') })
    } catch {
        $readyDrives = @('C:')
    }
    foreach ($driveRoot in $readyDrives) {
        foreach ($sub in @('Steam', 'Program Files (x86)\Steam', 'Program Files\Steam', 'SteamLibrary', 'Games\Steam')) {
            $p = [System.IO.Path]::Combine($driveRoot + '\', $sub)
            if (Exist ([System.IO.Path]::Combine($p, 'steamapps\libraryfolders.vdf'))) { [void]$libs.Add($p) }
            elseif (Exist ([System.IO.Path]::Combine($p, 'steamapps\common\wallpaper_engine\wallpaper64.exe'))) { [void]$libs.Add($p) }
        }
    }
    $snapshot = @($libs | Select-Object -Unique)
    foreach ($l in $snapshot) {
        $vdf = [System.IO.Path]::Combine($l, 'steamapps\libraryfolders.vdf')
        if (Exist $vdf) {
            try {
                $txt = Get-Content -LiteralPath $vdf -Raw -ErrorAction Stop
                foreach ($m in [regex]::Matches($txt, '"path"\s+"([^"]+)"')) {
                    $p = $m.Groups[1].Value -replace '\\\\','\'
                    if ($p) { [void]$libs.Add($p) }
                }
            } catch {}
        }
    }
    foreach ($l in ($libs | Select-Object -Unique)) {
        $cand = [System.IO.Path]::Combine($l, 'steamapps\common\wallpaper_engine')
        if (Exist ([System.IO.Path]::Combine($cand, 'wallpaper64.exe'))) { return $cand }
        if (Exist ([System.IO.Path]::Combine($cand, 'wallpaper32.exe'))) { return $cand }
    }
    return $null
}

$failed = $false
try {
    Write-Diagnostics

    # Verify extracted package integrity first (catches running inside a ZIP preview)
    $requiredFiles = @(
        (Join-Path $here 'panel\RtxHdrPanel.exe'),
        (Join-Path $here 'repair.ps1'),
        (Join-Path $here 'uninstall.ps1'),
        (Join-Path $here 'payload\dxgi.dll'),
        (Join-Path $here 'payload\nvngx_truehdr.dll')
    )
    $missing = @($requiredFiles | Where-Object { -not (Exist $_) })
    if ($missing.Count -gt 0) {
        Write-Host "[ERR] Package files are missing:"
        foreach ($m in $missing) { Write-Host "      - $m" }
        Write-Host "[HINT] Please extract the entire ZIP archive to a normal folder first (do NOT run inside the ZIP)."
        Write-Host "[HINT] Also check Windows Security / Antivirus Protection History in case dxgi.dll was quarantined."
        throw "Incomplete installation package ($($missing.Count) file(s) missing)."
    }

    $we = Find-WeDir -Hint $WeDir
    if (-not $we -and -not $NoPause) {
        Write-Host "[WARN] Could not auto-detect Wallpaper Engine from Steam libraries."
        $manual = Read-Host "Paste your wallpaper_engine folder path (e.g. D:\SteamLibrary\steamapps\common\wallpaper_engine), or press Enter to cancel"
        if (-not [string]::IsNullOrWhiteSpace($manual)) {
            $we = Find-WeDir -Hint $manual
        }
    }
    if (-not $we) {
        throw "Wallpaper Engine not found. Install Wallpaper Engine via Steam first, or pass -WeDir `"<path>`"."
    }
    Write-Host "[OK] Wallpaper Engine: $we"

    Get-Process RtxHdrPanel -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
    Start-Sleep -Seconds 1

    Write-Host "[1/4] Installing program files"
    New-Item -ItemType Directory -Force $app | Out-Null
    New-Item -ItemType Directory -Force $cfg | Out-Null
    New-Item -ItemType Directory -Force $logsDir | Out-Null
    Copy-Item -LiteralPath (Join-Path $here 'panel\RtxHdrPanel.exe') -Destination $app -Force
    Copy-Item -LiteralPath (Join-Path $here 'repair.ps1')           -Destination $app -Force
    Copy-Item -LiteralPath (Join-Path $here 'uninstall.ps1')        -Destination $app -Force
    Copy-Item -LiteralPath (Join-Path $here 'README.md')            -Destination $app -Force -ErrorAction SilentlyContinue
    Copy-Item -LiteralPath (Join-Path $here 'THIRD_PARTY_NOTICES.md') -Destination $app -Force -ErrorAction SilentlyContinue
    New-Item -ItemType Directory -Force (Join-Path $app 'payload') | Out-Null
    foreach ($n in @('dxgi.dll','nvngx_truehdr.dll')) {
        Copy-Item -LiteralPath (Join-Path $here ('payload\' + $n)) -Destination (Join-Path $app 'payload') -Force
    }
    try { icacls (Join-Path $app 'RtxHdrPanel.exe') /setintegritylevel Medium | Out-Null } catch {}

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
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $app 'repair.ps1') -WeDir $we -NoPause
    if ($LASTEXITCODE -ne 0) {
        throw "repair.ps1 exited with code $LASTEXITCODE (see $logsDir\repair.log for details)."
    }

    Write-Host "[4/4] Shortcuts and uninstall entry"
    $ws = New-Object -ComObject WScript.Shell
    $target = Join-Path $app 'RtxHdrPanel.exe'
    $desktop = [Environment]::GetFolderPath('Desktop')
    foreach ($lnkPath in @((Join-Path $desktop 'RTX HDR Wallpaper.lnk'),
                           (Join-Path $env:APPDATA 'Microsoft\Windows\Start Menu\Programs\RTX HDR Wallpaper.lnk'))) {
        try { $l = $ws.CreateShortcut($lnkPath); $l.TargetPath = $target; $l.WorkingDirectory = $app; $l.Save() } catch {}
    }

    $uninst = 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\RtxHdrWallpaper'
    New-Item -Path $uninst -Force | Out-Null
    Set-ItemProperty -Path $uninst -Name DisplayName     -Value 'RTX HDR for Wallpaper Engine'
    Set-ItemProperty -Path $uninst -Name DisplayVersion  -Value $Version
    Set-ItemProperty -Path $uninst -Name Publisher       -Value 'local'
    Set-ItemProperty -Path $uninst -Name InstallLocation -Value $app
    Set-ItemProperty -Path $uninst -Name UninstallString -Value ('powershell.exe -NoProfile -ExecutionPolicy Bypass -File "' + (Join-Path $app 'uninstall.ps1') + '"')
    Set-ItemProperty -Path $uninst -Name NoModify -Value 1 -Type DWord
    Set-ItemProperty -Path $uninst -Name NoRepair -Value 1 -Type DWord

    Write-Host ""
    Write-Host "[OPTIONAL] Antivirus note"
    Write-Host "  This tool drops an unsigned dxgi.dll proxy into the game folder."
    Write-Host "  If Windows Defender flags it, add an exclusion for:"
    Write-Host "    $app"
    Write-Host "    $we"
    if (-not $NoPause) {
        $addExcl = Read-Host "  Add Defender exclusions now? (y/N)"
        if ($addExcl -match '^[yY]') {
            try {
                Add-MpPreference -ExclusionPath $app -ErrorAction Stop
                Add-MpPreference -ExclusionPath $we -ErrorAction SilentlyContinue
                Write-Host "  [OK] exclusions added"
            } catch { Write-Host "  [WARN] could not add exclusions: $($_.Exception.Message)" }
        }
    }

    Write-Host ""
    Write-Host "[DONE] Installed RTX HDR for Wallpaper Engine v$Version."
    Write-Host "       Launch 'RTX HDR Wallpaper' from Desktop."
    Write-Host "       Install log saved to: $logFile"
} catch {
    $failed = $true
    Write-Host ""
    Write-Host "[ERR] Installation failed: $($_.Exception.Message)" -ForegroundColor Red
    if ($_.InvocationInfo -and $_.InvocationInfo.PositionMessage) {
        Write-Host "[ERR] Location: $($_.InvocationInfo.PositionMessage.Trim())"
    }
    Write-Host "[INFO] Full log saved to: $logFile"
} finally {
    if ($transcriptStarted) {
        try { Stop-Transcript | Out-Null } catch {}
    }
    if ($failed) {
        try {
            if (Exist $logFile) {
                Copy-Item -LiteralPath $logFile -Destination $errCopy -Force
                Write-Host "[INFO] Also copied error log to: $errCopy"
            }
        } catch {}
    }
    Pause-IfInteractive
}

if ($failed) { exit 1 }
