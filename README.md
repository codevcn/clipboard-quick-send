<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="./branding/logo.svg" />
    <img src="./branding/dist/logo-app-tile.svg" alt="Clipboard Quick Send logo" width="120" height="120" />
  </picture>
</p>

<h1 align="center">Clipboard Quick Send</h1>

<p align="center">
  Truyền clipboard hai chiều <strong>theo yêu cầu (on-demand)</strong> giữa <strong>Windows 10/11 (x64)</strong> và <strong>Android (API 26–36)</strong> qua mạng Wi-Fi LAN / Hotspot nội bộ — nhanh, gọn, mã hóa TLS 1.2+.
</p>

<p align="center">
  <a href="https://github.com/codevcn/clipboard-quick-send/releases/download/v1.5.2/ClipboardQuickSend-Setup-1.5.2-win64.exe"><img src="https://img.shields.io/badge/Download%20Windows-v1.5.2%20(.exe)-0D9488?style=for-the-badge" alt="Download Windows v1.5.2" /></a>
  &nbsp;
  <a href="https://github.com/codevcn/clipboard-quick-send/releases/download/v1.6.0/app-release.apk"><img src="https://img.shields.io/badge/Download%20Android-v1.6.0%20(.apk)-14212B?style=for-the-badge" alt="Download Android v1.6.0" /></a>
</p>

<p align="center">
  <img src="https://img.shields.io/badge/platform-Windows%20x64%20%7C%20Android%208--16-14212B" alt="Platforms" />
  <img src="https://img.shields.io/badge/protocol-WSS%20%2B%20HTTPS%20(v1--draft)-0D9488" alt="Protocol v1-draft" />
  <img src="https://img.shields.io/badge/privacy-Local--first%20%7C%20No%20Tracking-14212B" alt="Privacy" />
  <a href="./LICENSE"><img src="https://img.shields.io/badge/license-MIT-0D9488" alt="MIT License" /></a>
</p>

---

## Tính năng chính

- **Local-first & On-demand:** Chỉ đọc và truyền clipboard khi bạn bấm gửi — không theo dõi clipboard nền, không lưu lịch sử, không analytics/telemetry và không qua đám mây (chi tiết tại [PRIVACY.md](./PRIVACY.md)).
- **Văn bản & ảnh tĩnh hai chiều:** Hỗ trợ văn bản UTF-8 và ảnh `PNG`/`JPEG`/`WebP` (kiểm tra dung lượng, kích thước và `SHA-256` trước khi ghi clipboard), kèm Photo Picker, Share Sheet, preview/Lightbox và tùy chọn lưu ảnh vào Thư viện.
- **Bảo mật đơn cổng TLS (`48721`):** Ghép nối lần đầu bằng QR offline (hiệu lực `300s`, tự làm mới), ghim chứng chỉ (`certSha256` / `SPKI` + `SAN`), lưu khóa bằng **Windows DPAPI** và **Android Keystore** (`AES-256-GCM`).
- **Tự tìm thấy trong LAN & gọn nhẹ:** Khám phá qua mDNS (kèm nhập IP thủ công dự phòng); Windows là 1 tiến trình Win32 thuần có phím tắt toàn cục và khay hệ thống; Android hỗ trợ tùy chọn **chạy nền chờ nhận** (mặc định **Tắt**).
- **Cập nhật chủ động không làm phiền:** Tự kiểm tra mỗi `12 giờ` qua `update-manifest.json` (tắt được trong Cài đặt), hiển thị chấm tròn `#F59E0B` khi có bản mới.
- **Branding đơn nguồn:** Một tệp [branding/logo.svg](./branding/logo.svg) duy nhất (*08 — Dot Matrix*) đồng bộ icon cho cả Android, Windows và trình cài đặt.

## Giao diện

### Windows Desktop (`v1.5.2`)

| Đã kết nối | Chưa kết nối | Cài đặt |
| :---: | :---: | :---: |
| <img src="./evidence/screenshots/windows_main_connected.png" alt="Giao diện Windows Desktop đã kết nối" width="270" /> | <img src="./evidence/screenshots/windows_main.png" alt="Giao diện Windows Desktop chưa kết nối" width="270" /> | <img src="./evidence/screenshots/windows_settings.png" alt="Cửa sổ Cài đặt Windows Desktop" width="270" /> |

### Android (`v1.6.0`)

| Màn hình chính (đã kết nối) | Cài đặt & tùy chọn chạy nền |
| :---: | :---: |
| <img src="./evidence/screenshots/android_main_connected.png" alt="Giao diện Android v1.6.0 đã kết nối" width="230" /> | <img src="./evidence/screenshots/android_settings.png" alt="Cài đặt Android v1.6.0" width="230" /> |

## Bắt đầu nhanh

