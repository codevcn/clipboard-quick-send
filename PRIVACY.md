# Chính sách quyền riêng tư — Clipboard Quick Send

> Áp dụng cho **Windows `v1.5.2`** và **Android `v1.6.0`** (cập nhật: `2026-12-20`).  
> Triết lý thiết kế: **Local-first · On-demand · No Cloud · No Tracking**.

## 1. Dữ liệu xử lý & không thu thập

| Loại dữ liệu | Cách xử lý |
| :--- | :--- |
| **Văn bản / ảnh trong clipboard** | Chỉ đọc và truyền khi bạn chủ động bấm gửi (hoặc chia sẻ vào ứng dụng qua Share Sheet / Photo Picker). **Không** theo dõi clipboard nền. |
| **Lịch sử clipboard** | **Không** lưu lịch sử clipboard. |
| **Analytics / Telemetry / Tracking** | **Không** thu thập. Không tích hợp Firebase, Sentry, Google Analytics hay máy chủ thu thập số liệu riêng. |
| **Danh bạ, micro, vị trí** | **Không** yêu cầu quyền truy cập. |
| **Camera (Android)** | Chỉ dùng để quét mã QR ghép nối cục bộ. |
| **Thư viện ảnh (Android)** | Dùng **Android Photo Picker**, không xin quyền đọc toàn bộ thư viện ảnh. |

## 2. Kết nối mạng

1. **Mạng nội bộ LAN (cổng TLS `48721`):** Toàn bộ dữ liệu clipboard đi trực tiếp giữa điện thoại và máy tính qua `WSS` + `HTTPS` (TLS 1.2+, ưu tiên TLS 1.3), kiểm tra ghim chứng chỉ (`certSha256` / `SPKI` + `SAN`). Không đi qua máy chủ đám mây.
2. **Kiểm tra cập nhật tùy chọn (GitHub):** Mặc định bật, chạy tối đa mỗi **12 giờ** tới:
   - `https://raw.githubusercontent.com/codevcn/clipboard-quick-send/main/update-manifest.json`
   - `https://github.com/codevcn/clipboard-quick-send/releases/...` (chỉ khi bạn bấm tải/cập nhật).
   - Ứng dụng **không** gửi nội dung clipboard, tên máy hay Device ID trong request cập nhật. Tuy nhiên, như mọi request HTTPS thông thường, địa chỉ **IP công cộng** và `User-Agent` cơ bản của máy vẫn hiển thị với hạ tầng GitHub/CDN. Bạn có thể tắt hoàn toàn trong **Cài đặt**.

## 3. Dữ liệu lưu cục bộ trên thiết bị

- **Windows:**
  - Khóa và thiết bị tin cậy: `%LOCALAPPDATA%\ClipboardQuickSend\` (`server_identity.dpapi.bin`, `trusted_devices.dpapi.bin`, mã hóa bằng **Windows DPAPI** theo `CurrentUser`).
  - Cấu hình ứng dụng: `%LOCALAPPDATA%\ClipboardQuickSend\settings.json`.
  - Tệp tạm truyền/nhận và gói cập nhật: thư mục tạm hệ thống (`%TEMP%`), dọn tự động sau mỗi lượt truyền hoặc quá hạn (gói `ClipboardQuickSend-Update-*` quá 1 giờ / `.part`).
- **Android:**
  - Khóa ghép nối và cấu hình: `clipqs_trust_vault.bin` trong vùng riêng của app, mã hóa bằng **Android Keystore (`AES-256-GCM`)**.
  - Android Manifest đặt `android:allowBackup="false"`, `android:usesCleartextTraffic="false"` và [data_extraction_rules.xml](./apps/android/app/src/main/res/xml/data_extraction_rules.xml) loại trừ `sharedpref` và `file` khỏi cloud backup / device transfer.
  - Bộ đệm tạm: `outgoing_staging/` và `incoming_staging/` trong `cacheDir` (tự xóa khi hoàn tất/hủy/mở lại app); `clipboard_cache/` của `ClipboardImageProvider` giữ ảnh tạm **tối đa 30 phút** (hoặc giới hạn dung lượng) để hỗ trợ dán sang app khác và xem preview.
  - **Ngoại lệ lưu ảnh lâu dài (chỉ khi bạn cho phép):** khi bạn bấm **"Lưu ảnh vào điện thoại"** hoặc bật **"Tự động lưu ảnh nhận được vào Thư viện"**, ảnh sẽ được lưu vào `Pictures/ClipboardQuickSend` qua MediaStore (Android 10+) hoặc thư mục bạn chọn (Android 8–9).

## 4. Chế độ chạy nền tùy chọn trên Android (`v1.6.0+`)

- Công tắc **"Chạy nền chờ nhận từ máy tính"** **mặc định Tắt**.
- Khi bật: ứng dụng chạy foreground service (`specialUse`, `lan_clipboard_receiver`) chỉ để giữ 1 kết nối LAN chờ nhận và rung/hiện thông báo khi máy tính gửi sang — **không** đọc clipboard nền.
- Thông báo đến dùng `VISIBILITY_PRIVATE`, **không** hiển thị nội dung văn bản clipboard trên màn hình khóa; chạm 1 lần mới mở ứng dụng và nạp vào Clipboard. Có nút **Tắt** ngay trên thông báo nền.

## 5. Quyền kiểm soát & xóa dữ liệu

- Tắt tự động kiểm tra cập nhật bất kỳ lúc nào trong **Cài đặt** (cả Windows và Android).
- Tắt chế độ chạy nền trong **Cài đặt** Android hoặc bấm **Tắt** trên thông báo nền.
- Ngắt ghép nối / thu hồi thiết bị tin cậy ngay trong **Cài đặt** (Windows) hoặc hộp thoại **Cài đặt → Ngắt ghép nối** (Android).
- Gỡ cài đặt ứng dụng (và xóa thư mục `%LOCALAPPDATA%\ClipboardQuickSend\` trên Windows nếu muốn xóa sạch toàn bộ cấu hình/khóa). Ảnh bạn đã lưu vào `Pictures/ClipboardQuickSend` cần tự xóa trong Thư viện nếu không còn dùng.

## 6. Bảo mật

Xem cơ chế mã hóa, ghim chứng chỉ và giới hạn bảo mật đã biết tại [protocol/SPEC.md](./protocol/SPEC.md) và [docs/decisions/](./docs/decisions/). Lưu ý: xác minh `SHA-256` từ `update-manifest.json` đảm bảo toàn vẹn khi tải, nhưng không thay thế chữ ký mã ngoại tuyến (Authenticode / Ed25519) nếu tài khoản GitHub bị chiếm quyền.
