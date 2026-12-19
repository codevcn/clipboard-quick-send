$ErrorActionPreference = "Stop"

$repoRoot = Split-Path -Parent $PSScriptRoot
$adb = "D:\Programs-ver-Later\Android\platform-tools\adb.exe"
$serial = "R58M48142LT"
$harnessExe = Join-Path $repoRoot "apps\windows\build\clipqs_lan_harness.exe"
$debugApk = Join-Path $repoRoot "apps\android\app\build\outputs\apk\debug\app-debug.apk"
$testApk = Join-Path $repoRoot "apps\android\app\build\outputs\apk\androidTest\debug\app-debug-androidTest.apk"
$evidenceDir = Join-Path $repoRoot "evidence\benchmark"
$testEvDir = Join-Path $repoRoot "evidence\test-results"
New-Item -ItemType Directory -Force -Path $evidenceDir, $testEvDir | Out-Null

$harnessOutLog = Join-Path $testEvDir "lan_harness_stdout.log"
$harnessErrLog = Join-Path $testEvDir "lan_harness_stderr.log"

$savedPath = $env:PATH
$env:PATH = "D:\Programs-ver-Later\msys64\ucrt64\bin;$env:PATH"

$proc = $null
try {
    & $adb -s $serial wait-for-device | Out-Null
    & $adb -s $serial shell svc power stayon usb | Out-Null
    & $adb -s $serial shell input keyevent 82 | Out-Null

    $proc = Start-Process -FilePath $harnessExe `
        -ArgumentList "--tls-port", "48721", "--ctrl-port", "48722" `
        -RedirectStandardOutput $harnessOutLog `
        -RedirectStandardError $harnessErrLog `
        -PassThru

    $ready = $false
    for ($i = 0; $i -lt 40; $i++) {
        Start-Sleep -Milliseconds 250
        if (Test-Path $harnessOutLog) {
            $txt = Get-Content $harnessOutLog -Raw -ErrorAction SilentlyContinue
            if ($txt -match "LAN_HARNESS_READY") {
                Write-Host $txt.Trim()
                $ready = $true
                break
            }
        }
        if ($proc.HasExited) {
            throw "LAN harness exited early with code $($proc.ExitCode)"
        }
    }
    if (-not $ready) {
        throw "Timed out waiting for LAN_HARNESS_READY"
    }

    & $adb -s $serial reverse tcp:48722 tcp:48722 | Out-Null
    & $adb -s $serial install -r $debugApk | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "Failed installing debug APK" }
    & $adb -s $serial install -r $testApk | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "Failed installing androidTest APK" }

    Write-Host "Running DeviceE2eAndReliabilityTest over real Wi-Fi LAN..."
    $instOut = & $adb -s $serial shell am instrument -w -r `
        -e class com.clipquicksend.app.DeviceE2eAndReliabilityTest `
        com.clipquicksend.app.debug.test/androidx.test.runner.AndroidJUnitRunner 2>&1
    $instJoined = $instOut -join "`n"
    $instJoined | Out-File -Encoding utf8 (Join-Path $testEvDir "sm_a505f_lan_e2e_r5.log")
    $instJoined
    if ($LASTEXITCODE -ne 0 -or ($instJoined -notmatch "OK \(2 tests\)")) {
        throw "Instrumented E2E/Reliability test failed or did not report OK (2 tests)!"
    }

    $remoteCsv = "/sdcard/Android/data/com.clipquicksend.app.debug/files/clipqs_lan_bench.csv"
    & $adb -s $serial pull $remoteCsv (Join-Path $evidenceDir "sm_a505f_wifi_lan_bench.csv") | Out-Null
    $remoteC35 = "/sdcard/Android/data/com.clipquicksend.app.debug/files/clipqs_c35_transfers_r5.csv"
    & $adb -s $serial pull $remoteC35 (Join-Path $testEvDir "c35_transfers_r5.csv") | Out-Null
    $remoteMetrics = "/sdcard/Android/data/com.clipquicksend.app.debug/files/clipqs_e2e_metrics_r5.txt"
    & $adb -s $serial pull $remoteMetrics (Join-Path $testEvDir "sm_a505f_e2e_metrics_r5.txt") | Out-Null
    Write-Host "[PASS] Pulled Wi-Fi LAN benchmark CSV, C35 CSV, and E2E metrics!"
} finally {
    $env:PATH = $savedPath
    & $adb -s $serial reverse --remove tcp:48722 2>$null | Out-Null
    try {
        $client = New-Object System.Net.Sockets.TcpClient("127.0.0.1", 48722)
        $writer = New-Object System.IO.StreamWriter($client.GetStream())
        $writer.AutoFlush = $true
        $writer.WriteLine('{"cmd":"quit"}')
        $client.Close()
    } catch {}
    if ($proc -and -not $proc.HasExited) {
        $proc.WaitForExit(3000) | Out-Null
        if (-not $proc.HasExited) {
            Stop-Process -Id $proc.Id -Force
        }
    }
}
