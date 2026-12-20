$ErrorActionPreference = "Stop"

$repoRoot = Split-Path -Parent $PSScriptRoot
$winBuild = Join-Path $repoRoot "apps\windows\build"
$exeSrc = Join-Path $winBuild "ClipboardQuickSend.exe"
$onedir = Join-Path $repoRoot "apps\windows\dist\onedir"
$licensesOut = Join-Path $onedir "licenses"
$msysBin = "D:\Programs-ver-Later\msys64\ucrt64\bin"

if (-not (Test-Path $exeSrc)) {
    throw "Missing built binary: $exeSrc"
}

if (Test-Path $onedir) {
    Remove-Item -Recurse -Force $onedir
}
New-Item -ItemType Directory -Force -Path $onedir, $licensesOut | Out-Null

Copy-Item -Path $exeSrc -Destination (Join-Path $onedir "ClipboardQuickSend.exe") -Force

$runtimeDlls = @(
    "libcrypto-3-x64.dll",
    "libssl-3-x64.dll",
    "libstdc++-6.dll",
    "libgcc_s_seh-1.dll",
    "libwinpthread-1.dll"
)
foreach ($dll in $runtimeDlls) {
    $src = Join-Path $msysBin $dll
    if (-not (Test-Path $src)) {
        throw "Required runtime DLL not found: $src"
    }
    Copy-Item -Path $src -Destination (Join-Path $onedir $dll) -Force
}

Copy-Item -Path (Join-Path $repoRoot "installer\THIRD_PARTY_LICENSES.txt") -Destination (Join-Path $onedir "THIRD_PARTY_LICENSES.txt") -Force
Copy-Item -Path (Join-Path $repoRoot "apps\windows\third_party\qrcodegen\LICENSE.txt") -Destination (Join-Path $licensesOut "qrcodegen-LICENSE.txt") -Force

$webpLic = "$env:USERPROFILE\.cache\clipqs\libwebp-1.5.0\COPYING"
if (Test-Path $webpLic) {
    Copy-Item -Path $webpLic -Destination (Join-Path $licensesOut "libwebp-COPYING.txt") -Force
}
$boostLic = "$env:USERPROFILE\.cache\clipqs\boost-1.90.0\LICENSE_1_0.txt"
if (Test-Path $boostLic) {
    Copy-Item -Path $boostLic -Destination (Join-Path $licensesOut "boost-LICENSE_1_0.txt") -Force
}

# Clean-PATH smoke test: verify ClipboardQuickSend.exe launches cleanly with only System32 on PATH
$savedPath = $env:PATH
try {
    Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public static class ClipQsWin32Close {
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern IntPtr FindWindow(string lpClassName, string lpWindowName);
    [DllImport("user32.dll")]
    public static extern bool PostMessage(IntPtr hWnd, uint Msg, IntPtr wParam, IntPtr lParam);
}
"@ -ErrorAction SilentlyContinue
    $env:PATH = "$env:SystemRoot\System32;$env:SystemRoot"
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    $proc = Start-Process -FilePath (Join-Path $onedir "ClipboardQuickSend.exe") -ArgumentList "--minimized" -PassThru
    $hwnd = [IntPtr]::Zero
    while ($sw.ElapsedMilliseconds -lt 5000) {
        if ($proc.HasExited) {
            throw "Clean-PATH smoke test failed: process exited early with code $($proc.ExitCode)"
        }
        $hwnd = [ClipQsWin32Close]::FindWindow("ClipQS_MainWindowClass", [NullString]::Value)
        if ($hwnd -ne [IntPtr]::Zero) { break }
        Start-Sleep -Milliseconds 50
    }
    if ($hwnd -eq [IntPtr]::Zero) {
        Stop-Process -Id $proc.Id -Force
        throw "Clean-PATH smoke test failed: ClipQS_MainWindowClass window not found within 5s"
    }
    # WM_COMMAND = 0x0111, kTrayCmdExit = 40005
    [ClipQsWin32Close]::PostMessage($hwnd, 0x0111, [IntPtr]40005, [IntPtr]::Zero) | Out-Null
    $proc.WaitForExit(12000) | Out-Null
    if (-not $proc.HasExited -or $proc.ExitCode -ne 0) {
        if (-not $proc.HasExited) { Stop-Process -Id $proc.Id -Force }
        throw "Clean-PATH smoke test failed: process did not exit cleanly with code 0"
    }
    Write-Host "[PASS] Clean-PATH smoke test: startup=$($sw.ElapsedMilliseconds)ms, hwnd=$hwnd, clean exit=0!"
} finally {
    $env:PATH = $savedPath
}

$iscc = "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe"
if (-not (Test-Path $iscc)) {
    throw "ISCC.exe not found at $iscc"
}
& $iscc (Join-Path $repoRoot "installer\ClipboardQuickSend.iss")
if ($LASTEXITCODE -ne 0) {
    throw "ISCC compilation failed with exit code $LASTEXITCODE"
}

Get-ChildItem (Join-Path $repoRoot "installer\dist\*.exe") | Select-Object FullName, Length
