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
  <a href="https://github.com/codevcn/clipboard-quick-send/releases/tag/v1.6.0"><img src="https://img.shields.io/badge/release-win%20v1.5.2%20%7C%20android%20v1.6.0-0D9488" alt="Release Windows v1.5.2 | Android v1.6.0" /></a>
  <img src="https://img.shields.io/badge/platform-Windows%20x64%20%7C%20Android%208--16-14212B" alt="Platforms" />
  <img src="https://img.shields.io/badge/protocol-WSS%20%2B%20HTTPS%20(v1--draft)-0D9488" alt="Protocol v1-draft" />
  <img src="https://img.shields.io/badge/privacy-No%20Cloud%20%7C%20No%20History-14212B" alt="Privacy" />
  <a href="./LICENSE"><img src="https://img.shields.io/badge/license-MIT-0D9488" alt="MIT License" /></a>
</p>

---

## Tính năng nổi bật

- **Chỉ truyền khi bạn bấm gửi (mặc định không chạy ngầm):** Không theo dõi clipboard nền, không lưu lịch sử clipboard, không đồng bộ tự động và không qua máy chủ đám mây cho dữ liệu clipboard. Trên Android có thêm công tắc tùy chọn **"Chạy nền chờ nhận từ máy tính"** (mặc định **Tắt**) để giữ kết nối LAN nhẹ bằng foreground notification và rung/bật thông báo khi PC gửi sang (không tự đọc clipboard; 1 chạm để nạp vào Clipboard). (Tùy chọn tự động kiểm tra metadata phiên bản mới mỗi 12 giờ từ `update-manifest.json` trên GitHub; có thể tắt trong Cài đặt, không gửi dữ liệu clipboard hay ID thiết bị.)
- **Hỗ trợ văn bản & ảnh tĩnh hai chiều:**
  - Văn bản UTF-8 (giữ nguyên tiếng Việt Unicode, emoji, xuống dòng CRLF/LF).
  - Ảnh tĩnh `PNG`, `JPEG`, `WebP` (kiểm tra dung lượng, kích thước và `SHA-256` trước khi ghi vào clipboard).
- **Bảo mật nội bộ đơn cổng TLS (`48721`):**
  - Điều khiển bằng `WSS /v1/ws` và truyền tệp/ảnh theo luồng `128 KiB` bằng `HTTPS` trên cùng một cổng TLS 1.2+ (ưu tiên TLS 1.3).
  - Ghép nối lần đầu bằng mã **QR offline** (token CSPRNG 256-bit dùng 1 lần, hạn `300s` / 5 phút) kèm ghim đầy đủ `certSha256` / `SPKI` và tên host `SAN`.
  - Lưu khóa an toàn bằng **Windows DPAPI** (`CurrentUser`) và **Android Keystore** (`AES-256-GCM`).
- **Giao diện tối giản cho người dùng cuối:**
  - **Android:** Ô nhập chữ nhanh (không tự focus khi mở app, chạm ngoài để ẩn bàn phím, nút `X` chỉ xóa ô nhập), nút **"Chọn ảnh từ thư viện"** (Android Photo Picker gửi ngay), nhận chia sẻ từ **Share Sheet** (`image/*` & `text/plain`, kèm Direct Share shortcut tự gửi khi kết nối), nút **"Kết nối lại"**, thanh nút **"Gửi đến máy tính"** cố định ở đáy (tự đổi trạng thái khi chưa kết nối), **preview ảnh vừa nhận** kèm **Lightbox pinch-to-zoom**, lưu ảnh gốc (`Pictures/ClipboardQuickSend`), tùy chọn **tự động lưu ảnh nhận được vào Thư viện**, tùy chọn **"Chạy nền chờ nhận từ máy tính"** (mặc định **Tắt**; rung/thông báo bảo mật khi PC gửi sang, 1 chạm nạp Clipboard, tự lưu thẳng vào Thư viện nếu bật tự lưu ảnh, có nút **Tắt** ngay trên thông báo), **nút icon Cài đặt** kèm chấm tròn báo cập nhật (`#F59E0B`), mục **Cập nhật ứng dụng** (kiểm tra mỗi 12 giờ, mở trình duyệt tải APK từ GitHub để không cần quyền `REQUEST_INSTALL_PACKAGES`) và hộp thoại **Giới thiệu ứng dụng**.
  - **Windows:** Một tiến trình gọn nhẹ có ô nhập văn bản nhanh (nhấn vùng ngoài để bỏ focus, nút `X`, `Enter` để gửi / `Shift+Enter` xuống dòng, để trống gửi clipboard hiện tại), chấm tròn trạng thái kết nối, chấm tròn báo cập nhật (`#F59E0B`) trên thanh tiêu đề & menu khay hệ thống, nút **Ghép nối (QR)** đồng bộ giao diện nút hệ thống, nút **Gửi clipboard đến điện thoại** tự đổi sang **"Kết nối điện thoại để bắt đầu"** khi chưa kết nối, nút icon **Cài đặt**, nút **Ẩn ứng dụng** (xuống khay / `Esc`) & **Không ẩn, thoát hoàn toàn**, phím tắt toàn cục tùy chỉnh (`Ctrl`/`Alt`/`Shift` + phím, mặc định `Ctrl+Alt+8`), khởi động cùng Windows, hộp thoại chọn mục khi nhận nhiều mục, icon gửi đồng bộ (`lucide:send-horizontal`), mục **Cập nhật ứng dụng** (WinHTTP HTTPS + xác minh `SHA-256` & tự mở bộ cài) và hộp thoại **Giới thiệu ứng dụng**.
