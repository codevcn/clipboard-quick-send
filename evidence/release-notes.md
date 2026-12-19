# Clipboard Quick Send v1.0.0 — Release Notes (Post-R5 Verified Candidate)

**Release Version:** `1.0.0` (Post-R5 Local Verification)  
**Protocol:** `v1-draft` (`protocol/SPEC.md`)

## 1. Release Deliverables & Checksums (`evidence/release-checksums.sha256`)
| Platform | Artifact | Size (bytes) | SHA-256 |
| :--- | :--- | ---: | :--- |
| Android (API 26–36) | `apps/android/app/build/outputs/apk/release/app-release.apk` (Signed R8, v2 scheme) | 2,270,197 | `0e009d48b754f4b4acc76e9b2222ff78fb998d0a17a379026ad9f960c9bb47d4` |
| Windows Installer | `installer/dist/ClipboardQuickSend-Setup-1.0.0-win64.exe` (Inno Setup 6.7.3) | 6,518,877 | `7124b513a594a6d91a7defc502232c144bfb89fe654e20b2bc4f265eb1ff508e` |
| Windows Portable App | `apps/windows/dist/onedir/ClipboardQuickSend.exe` (+ 5 DLLs, OpenSSL `3.6.5`) | 26,558,477 | `d9faf3f475fb7f48cebe0d4305b21440be5626793fc1b909eb91703becc702f5` |

*(Rebuilt after applying the final **08 — Dot Matrix** branding — white frame dots `#FFFFFF` + Signal Teal arrow `#0D9488`, transparent background on Windows `app.ico` / installer wizard and Deep Slate `#14212B` tile on Android; application logic is identical to the post-R5 verified snapshot — Clean-PATH Windows smoke test `clean exit=0`, Inno Setup `27.453 s`, Android `:app:assembleRelease` + `:app:lintVitalRelease` + `apksigner` v2 verified.)*

## 2. Summary of Hardening & Verification (`R4-A01`–`R4-A09`, `R5-A01`–`R5-A04`)
- **Role-Aware Incoming FSM & Writer-Flush Delivery Sync (`R4-A01`, `R5-A01`):** `TransferController.kt` rejects sender-forged receiver states on `WINDOWS_TO_ANDROID`, and `awaitFutureCancellably` invokes `markFinalPayloadSent` synchronously inside `writeFuture.whenComplete` (and `ClipHttpClient.onRequestFlushed` after `sink.flush()`) before coroutine continuation resumes.
- **Atomic Tokenized Worker Handoff, Single-Owner Staging & Dialog Focus Continuity (`R5-A02`, `R5-A03`):** Tokenized worker ownership (`workerTokenSeq`) retires workers cleanly after disk/resource cleanup strictly before publishing `AWAITING_SELECTION`; `sendFromUi` retains `stagedHolder` ownership until atomic `stateLock` transfer into `ctx.stagingBatch`; `MainActivity` preserves focus continuity across in-app `AlertDialog` confirmation; `TlsPinning` keeps idle HTTP pool `< 15 s` Windows timeout (`10 s`) with repeatable file streaming.
- **Zero Main-Thread `ContentResolver` I/O & Write-Stall Watchdog (`R4-A03`, `R4-A05`):** UI thread captures only immutable text or `Uri` handles (`30 s` bounded IO staging, 50/100 MiB caps including `UNKNOWN_LENGTH = -1` and `pwriteSameLen`); `ClipWsClient.kt` enforces an independent `ClipQS-WSS-Wd-$port` write-stall watchdog (`8,000 ms` prod default).
- **Immutable Provenance (`R5-A04`) & Device Validation:** ChatGPT Web Round 5 (`ab267c50...`, max round `5/5` -> `ESCALATED`) identified `R5-A01..A03`; all 3 were resolved and verified post-R5 (`source-inputs-r5.json` `433855ec...` -> `execution-provenance-r5.json` `unchanged = true`) with Android JVM `17/17`, `SM-A505F` lifecycle/barrier suite **`9/9` (`19,698 s`)**, `C35` `100/100`, Android `30x` cold start `P50 = 446.5 ms P95 = 502 ms` / `55,676 KB` PSS, Warm text `P50 = 124.99 ms P95 = 286.19 ms`, untouched Desktop Clean-PATH `30x` startup `P50 = 96.52 ms P95 = 149.19 ms`, Tray `P50 = 31.65 ms P95 = 119.28 ms`, and 300s idle `0.0156%` CPU / `22.83 MiB` RSS.

## 3. Installation & Known Limitations Notice
- Windows installer (`PrivilegesRequired=admin`, `PrivilegesRequiredOverridesAllowed=commandline`) configures `Clipboard Quick Send (LAN TLS)` for Private/Domain LocalSubnet when elevated; non-elevated installs rely on the Windows Defender Private-network prompt on first run.
- Review [evidence/known-limitations.md](known-limitations.md) and [evidence/manual-verification-checklist.md](manual-verification-checklist.md) for `ALIGN-001` throughput diagnostics (`C37`), `B1`–`B5`, and manual verification runbook `M1`–`M8`.
