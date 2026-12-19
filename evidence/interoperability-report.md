# Clipboard Quick Send v1.0.0 — Interoperability Report (Round 5 + Post-R5 Verification)

## 1. Automated Live Release Interoperability (`evidence/logs/live_release_interop_r5.log`)
Verified end-to-end between the final signed R8 Android Release APK (`com.clipquicksend.app`, `2,242,525` B, SHA-256 `8bc9266dab695c319fbb326977b2a0d2ba3ea454d7b34319b702031df5216fdd`) on **Samsung SM-A505F (Android 11 / API 30)** and the unchanged OpenSSL `3.6.5` packaged Windows `onedir` executable (`apps/windows/dist/onedir/ClipboardQuickSend.exe`, `26,539,533` B, SHA-256 `2798856c479f18d7e8dcde9d2bf9f7f89a1085f4c7784d22bcc5b437d02a782f`):

| Flow | Client / Target App | Method & Observed Evidence | Result |
| :--- | :--- | :--- | :---: |
| Pairing & TLS Cert Pinning | Release APK <-> Windows GUI | Pinned TLS + Clean launch (`PID=16176`), `#32770` confirmation, redacted `windows_pairing.png` (`CopyManual` 273 chars), `SettingsDialog` verified, connected UI screenshots | **PASS** |
| Android -> Windows Text Paste | **Windows Notepad** (`notepad.exe`) | Entered `"ClipQS-Beta-Test-OK"` on `SM-A505F`, cleared UI `TextField` via `X`, pasted into Notepad (`Notepad UIA paste check matched=True`) | **PASS** |
| Windows -> Android Text Paste | **PasteTarget** (`UID=10931`) | Copied `"Win11->Android Tiếng Việt ✅ 2026"`, accepted on `SM-A505F`, pasted into external EditText (`EDITTEXT_PASTE: handled=true, len=32`) | **PASS** |
| Windows -> Android Image Stream | **PasteTarget** (`UID=10931`) | Sent `160x120` PNG; external UID read protected `content://com.clipquicksend.app.clipboard/items/bdb201c9-4761-407b-9884-3eeb9588547b.png` (`bytes=690`, `sha256=7cf3ce...56db`, `bitmap=160x120`) | **PASS** |
| Android -> Windows Image Paste | **Windows MS Paint** (`mspaint.exe`) | Sent received PNG back to Windows (`CF_DIB (160, 120, 24)`), `Ctrl+V -> Ctrl+S` saved `size=(160, 120)`, `corner=(0, 148, 136)`, `center=(15, 23, 42)` | **PASS** |
| Clean Shutdown / Background Safety | Windows + Android Release | `dumpsys activity services` = `(nothing)`, `ClipboardQuickSend.exe` clean exit `0`, Android shows offline UX cleanly | **PASS** |

Final log marker: `ALL_LIVE_RELEASE_INTEROP_CHECKS_PASSED=true`.

## 2. Cross-UID `ContentProvider` Lifecycle Verification (`C13` — `evidence/logs/c13_provider_lifecycle_r5.log`)
Verified on the signed Release APK (`UID=10930`) with `PasteTarget` (`UID=10931`) reading `bdb201c9-4761-407b-9884-3eeb9588547b.png`:
- **Phase A (`HOME` backgrounding):** `pid_before='704'`, zero Android services (`(nothing)`), `openInputStream: OK bytes=690, sha256=7cf3ceeaef9456c4ca96afe5d5aca0377979849a9b9da48dade9f89eb5b156db, bitmap=160x120`.
- **Phase B (`am kill com.clipquicksend.app` + Binder recreation):** Process terminated (`pid_after_kill=''`); subsequent cross-UID read triggered OS Binder provider recreation (`pid_recreated='32143'`, zero background services) and returned **identical SHA-256 `7cf3ce...56db`**.
- **Phase C (`am force-stop com.clipquicksend.app`):** OS revoked cross-UID grant per Android platform rules (`SecurityException: Permission Denial: opening provider ... from UID 10931 that is not exported from UID 10930`, `revoked_after_force_stop=True`).

## 3. Real-Device LAN E2E, Bidirectional JPEG Fidelity & 100 Transfers (`SM-A505F`)
Verified via `scripts/run-lan-e2e-on-device.ps1` after final post-R5 Android patch (`evidence/test-results/sm_a505f_lan_e2e_r5.log`, `OK (2 tests)` in `1.831,254 s`):
- **mDNS Discovery (`C24`):** `C24_MDNS_DISCOVERED=true count=1` (`sm_a505f_e2e_metrics_r5.txt`).
- **100-Transfer Consecutive Bidirectional Reliability (`C35`):** `100/100` unique `transferId`s reached `COMPLETED` (`71` A2W + `29` W2A, `evidence/test-results/c35_transfers_r5.csv`) across bidirectional Unicode text, HTTPS `>32 KiB` text (`https_36k`), PNG (`exact_px_0_diff`), JPEG (`jpeg_maxDiff=0_mean=0.00`), static WebP (`exact_px_0_diff`), and multi-item chooser (`chooser_item0`); `tempLeftover=0`, `auditLeak=0`, `outgoingStaging=0`, `incomingStaging=0`, `providerCacheCount=19`.
- **Lifecycle/Snapshot Regression (`SM-A505F`):** `LifecycleAndSnapshotRegressionTest` `OK (9 tests)` in `19,698 s` (`evidence/logs/android_lifecycle_regression_r5.log`).

## 4. Manual Consumer-App Scope (`B4`)
Automated interop covers Notepad, MS Paint, and the independent-UID `PasteTarget` app. Interactive physical QR camera scanning (`B5`) and Play Store consumer apps (e.g., Telegram/Samsung Notes/Chrome) are tracked honestly in [evidence/manual-verification-checklist.md](manual-verification-checklist.md).