- **Tự tìm thấy nhau trong mạng LAN:** Windows quảng bá DNS-SD và Android dò qua `NsdManager`, hỗ trợ nhập IP/cổng thủ công làm phương án dự phòng mà không bỏ qua kiểm tra TLS pinning.
- **Branding đơn nguồn:** Một tệp [branding/logo.svg](./branding/logo.svg) duy nhất (*08 — Dot Matrix*) tự động sinh bộ icon cho Android, Windows App/Tray và trình cài đặt Inno Setup.

## Giao diện

| Windows Desktop (đã kết nối) | Android App (màn hình chính) | Android App (đã kết nối) |
| :---: | :---: | :---: |
| <img src="./evidence/screenshots/windows_main_connected.png" alt="Giao diện Windows Desktop đã kết nối" width="380" /> | <img src="./evidence/screenshots/android_release_ui.png" alt="Giao diện Android Release" width="190" /> | <img src="./evidence/screenshots/android_release_connected.png" alt="Giao diện Android đã kết nối" width="190" /> |

## Bắt đầu nhanh (Dành cho người dùng)

1. **Tải bản cài đặt** tại trang [Releases](https://github.com/codevcn/clipboard-quick-send/releases):
   - Windows (`x64`, [v1.5.2](https://github.com/codevcn/clipboard-quick-send/releases/tag/v1.5.2)): `ClipboardQuickSend-Setup-1.5.2-win64.exe`
   - Android (`API 26–36`, [v1.6.0](https://github.com/codevcn/clipboard-quick-send/releases/tag/v1.6.0)): `app-release.apk`
2. **Cài đặt trên Windows:** Nháy chuột phải vào file Setup → **Run as administrator** (để tự thêm quy tắc tường lửa `Clipboard Quick Send (LAN TLS)` cho mạng Private/Domain LocalSubnet).
3. **Cài đặt trên Android:** Mở `app-release.apk` và cài đặt.
4. **Ghép nối lần đầu (chỉ 1 lần):**
   - Đảm bảo PC và điện thoại cùng mạng Wi-Fi (hoặc Hotspot nội bộ).
   - Trên Windows bấm **Ghép nối (QR)**.
   - Trên Android bấm **Quét QR** và quét mã trên màn hình PC, sau đó xác nhận chấp nhận trên Windows.
5. **Sử dụng:**
   - Gửi từ Android → PC: copy chữ/ảnh (hoặc gõ vào ô nhập trên app), bấm **Gửi đến máy tính**.
   - Gửi từ PC → Android: copy chữ/ảnh trên PC, mở app Android trên màn hình chính, bấm **Gửi clipboard đến điện thoại** trên Windows (hoặc từ menu System Tray).

> **Lưu ý khi cập nhật sau này:** Cả hai ứng dụng hỗ trợ tự động kiểm tra bản mới (mặc định bật, mỗi `12 giờ` qua `update-manifest.json` trên GitHub, có thể tắt trong **Cài đặt**) và hiện chấm tròn `#F59E0B` khi có bản mới (không hiện popup làm phiền trên Android). Trên **Windows**, bấm **Cập nhật ngay** sẽ tự tải bộ cài, xác minh `SHA-256` và mở cài đè (Mức 2). Trên **Android**, bấm **Cập nhật ngay** sẽ mở trình duyệt tải `app-release.apk` chính thức để tránh yêu cầu quyền `REQUEST_INSTALL_PACKAGES` dễ gây cảnh báo Play Protect (Mức 1). Cả hai nền tảng đều giữ nguyên trạng thái ghép nối nếu `protocolVersion` không đổi. *(Lưu ý bảo mật: xác minh `SHA-256` từ GitHub raw manifest không thay thế chữ ký mã ngoại tuyến Ed25519/Authenticode nếu tài khoản GitHub bị chiếm quyền.)*

## Kiến trúc tổng quan

```text
clipboard-quick-send/
├── apps/
│   ├── windows/         # C++20 modular monolith (Win32 GUI/Tray, Boost.Asio/Beast, OpenSSL 3.6.5, WIC, libwebp)
│   └── android/         # Kotlin app (mặc định foreground-only + tùy chọn FGS nền; OkHttp 4.12.0, pinned WSS, AndroidKeyStore, ZXing)
│       └── paste-target # App phụ khác UID dùng kiểm thử ContentProvider cross-UID (C13)
├── branding/            # branding/logo.svg (Single Source of Truth) + dist/ + concepts-v2/
├── installer/           # Inno Setup script (ClipboardQuickSend.iss, onedir) + THIRD_PARTY_LICENSES.txt
├── protocol/            # SPEC.md (v1-draft), JSON Schema Draft 2020-12 & test-vectors/vectors.json
├── scripts/             # sync-branding.py, fetch-windows-deps.ps1, package-windows-onedir.ps1, E2E scripts
├── tests/               # Đặc tả Phase 0 và fixtures ảnh/UTF-8
└── evidence/            # Log kiểm thử, benchmark CSV/report, audit bảo mật, checksums & checklist thủ công
```

## Tự build từ mã nguồn

### Yêu cầu công cụ
- **Windows:** `MSYS2 UCRT64` (`g++ 15.2.0`, `OpenSSL 3.6.5`), `CMake 3.22.1+`, `Ninja`, `Inno Setup 6.7.3` (`ISCC.exe`), `Python 3.12` (`Pillow`, `jsonschema`, `certifi`), Chrome hoặc Microsoft Edge (dùng raster hóa SVG headless). [apps/windows/CMakeLists.txt](./apps/windows/CMakeLists.txt) vẫn giữ nhánh cấu hình MSVC (`/W4 /utf-8`), nhưng môi trường phát triển hiện tại chưa kiểm chứng biên dịch bằng `cl.exe`.
- **Android:** `OpenJDK 21`, `Gradle 8.13` (đi kèm `gradlew`/`gradlew.bat`), `Android SDK` (`minSdk=26`, `compileSdk=36`, `targetSdk=36`).

### 1. Tải cache thư viện C++ Windows
Chạy từ thư mục gốc repo (PowerShell):
```powershell
powershell -ExecutionPolicy Bypass -File scripts/fetch-windows-deps.ps1
```
Các thư viện (`Boost 1.90.0`, `nlohmann/json 3.12.0`, `libwebp 1.5.0`, `qrcodegen 1.8.0`) được tải vào `%USERPROFILE%\.cache\clipqs`.

### 2. Đồng bộ logo & branding từ một file SVG duy nhất
```powershell
python scripts/sync-branding.py
```
Thay đổi [branding/logo.svg](./branding/logo.svg) rồi chạy lại lệnh trên để cập nhật toàn bộ icon Android (VectorDrawable + WebP), Windows (`app.ico`, `tray-light.ico`, `tray-dark.ico`) và Inno Setup (`installer-wizard.bmp`, `installer-small.bmp`). Xem chi tiết tại [branding/README.md](./branding/README.md).

### 3. Build & kiểm thử Windows desktop + đóng gói Inno Setup
```powershell
$env:PATH = "D:\Programs-ver-Later\msys64\ucrt64\bin;D:\Programs-ver-Later\Android\cmake\3.22.1\bin;$env:PATH"
cmake -S apps/windows -B apps/windows/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build apps/windows/build --parallel 2
.\apps\windows\build\clip_poc_tests.exe
.\apps\windows\build\clipqs_tests.exe
powershell -ExecutionPolicy Bypass -File scripts/package-windows-onedir.ps1
```
Đầu ra:
- Portable `onedir`: `apps/windows/dist/onedir/ClipboardQuickSend.exe` (kèm 5 DLL OpenSSL/MinGW và `THIRD_PARTY_LICENSES.txt`)
- Bộ cài: `installer/dist/ClipboardQuickSend-Setup-1.5.2-win64.exe`

*(Điều chỉnh đường dẫn `MSYS2` và `CMake` theo máy của bạn.)*

### 4. Build & kiểm thử Android APK Release
Cung cấp khóa ký qua `apps/android/local-signing.properties` hoặc các biến môi trường `CLIPQS_KEYSTORE_PATH`, `CLIPQS_KEYSTORE_PASSWORD`, `CLIPQS_KEY_ALIAS`, `CLIPQS_KEY_PASSWORD` (không commit file `.jks` hoặc mật khẩu vào repo):
```powershell
cd apps\android
.\gradlew.bat :app:testDebugUnitTest :app:assembleDebug :app:assembleDebugAndroidTest :app:assembleRelease :app:lintVitalRelease :paste-target:assembleDebug
```
Đầu ra: `apps/android/app/build/outputs/apk/release/app-release.apk` (bật R8 + resource shrinking, ký v2).

## Kiểm chứng & giới hạn hiện tại

- **Đã kiểm chứng tự động và trên thiết bị thật (`SM-A505F`, Android 11 / API 30):**
  - Windows: `clip_poc_tests.exe` (`33 PASS, 0 failures`), `clipqs_tests.exe` (`156 passed, 0 failed`), `gdb` teardown sạch, Clean-PATH smoke test & silent install/upgrade/uninstall trên host Windows x64.
  - Android: `17/17` JVM unit tests, `9/9` bài hồi quy lifecycle & rào chắn tất định trên `SM-A505F`, `100/100` lượt truyền hai chiều liên tiếp `C35` (`0` tệp tạm dư), live release interop với Notepad / MS Paint / `PasteTarget` khác UID (`C13`).
  - Hiệu năng & bảo mật: Xem [evidence/benchmark/benchmark-report.md](./evidence/benchmark/benchmark-report.md) (`1,300` mẫu loopback + Wi-Fi 5 GHz) và [evidence/security/dependency_vuln_audit_r5.json](./evidence/security/dependency_vuln_audit_r5.json) (`OpenSSL 3.6.5`, `78/78` Maven + `7/7` native/DLLs).
- **Giới hạn / hạng mục chưa chạy cục bộ (`B1`–`B4`):**
  - Chưa biên dịch thử bằng MSVC `cl.exe` / Windows SDK.
  - Chưa kiểm thử runtime trên Android API 26 và API 36 (mới test runtime trên API 30).
  - Chưa kiểm thử installer trên VM Windows 10 22H2 / Windows 11 sạch tách biệt.
  - Các thao tác vật lý cần người dùng tự thử (quét QR camera thật từ màn hình PC, chạy Setup với UAC admin, Mobile Hotspot không WAN / AP isolation / đổi IP, dán ảnh sang ứng dụng Play Store bên thứ ba) được ghi rõ tại [evidence/manual-verification-checklist.md](./evidence/manual-verification-checklist.md).

## Tài liệu liên quan

- Đặc tả giao thức: [protocol/SPEC.md](./protocol/SPEC.md) & [protocol/schemas/envelope.schema.json](./protocol/schemas/envelope.schema.json)
- Ma trận nghiệm thu: [evidence/acceptance-criteria-matrix.md](./evidence/acceptance-criteria-matrix.md)
- Báo cáo kiểm thử & interop: [evidence/test-results/summary.md](./evidence/test-results/summary.md), [evidence/interoperability-report.md](./evidence/interoperability-report.md)
- Bảo mật & SBOM: [evidence/security-test-results/summary.md](./evidence/security-test-results/summary.md), [evidence/sbom-and-licenses.md](./evidence/sbom-and-licenses.md)
- Giới hạn đã biết & checklist thủ công: [evidence/known-limitations.md](./evidence/known-limitations.md), [evidence/manual-verification-checklist.md](./evidence/manual-verification-checklist.md)
- Checksum phát hành: [evidence/release-checksums.sha256](./evidence/release-checksums.sha256)

## Giấy phép & thư viện bên thứ ba

Mã nguồn riêng của dự án **Clipboard Quick Send** được phát hành theo giấy phép [MIT](./LICENSE). Thông báo giấy phép của các thư viện bên thứ ba đi kèm (OpenSSL, Boost, libwebp, nlohmann/json, qrcodegen, AndroidX, OkHttp, ZXing, Lucide Icons...) được liệt kê tại [installer/THIRD_PARTY_LICENSES.txt](./installer/THIRD_PARTY_LICENSES.txt) và [evidence/sbom-and-licenses.md](./evidence/sbom-and-licenses.md).
