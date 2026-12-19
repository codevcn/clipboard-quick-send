# Android Clipboard PoC (Phase 0)

PoC Kotlin/JVM + Android Views/XML gồm 2 APK độc lập (2 UID khác nhau) để kiểm chứng đầy đủ ngữ nghĩa clipboard trên Android:

1. **`:poc-app` (`com.cliptransfer.poc`)** — Đọc/ghi `ClipboardManager` + `ClipData` + `ClipboardImageProvider` (`ContentProvider` read-only với TTL/quota cache).
2. **`:paste-target` (`com.cliptransfer.pastetarget`)** — Ứng dụng độc lập khác UID kiểm chứng quyền đọc `content://com.cliptransfer.poc.clipboard/items/...` qua `ContentResolver`, `OpenableColumns` và hành vi Paste vào `EditText`.

## Build & kiểm thử trên emulator/thiết bị

```powershell
.\scripts\run-android-poc.ps1
```

Hoặc build trực tiếp bằng Gradle 8.13:

```powershell
cd apps/android
gradle testDebugUnitTest assembleDebug
```
