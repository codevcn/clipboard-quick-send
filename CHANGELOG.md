# Changelog

Định dạng theo chuẩn [Keep a Changelog](https://keepachangelog.com/vi/1.1.0/) và Semantic Versioning.  
Từ `v1.5.2`, Windows và Android có thể phát hành lệch phiên bản độc lập (xem [update-manifest.json](./update-manifest.json) và [ADR-0004](./docs/decisions/0004-split-platform-versioning-and-manifest.md)).

## [v1.6.0] — 2026-12-20 *(Android only — Windows giữ nguyên `v1.5.2`)*

### Added
- **Android (`versionCode = 9`):** Công tắc tùy chọn **"Chạy nền chờ nhận từ máy tính"** (mặc định **Tắt**) dùng `BackgroundReceiveService` (`foregroundServiceType="specialUse"`, `lan_clipboard_receiver`) và singleton `AppRuntime` dùng chung 1 `TransferController`.
- **Android:** Rung + thông báo riêng tư (`VISIBILITY_PRIVATE`, không lộ nội dung trên màn hình khóa) khi PC gửi sang lúc app ở nền; chạm 1 lần mở app và nạp vào Clipboard; tự lưu ảnh thẳng vào `Pictures/ClipboardQuickSend` nếu đang bật tự động lưu (không lưu trùng khi mở xem preview).
- **Android:** Nút **Tắt** trực tiếp trên thông báo nền tĩnh (`ACTION_DISABLE_BG_MODE`), tự ngắt mDNS `MulticastLock` ngay khi đã kết nối, và icon status bar [ic_stat_cqs.xml](./apps/android/app/src/main/res/drawable/ic_stat_cqs.xml).
- **Android:** Tách helper dùng chung `MediaStoreImageSaver.kt` và đổi động dòng chân trang (`tvPrivacyFooter`) theo trạng thái chạy nền.

### Security
- Chỉ bổ sung `FOREGROUND_SERVICE`, `FOREGROUND_SERVICE_SPECIAL_USE`, `POST_NOTIFICATIONS`, `VIBRATE` (không thêm quyền nguy hiểm; `BackgroundReceiveService` đặt `exported="false"`).

---

## [v1.5.2] — 2026-12-20 *(Windows hotfix only — Android giữ nguyên `v1.5.1`)*

### Fixed
- **Windows (`1.5.2.0`):** Sửa lỗi treo cứng `100% CPU` khi ngắt kết nối lúc đang gửi ảnh từ điện thoại — nguyên nhân là lỗi vòng lặp vô hạn trong `std::filesystem::remove_all()` của `MSYS2 GCC 15.2.0 libstdc++` (`PR libstdc++/127555`).
- **Windows:** Thay `std::filesystem::remove_all()` và `directory_iterator()` trong `temp_transfer_storage.cpp` / `update_manager.cpp` bằng Win32 API có giới hạn (`FindFirstFileW` / `FindNextFileW` / `DeleteFileW` / `RemoveDirectoryW`, `max_depth = 4`, `max_entries = 1024`, bỏ qua reparse point).
- **Windows:** Sửa thứ tự khóa trong `TransferCoordinator::on_wss_disconnected()` (nhả `mutex_` trước khi gọi `abort_cb` và `cleanup_transfer()`).
- **Windows:** Bổ sung bài test hồi quy `test_temp_storage_win32_cleanup_regression()` (`clipqs_tests.exe`: 184 passed, 0 failed).

---

## [v1.5.1] — 2026-12-20

### Changed
- **Android (`versionCode = 8`):** Đổi thông báo lỗi hết hạn quyền ảnh clipboard sang câu chữ dễ hiểu (bỏ thuật ngữ `URI`, giữ nguyên trạng thái `"Đã kết nối"`).
- **Android:** Đổi `"Chưa liên lạc được..."` thành `"Không kết nối được với..."` (giữ nút submit offline `"Chưa kết nối được máy tính"`).
- **Windows (`1.5.1.0`):** Thêm biểu tượng Save (`lucide:save`) bên trái nút **"Lưu thay đổi"** trong cửa sổ Cài đặt.

---

## [v1.5.0] — 2026-12-20

### Changed
- **Android (`versionCode = 7`):** Chuyển cơ chế cập nhật sang **Mức 1** — gỡ quyền `REQUEST_INSTALL_PACKAGES` và `FileProvider .updates`, mở trình duyệt tải APK chính thức khi bấm **"Cập nhật ngay"** để tránh cảnh báo Play Protect (xem [ADR-0001](./docs/decisions/0001-android-updater-level-1.md)).
- **Windows (`1.5.0.0`):** Cho phép bấm vùng ngoài TextField để bỏ focus; khi chưa kết nối, nút chính đổi sang `"Kết nối điện thoại để bắt đầu"` (ẩn icon gửi).
- **Windows:** Đồng bộ giao diện nút **Ghép nối (QR)** theo nút hệ thống (`DrawFrameControl`); đổi nút **"Cài đặt & Thiết bị tin cậy"** thành nút icon Settings; đổi **"Thoát"** thành **"Ẩn ứng dụng"**.

### Fixed
- **Windows:** Bỏ qua DPI mismatch và sửa kiểu vẽ nút owner-draw cho nhất quán với Win32 classic buttons.

---

## [v1.4.0] — 2026-12-20

### Added
- **Windows & Android:** Tính năng tự động kiểm tra cập nhật (mặc định **Bật**, cooldown **12 giờ**) đọc `update-manifest.json` từ GitHub; hiển thị chấm tròn cam `#F59E0B` khi có bản mới (không bật popup làm phiền trên Android).
- **Android:** Thay chữ `"Cài đặt"` trên header bằng icon `lucide:settings` kèm chấm `#F59E0B` và mục cập nhật inline (bản này tạm dùng Mức 2 tự tải & cài đè, sau đó hạ về Mức 1 ở `v1.5.0`).
- **Windows:** Mục cập nhật inline trong **Cài đặt** và khay hệ thống; dùng WinHTTP HTTPS + kiểm tra `SHA-256` trước khi mở bộ cài (Mức 2).

---

## [v1.3.0] — 2026-12-20

### Added
- **Android:** Công tắc **"Tự động lưu ảnh nhận được vào Thư viện (Pictures/ClipboardQuickSend)"** trong Cài đặt.
- **Windows:** Nút **"Không ẩn, thoát hoàn toàn"**, hỗ trợ phím **`Esc`** để ẩn xuống khay hệ thống, chấm tròn trạng thái kết nối bên trái tiêu đề chính, và icon QR trên nút **Ghép nối (QR)**.

### Fixed
- **Android:** Sửa lỗi thẻ preview ảnh nhận từ máy tính không hiển thị.

---

## [v1.2.1] — 2026-12-20

### Fixed
- **Windows:** Thêm nền tối cho khung logo trong cửa sổ **Giới thiệu** để chấm trắng của logo *Dot Matrix* không bị chìm.
- **Windows:** Thêm nút **Thoát** (ẩn xuống khay hệ thống) bên phải nút **"Cài đặt & Thiết bị tin cậy"**.

---

## [v1.2.0] — 2026-12-20

### Added
- **Windows:** Ô nhập văn bản nhanh (có nút `X` xóa ô nhập, để trống sẽ gửi clipboard hiện tại; copy vào clipboard Windows trước khi gửi).
- **Windows:** Nhấn **`Enter`** để gửi, **`Shift+Enter`** để xuống dòng.
- **Windows:** Cho phép tùy chỉnh phím tắt toàn cục (chỉ tổ hợp `Ctrl` / `Alt` / `Shift` + phím, mặc định `Ctrl+Alt+8`).
- **Windows:** Nâng thời hạn mã QR ghép nối từ `120s` lên **`300s` (5 phút)** (hiển thị theo giây) và tự động tạo lại khi hết hạn.

### Changed
- **Windows:** Cập nhật chú thích chạy khay hệ thống rõ ràng hơn.
- **Android:** Đổi text hướng dẫn khi có chữ trong ô nhập sang câu đầy đủ hơn, in đậm và tô màu xanh `#0D9488`.
- **Repo:** Bổ sung giấy phép [MIT](./LICENSE) và sửa lỗi không reset hint/nút `X` khi xóa ô nhập trên Windows (commit `bc8a197`).

---

## [v1.1.0] — 2026-12-20

### Added
- **Android:** Chọn ảnh qua **Android Photo Picker** (gửi ngay), hỗ trợ nhận **Share Sheet** (`image/*`, `text/plain`) và **Direct Share** shortcut.
- **Android:** Thẻ **preview ảnh nhận từ máy tính** kèm **Lightbox pinch-to-zoom** và nút lưu ảnh vào điện thoại (`Pictures/ClipboardQuickSend`).
- **Android:** Nút **"Kết nối lại"** trong section kết nối, tách thanh nút **"Gửi đến máy tính"** cố định ở đáy kèm icon gửi (`lucide:send-horizontal`), tự đổi text theo trạng thái (`"Kết nối máy tính để bắt đầu"` / `"Đang kết nối máy tính…"` / `"Chưa kết nối được máy tính"`).
- **Android & Windows:** Hộp thoại **Giới thiệu ứng dụng** (About).
- **Windows:** Phím tắt toàn cục mặc định `Ctrl+Alt+8` (bật/tắt trong Cài đặt) và thêm icon gửi vào nút **"Gửi clipboard đến điện thoại"**.

### Fixed
- **Android:** Sửa lỗi header bị dính sát status bar trên thiết bị edge-to-edge (vd: OPPO A60); tắt tự focus ô nhập khi mở app và chạm ngoài để ẩn bàn phím.

---

## [v1.0.0] — 2026-12-19

### Added
- Phát hành đầu tiên của **Clipboard Quick Send** gồm app **Windows desktop** (C++20 / Win32 / Boost.Asio & Beast / OpenSSL 3.6.5 / WIC / libwebp, đóng gói **Inno Setup `onedir`**) và **Android app** (Kotlin / OkHttp 4.12.0 / pinned WSS / Android Keystore / ZXing).
- Truyền văn bản UTF-8 & ảnh tĩnh (`PNG`, `JPEG`, `WebP`) hai chiều theo yêu cầu qua 1 cổng TLS `48721` (`WSS` điều khiển + `HTTPS` streaming `128 KiB`), ghép nối QR offline, mDNS discovery và fallback nhập IP thủ công.
- Logo *08 — Dot Matrix* đơn nguồn tại [branding/logo.svg](./branding/logo.svg) + script `scripts/sync-branding.py` (cập nhật icon Windows/installer nền trong suốt và viền chấm trắng cho launcher thích ứng).
- Đặc tả giao thức [protocol/SPEC.md](./protocol/SPEC.md), JSON Schema Draft 2020-12, bộ test vectors và báo cáo kiểm chứng Post-R5 trong [evidence/](./evidence/).

[v1.6.0]: https://github.com/codevcn/clipboard-quick-send/releases/tag/v1.6.0
[v1.5.2]: https://github.com/codevcn/clipboard-quick-send/releases/tag/v1.5.2
[v1.5.1]: https://github.com/codevcn/clipboard-quick-send/releases/tag/v1.5.1
[v1.5.0]: https://github.com/codevcn/clipboard-quick-send/releases/tag/v1.5.0
[v1.4.0]: https://github.com/codevcn/clipboard-quick-send/releases/tag/v1.4.0
[v1.3.0]: https://github.com/codevcn/clipboard-quick-send/releases/tag/v1.3.0
[v1.2.1]: https://github.com/codevcn/clipboard-quick-send/releases/tag/v1.2.1
[v1.2.0]: https://github.com/codevcn/clipboard-quick-send/releases/tag/v1.2.0
[v1.1.0]: https://github.com/codevcn/clipboard-quick-send/releases/tag/v1.1.0
[v1.0.0]: https://github.com/codevcn/clipboard-quick-send/releases/tag/v1.0.0
