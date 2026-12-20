# Clipboard Quick Send — Android

Ứng dụng Android (`minSdk = 26`, `compileSdk = targetSdk = 36`, Kotlin + ViewBinding + OkHttp 4.12.0 + ZXing).  
Phiên bản hiện hành: **`v1.6.0` (`versionCode = 9`)**.

## Build, test & lint
```powershell
.\gradlew.bat :app:testDebugUnitTest :app:assembleRelease :app:lintVitalRelease --console=plain
```

- `:app` — ứng dụng chính `com.clipquicksend.app`.
- `:paste-target` — app phụ khác UID dùng kiểm thử cross-UID `ClipboardImageProvider` (`C13`).

## Tài liệu liên quan
- Tính năng & UX: [../../docs/features/pairing-and-transfer.md](../../docs/features/pairing-and-transfer.md), [../../docs/features/background-receive.md](../../docs/features/background-receive.md), [../../docs/features/auto-update.md](../../docs/features/auto-update.md)
- Quyết định kiến trúc: [ADR-0001](../../docs/decisions/0001-android-updater-level-1.md), [ADR-0003](../../docs/decisions/0003-android-fgs-special-use.md)
- Quyền riêng tư & hướng dẫn ký APK: [../../PRIVACY.md](../../PRIVACY.md), [../../AGENTS.md](../../AGENTS.md)
