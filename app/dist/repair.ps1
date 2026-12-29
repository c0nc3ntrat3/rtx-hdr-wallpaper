# RTX HDR for Wallpaper Engine v1.2.7 - proxy repair / deploy script
param(
    [string]$WeDir = '',
    [switch]$NoPause
)

$ErrorActionPreference = 'Stop'
$app = Split-Path -Parent $MyInvocation.MyCommand.Path
$payload = Join-Path $app 'payload'
$logsDir = Join-Path $env:LOCALAPPDATA 'RtxHdrWallpaper\logs'
$logFile = Join-Path $logsDir 'repair.log'

$admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $admin) {
    Write-Host "Requesting administrator rights for repair..."
    $argList = '-NoProfile -ExecutionPolicy Bypass -File "' + $PSCommandPath + '"'
    if (-not [string]::IsNullOrWhiteSpace($WeDir)) {
        $argList += ' -WeDir "' + $WeDir + '"'
    }
    if ($NoPause) { $argList += ' -NoPause' }
    try {
        $proc = Start-Process -FilePath 'powershell.exe' -ArgumentList $argList -Verb RunAs -PassThru -Wait
        exit $proc.ExitCode
    } catch {
        Write-Host "[ERR] Administrator elevation was cancelled or blocked: $($_.Exception.Message)"
        if (-not $NoPause) {
            try { Read-Host "Press Enter to close" | Out-Null } catch {}
        }
        exit 1
    }
}

function Exist([string]$p) {
    if ([string]::IsNullOrWhiteSpace($p)) { return $false }
    try { return (Test-Path -LiteralPath $p -ErrorAction Stop) } catch { return $false }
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

New-Item -ItemType Directory -Force $logsDir | Out-Null
$transcriptStarted = $false
try {
    Start-Transcript -Path $logFile -Append -Force | Out-Null
    $transcriptStarted = $true
} catch {}

$failed = $false
try {
    Write-Host "[INFO] repair.ps1 started at $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss') | app=$app"

    $we = Find-WeDir -Hint $WeDir
    if (-not $we) { throw "Wallpaper Engine not found. Pass -WeDir `"<path>`" or verify Steam library." }
    Write-Host "[OK] Wallpaper Engine: $we"

    $needed = @('dxgi.dll','nvngx_truehdr.dll')
    foreach ($n in $needed) {
        $src = Join-Path $payload $n
        if (-not (Exist $src)) {
            throw "payload missing $n ($src). Check if Antivirus / Windows Defender quarantined it."
        }
    }

    $weProcs = @('wallpaper64', 'wallpaper32', 'wallpaperui', 'ui32', 'webwallpaper32')
    Get-Process -Name $weProcs -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
    Start-Sleep -Seconds 2

    $proxy  = Join-Path $we 'dxgi.dll'
    $backup = Join-Path $we 'dxgi.dll.original'
    if ((Exist $proxy) -and -not (Exist $backup)) {
        $size = (Get-Item -LiteralPath $proxy).Length
        if ($size -gt 1000000) {
            Copy-Item -LiteralPath $proxy -Destination $backup -Force
            Write-Host "[OK] backed up original dxgi.dll"
        } else {
            Write-Host "[SKIP] existing dxgi.dll looks like our proxy, not backing up"
        }
    }

    foreach ($n in $needed) {
        $src = Join-Path $payload $n
        $dst = Join-Path $we $n
        try {
            Copy-Item -LiteralPath $src -Destination $dst -Force
            Write-Host "[OK] installed $n"
        } catch {
            Write-Host "[ERR] Failed copying $n -> $dst : $($_.Exception.Message)"
            Write-Host "[HINT] Possible causes:"
            Write-Host "       1) Wallpaper Engine is still running and locking dxgi.dll (close WE from tray completely);"
            Write-Host "       2) Windows Defender / Smart App Control / third-party AV blocked the unsigned DLL;"
            Write-Host "       3) Insufficient permissions on $we (run PowerShell as Administrator)."
            throw
        }
    }
    Write-Host "[DONE] Repair log saved to: $logFile"
} catch {
    $failed = $true
    Write-Host "[ERR] Repair failed: $($_.Exception.Message)" -ForegroundColor Red
    Write-Host "[INFO] Full log saved to: $logFile"
} finally {
    if ($transcriptStarted) {
        try { Stop-Transcript | Out-Null } catch {}
    }
    if (-not $NoPause -and $failed) {
        try { Read-Host "Press Enter to close" | Out-Null } catch {}
    }
}

if ($failed) { exit 1 }
