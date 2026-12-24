$ErrorActionPreference = 'Stop'
$app = Split-Path -Parent $MyInvocation.MyCommand.Path
$payload = $app + '\payload'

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

$we = Find-WeDir
if (-not $we) { Write-Host "[ERR] Wallpaper Engine not found"; exit 1 }
Write-Host "[OK] Wallpaper Engine: $we"

$needed = @('dxgi.dll','nvngx_truehdr.dll')
foreach ($n in $needed) {
    if (-not (Exist ($payload + '\' + $n))) { Write-Host "[ERR] payload missing $n"; exit 1 }
}

Get-Process wallpaper64, wallpaperui -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
Start-Sleep -Seconds 2

$proxy  = $we + '\dxgi.dll'
$backup = $we + '\dxgi.dll.original'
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
    Copy-Item -LiteralPath ($payload + '\' + $n) -Destination ($we + '\' + $n) -Force
    Write-Host "[OK] installed $n"
}
Write-Host "[DONE]"
