# Tự động kiểm tra & Cập nhật ứng dụng

> Áp dụng cho **Windows `v1.5.2` (Mức 2)** và **Android `v1.6.0` (Mức 1)**.  
> Quyết định thiết kế liên quan: [ADR-0001](../decisions/0001-android-updater-level-1.md) · [ADR-0004](../decisions/0004-split-platform-versioning-and-manifest.md).

## 1. Hành vi người dùng (UX)

- **Tự động kiểm tra:** Mặc định **Bật** trên cả 2 nền tảng (có công tắc tắt trong **Cài đặt**), chu kỳ tối thiểu **12 giờ** (`AUTO_CHECK_COOLDOWN_MS = 12h`). Nếu lỗi mạng khi tự kiểm tra → im lặng, không popup làm phiền.
- **Chỉ báo cập nhật:** Dùng **chấm tròn cam `#F59E0B`** (không popup trên Android) ở nút icon Cài đặt (Android), thanh tiêu đề + menu khay hệ thống (Windows) và mục cập nhật inline trong **Cài đặt**.
- **Chủ động kiểm tra:** Mục **"Cập nhật ứng dụng"** luôn có nút kiểm tra ngay, không phải chờ hết 12 giờ.
- **Khi bấm "Cập nhật ngay":**
  - **Windows (Mức 2 — tự tải & mở bộ cài):** Tải file `.exe` qua WinHTTP HTTPS vào `%TEMP%`, kiểm tra kích thước (`<= 50 MiB`) và `SHA-256` khớp manifest, sau đó mở trình cài đặt Inno Setup để người dùng cài đè (giữ nguyên dữ liệu ghép nối).
  - **Android (Mức 1 — mở trình duyệt tải APK):** Mở đường dẫn tải `app-release.apk` / GitHub Release bằng trình duyệt mặc định để người dùng tự mở cài đè. Không xin quyền `REQUEST_INSTALL_PACKAGES` để tránh cảnh báo Google Play Protect.

## 2. Nguồn dữ liệu & Schema (`update-manifest.json`)

- URL mặc định: `https://raw.githubusercontent.com/codevcn/clipboard-quick-send/main/update-manifest.json`
- Các giới hạn an toàn: kích thước manifest `<= 64 KiB`, gói tải `<= 50 MiB`, chỉ chấp nhận `downloadUrl` bắt đầu bằng `https://github.com/codevcn/clipboard-quick-send/releases/download/`, kiểm tra định dạng `SHA-256` hex 64 ký tự.
- Hai nhánh `windows` (so sánh semver `version`) và `android` (so sánh `versionCode` / `versionName`) độc lập nhau.
- Không gửi dữ liệu clipboard, tên máy hay Device ID trong request (chỉ lộ IP công cộng thông thường với hạ tầng GitHub — xem [PRIVACY.md](../../PRIVACY.md)).
- Lưu ý: kiểm tra `SHA-256` từ GitHub raw manifest không thay thế chữ ký mã ngoại tuyến (Authenticode / Ed25519) nếu tài khoản GitHub bị chiếm quyền.

## 3. Mã nguồn chính

- Manifest: [update-manifest.json](../../update-manifest.json)
- Windows: `apps/windows/src/update/update_manager.hpp`, `apps/windows/src/update/update_manager.cpp`
- Android: `apps/android/app/src/main/java/com/clipquicksend/app/update/UpdateManager.kt`
