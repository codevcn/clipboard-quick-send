param(
    [switch]$SkipEmulatorLaunch,
    [string]$DeviceSerial
)

$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent $PSScriptRoot
$androidDir = Join-Path $repoRoot 'apps\android'
$adbExe = Join-Path $env:ANDROID_HOME 'platform-tools\adb.exe'
$androidCli = Join-Path $env:USERPROFILE '.android\bin\android-cli.exe'

$gradleBat = $null
$gradlew = Join-Path $androidDir 'gradlew.bat'
if (Test-Path $gradlew) {
    $gradleBat = $gradlew
} else {
    $cachedGradle = Get-ChildItem "$env:USERPROFILE\.gradle\wrapper\dists\gradle-8.13-bin" -Recurse -Filter 'gradle.bat' -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty FullName
    if ($cachedGradle) {
        $gradleBat = $cachedGradle
    } else {
        $cmd = Get-Command gradle -ErrorAction SilentlyContinue
        if ($cmd) { $gradleBat = $cmd.Source }
    }
}
if (-not $gradleBat) {
    throw 'Gradle 8.13 or gradlew.bat not found.'
}

Write-Host "Using Gradle: $gradleBat"
Push-Location $androidDir
& $gradleBat testDebugUnitTest assembleDebug --no-daemon
$buildCode = $LASTEXITCODE
Pop-Location
if ($buildCode -ne 0) { exit $buildCode }

if (-not (Test-Path $adbExe)) {
    throw "adb.exe not found at $adbExe"
}

$devices = & $adbExe devices | Select-String '\tdevice$' | ForEach-Object { ($_ -split '\t')[0] }
if (-not $DeviceSerial) {
    if ($devices.Count -gt 0) {
        $DeviceSerial = $devices[0]
    } elseif (-not $SkipEmulatorLaunch -and (Test-Path $androidCli)) {
        Write-Host 'No device attached; checking/creating AVD via android-cli...'
        $avds = & $androidCli --sdk="$env:ANDROID_HOME" emulator list
        if (-not ($avds -match '\S')) {
            & $androidCli --sdk="$env:ANDROID_HOME" emulator create medium_phone
            $avds = & $androidCli --sdk="$env:ANDROID_HOME" emulator list
        }
        $firstAvd = ($avds | Where-Object { $_ -match '\S' } | Select-Object -First 1).Trim()
        if ($firstAvd) {
            Write-Host "Starting emulator: $firstAvd"
            & $androidCli --sdk="$env:ANDROID_HOME" emulator start $firstAvd
            $devices = & $adbExe devices | Select-String '\tdevice$' | ForEach-Object { ($_ -split '\t')[0] }
            if ($devices.Count -gt 0) { $DeviceSerial = $devices[0] }
        }
    }
}

if (-not $DeviceSerial) {
    Write-Warning 'No online Android device/emulator available. Build and unit tests succeeded; skipping device install.'
    exit 0
}

$pocApk = Join-Path $androidDir 'poc-app\build\outputs\apk\debug\poc-app-debug.apk'
$targetApk = Join-Path $androidDir 'paste-target\build\outputs\apk\debug\paste-target-debug.apk'

Write-Host "Installing APKs on $DeviceSerial..."
& $adbExe -s $DeviceSerial install -r $pocApk
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& $adbExe -s $DeviceSerial install -r $targetApk
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host 'Both APKs installed successfully. Ready for interactive/adb Phase 0 verification.'
