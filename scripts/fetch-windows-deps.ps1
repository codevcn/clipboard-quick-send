$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent $PSScriptRoot
$cacheDir = Join-Path $env:USERPROFILE '.cache\clipqs'
$thirdParty = Join-Path $repoRoot 'apps\windows\third_party'
New-Item -ItemType Directory -Force -Path $cacheDir, $thirdParty | Out-Null

# 1. Nayuki QR Code Generator (MIT, C++)
$qrDir = Join-Path $thirdParty 'qrcodegen'
New-Item -ItemType Directory -Force -Path $qrDir | Out-Null
$qrHpp = Join-Path $qrDir 'qrcodegen.hpp'
$qrCpp = Join-Path $qrDir 'qrcodegen.cpp'
$qrLic = Join-Path $qrDir 'LICENSE.txt'
if (-not (Test-Path $qrHpp)) {
    Write-Host 'Downloading Nayuki QR-Code-generator...'
    curl.exe -fsSL 'https://raw.githubusercontent.com/nayuki/QR-Code-generator/master/cpp/qrcodegen.hpp' -o $qrHpp
    curl.exe -fsSL 'https://raw.githubusercontent.com/nayuki/QR-Code-generator/master/cpp/qrcodegen.cpp' -o $qrCpp
    curl.exe -fsSL 'https://raw.githubusercontent.com/nayuki/QR-Code-generator/master/Readme.markdown' -o $qrLic
}

# 2. Boost 1.90.0 (CMake source archive, cached outside repo)
$boostArchive = Join-Path $cacheDir 'boost-1.90.0-cmake.tar.xz'
$boostDir = Join-Path $cacheDir 'boost-1.90.0'
if (-not (Test-Path (Join-Path $boostDir 'CMakeLists.txt'))) {
    if (-not (Test-Path $boostArchive)) {
        Write-Host 'Downloading Boost 1.90.0 CMake release...'
        curl.exe -fL 'https://github.com/boostorg/boost/releases/download/boost-1.90.0/boost-1.90.0-cmake.tar.xz' -o $boostArchive
    }
    Write-Host 'Extracting Boost 1.90.0...'
    tar -xf $boostArchive -C $cacheDir
}

# 3. libwebp v1.5.0 (cached outside repo, built statically via CMake)
$webpArchive = Join-Path $cacheDir 'libwebp-1.5.0.tar.gz'
$webpDir = Join-Path $cacheDir 'libwebp-1.5.0'
if (-not (Test-Path (Join-Path $webpDir 'CMakeLists.txt'))) {
    if (-not (Test-Path $webpArchive)) {
        Write-Host 'Downloading libwebp 1.5.0...'
        curl.exe -fL 'https://github.com/webmproject/libwebp/archive/refs/tags/v1.5.0.tar.gz' -o $webpArchive
    }
    Write-Host 'Extracting libwebp 1.5.0...'
    tar -xzf $webpArchive -C $cacheDir
}

# 4. nlohmann/json 3.12.0 single header fallback (cached if system header unavailable)
$jsonDir = Join-Path $cacheDir 'nlohmann_include\nlohmann'
New-Item -ItemType Directory -Force -Path $jsonDir | Out-Null
$jsonHpp = Join-Path $jsonDir 'json.hpp'
if (-not (Test-Path $jsonHpp)) {
    Write-Host 'Downloading nlohmann/json 3.12.0 single header...'
    curl.exe -fL 'https://github.com/nlohmann/json/releases/download/v3.12.0/json.hpp' -o $jsonHpp
}

Write-Host "Windows dependencies ready:"
Write-Host "  Boost:    $boostDir"
Write-Host "  libwebp:  $webpDir"
Write-Host "  json.hpp: $jsonDir"
Write-Host "  qrcodegen:$qrDir"