1. **Tải bản cài đặt mới nhất** *(hai nền tảng phát hành độc lập — xem [ADR-0004](./docs/decisions/0004-split-platform-versioning-and-manifest.md))*:
   - Windows (`x64`, [Release `v1.5.2`](https://github.com/codevcn/clipboard-quick-send/releases/tag/v1.5.2)): [ClipboardQuickSend-Setup-1.5.2-win64.exe](https://github.com/codevcn/clipboard-quick-send/releases/download/v1.5.2/ClipboardQuickSend-Setup-1.5.2-win64.exe)
   - Android (`API 26–36`, [Release `v1.6.0`](https://github.com/codevcn/clipboard-quick-send/releases/tag/v1.6.0)): [app-release.apk](https://github.com/codevcn/clipboard-quick-send/releases/download/v1.6.0/app-release.apk)
2. **Cài đặt:** Chạy Setup Windows bằng **Run as administrator** (để thêm rule tường lửa `LocalSubnet`); mở `app-release.apk` trên Android để cài đặt.
3. **Ghép nối 1 lần:** Đảm bảo 2 máy cùng Wi-Fi / Hotspot → bấm **Ghép nối (QR)** trên Windows → quét mã từ app Android và xác nhận trên PC.
4. **Sử dụng:** Bấm **Gửi đến máy tính** (Android) hoặc **Gửi clipboard đến điện thoại** (Windows). Xem hướng dẫn chi tiết từng tính năng tại [docs/features/](./docs/features/).

## Build từ mã nguồn

**Yêu cầu:**
- **Windows:** `MSYS2 UCRT64` (`g++`, `OpenSSL 3`), `CMake`, `Ninja`, `Inno Setup 6` (chỉ cần thêm `ucrt64\bin`, `cmake` và `ninja` vào `PATH`).
- **Android:** `OpenJDK 21`, `Android SDK` (`compileSdk 36`, `build-tools 35+`; Gradle Wrapper đã đi kèm repo).

```powershell
# 1. Tải dependency Windows (cache tại %USERPROFILE%\.cache\clipqs)
powershell -ExecutionPolicy Bypass -File scripts/fetch-windows-deps.ps1

# 2. Build, test & đóng gói Windows (thay đường dẫn MSYS2 nếu chưa có trong PATH)
$env:PATH = "C:\msys64\ucrt64\bin;$env:PATH"
cmake -S apps/windows -B apps/windows/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build apps/windows/build --parallel 2
.\apps\windows\build\clip_poc_tests.exe
.\apps\windows\build\clipqs_tests.exe
powershell -ExecutionPolicy Bypass -File scripts/package-windows-onedir.ps1

# 3. Build & test Android (dùng :app:assembleDebug nếu chưa cấu hình khóa ký)
Push-Location apps\android
.\gradlew.bat :app:testDebugUnitTest :app:assembleDebug --console=plain
# Release (cần local-signing.properties hoặc CLIPQS_KEYSTORE_*; thiếu sẽ xuất APK unsigned):
# .\gradlew.bat :app:assembleRelease :app:lintVitalRelease --console=plain
Pop-Location
```

*(Chỉ cần chạy `python scripts/sync-branding.py` khi sửa logo tại [branding/logo.svg](./branding/logo.svg); yêu cầu thêm Python `Pillow` + Chrome/Edge headless. Tham khảo chi tiết tại [AGENTS.md](./AGENTS.md), [apps/windows/README.md](./apps/windows/README.md) và [apps/android/README.md](./apps/android/README.md).)*

## Kiểm chứng & giới hạn hiện tại

- **Tự động & thiết bị thật (`SM-A505F`, API 30):**
  - Windows (`v1.5.2`): `clip_poc_tests.exe` (`33 PASS`), `clipqs_tests.exe` (`184 passed, 0 failed`), Clean-PATH smoke test sạch (`exit 0`).
  - Android (`v1.6.0`): `21/21` JVM unit tests pass, `lintVitalRelease` pass, xác minh thực tế `BackgroundReceiveService` + nút **Tắt** + quyền sạch bằng `aapt2 dump badging`.
  - Snapshot kiểm chứng đầy đủ mốc `v1.0.0` (benchmark, security audit, E2E `C13`/`C35`) lưu tại [evidence/](./evidence/README.md).
- **Chưa kiểm chứng cục bộ:** build bằng `MSVC cl.exe`, test runtime Android API 26 / API 36 (đặc biệt tối ưu pin ColorOS và hộp thoại `POST_NOTIFICATIONS` trên OPPO A60), VM Windows 10/11 sạch, và các bài thử vật lý trong [evidence/manual-verification-checklist.md](./evidence/manual-verification-checklist.md).

## Tài liệu

| Tài liệu | Nội dung |
| :--- | :--- |
| [PRIVACY.md](./PRIVACY.md) | Chính sách quyền riêng tư, kết nối mạng, lưu trữ & kiểm soát dữ liệu |
| [CHANGELOG.md](./CHANGELOG.md) | Lịch sử thay đổi đầy đủ từ `v1.0.0` → `v1.6.0` |
| [docs/roadmap.md](./docs/roadmap.md) | Backlog & dự định tính năng tương lai (đồng bộ [GitHub Issues](https://github.com/codevcn/clipboard-quick-send/issues)) |
| [docs/README.md](./docs/README.md) | Chỉ mục đặc tả tính năng (`docs/features/`) & quyết định kiến trúc (`docs/decisions/`) |
| [protocol/SPEC.md](./protocol/SPEC.md) | Đặc tả giao thức `v1-draft` & JSON Schema |
| [AGENTS.md](./AGENTS.md) | Hướng dẫn ngắn gọn cho AI coding agent & quy trình phát hành |
| [evidence/release-checksums.sha256](./evidence/release-checksums.sha256) | Mã băm `SHA-256` của bản phát hành hiện hành |

## Giấy phép

Mã nguồn riêng của **Clipboard Quick Send** được phát hành theo giấy phép [MIT](./LICENSE). Giấy phép thư viện bên thứ ba liệt kê tại [installer/THIRD_PARTY_LICENSES.txt](./installer/THIRD_PARTY_LICENSES.txt) và [evidence/sbom-and-licenses.md](./evidence/sbom-and-licenses.md).
