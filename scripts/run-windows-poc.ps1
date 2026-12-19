$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent $PSScriptRoot
$winDir = Join-Path $repoRoot 'apps\windows'
$buildDir = Join-Path $winDir 'build'

$cmakeExe = (Get-Command cmake -ErrorAction SilentlyContinue).Source
if (-not $cmakeExe) {
    $sdkCmake = Join-Path $env:ANDROID_HOME 'cmake\3.22.1\bin\cmake.exe'
    if (Test-Path $sdkCmake) { $cmakeExe = $sdkCmake }
}
if (-not $cmakeExe) {
    throw 'CMake not found on PATH or ANDROID_HOME.'
}

$ninjaExe = (Get-Command ninja -ErrorAction SilentlyContinue).Source
if (-not $ninjaExe) {
    $sdkNinja = Join-Path $env:ANDROID_HOME 'cmake\3.22.1\bin\ninja.exe'
    if (Test-Path $sdkNinja) {
        $ninjaExe = $sdkNinja
        $env:PATH = (Split-Path $sdkNinja) + ';' + $env:PATH
    }
}

$hasCl = $null -ne (Get-Command cl -ErrorAction SilentlyContinue)
if (-not $hasCl) {
    $ucrtBin = 'D:\Programs-ver-Later\msys64\ucrt64\bin'
    if (Test-Path (Join-Path $ucrtBin 'g++.exe')) {
        $env:PATH = "$ucrtBin;$env:PATH"
        $env:CXX = (Join-Path $ucrtBin 'g++.exe')
        $env:CC = (Join-Path $ucrtBin 'gcc.exe')
        Write-Host "Using MSYS2 UCRT64 toolchain: $env:CXX"
    } else {
        throw 'Neither MSVC (cl.exe) nor MSYS2 UCRT64 g++ found.'
    }
} else {
    Write-Host 'Using MSVC toolchain.'
}

$generatorArgs = @()
if ($ninjaExe) {
    $generatorArgs = @('-G', 'Ninja')
}

& $cmakeExe -S $winDir -B $buildDir @generatorArgs
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

& $cmakeExe --build $buildDir
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host "`n=== Running Windows Clipboard PoC Tests ==="
& (Join-Path $buildDir 'clip_poc_tests.exe')
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
