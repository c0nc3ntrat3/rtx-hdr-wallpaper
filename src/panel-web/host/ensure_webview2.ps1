# Prepare the WebView2 SDK (NuGet 1.0.4402.50) into the local .build-cache directory.
# Downloads only when the static headers and x64 import library are missing.
$ErrorActionPreference = 'Stop'
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

$version = '1.0.4402.50'
$repoRoot = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $PSScriptRoot))
$cacheDir = Join-Path (Join-Path (Join-Path $repoRoot '.build-cache') 'webview2') $version
$header = Join-Path $cacheDir 'build\native\include\WebView2.h'
$lib = Join-Path $cacheDir 'build\native\x64\WebView2LoaderStatic.lib'

if ((Test-Path -LiteralPath $header) -and (Test-Path -LiteralPath $lib)) {
    exit 0
}

$url = "https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/$version/microsoft.web.webview2.$version.nupkg"
New-Item -ItemType Directory -Path $cacheDir -Force | Out-Null
$zipPath = Join-Path $cacheDir 'sdk.zip'
$proxyUrl = $env:HTTPS_PROXY
if ([string]::IsNullOrWhiteSpace($proxyUrl)) { $proxyUrl = $env:HTTP_PROXY }

$useLocalProxy = $false
if ([string]::IsNullOrWhiteSpace($proxyUrl)) {
    try {
        $client = New-Object System.Net.Sockets.TcpClient
        $iar = $client.BeginConnect('127.0.0.1', 7877, $null, $null)
        $useLocalProxy = $iar.AsyncWaitHandle.WaitOne(400, $false)
        if ($useLocalProxy) { $client.EndConnect($iar) }
        $client.Close()
    } catch {
        $useLocalProxy = $false
    }
    if ($useLocalProxy) { $proxyUrl = 'http://127.0.0.1:7877' }
}

try {
    if (-not [string]::IsNullOrWhiteSpace($proxyUrl)) {
        Write-Host "[webview2] downloading SDK via proxy $proxyUrl"
        $proxy = New-Object System.Net.WebProxy($proxyUrl)
        $wc = New-Object System.Net.WebClient
        $wc.Proxy = $proxy
        try {
            $wc.DownloadFile($url, $zipPath)
        } finally {
            $wc.Dispose()
        }
    } else {
        Write-Host '[webview2] downloading SDK directly'
        Invoke-WebRequest -Uri $url -OutFile $zipPath -UseBasicParsing
    }
    Expand-Archive -LiteralPath $zipPath -DestinationPath $cacheDir -Force
    Remove-Item -LiteralPath $zipPath -Force -ErrorAction SilentlyContinue
} catch {
    Write-Error "[webview2] failed to prepare SDK: $_"
    exit 1
}

if (-not ((Test-Path -LiteralPath $header) -and (Test-Path -LiteralPath $lib))) {
    Write-Error "[webview2] SDK archive did not contain the expected header and static library"
    exit 1
}
exit 0
