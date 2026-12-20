# Roadmap & Backlog

> Tài liệu này thuộc **Tầng 1 (Backlog & Trạng thái)**, đồng bộ trực tiếp với [GitHub Issues](https://github.com/codevcn/clipboard-quick-send/issues).  
> Khi bắt đầu làm một mục: chuyển nhãn `status:backlog` → `status:planned` → `status:in-progress` trên GitHub Issue, và sau khi hoàn tất thì cập nhật `docs/features/`, `CHANGELOG.md` rồi đóng Issue.

## Quy ước nhãn (4 trục)

- **Nền tảng:** `platform:windows`, `platform:android`, `platform:protocol`
- **Loại:** `type:feature`, `type:bug`, `type:chore`
- **Mảng:** `area:ux`, `area:security`, `area:network`, `area:storage`
- **Trạng thái:** `status:backlog`, `status:planned`, `status:in-progress`

## Backlog hiện tại (chưa chốt phiên bản)

| Issue | Tính năng dự kiến | Nền tảng | Mảng | Trạng thái | Lưu ý kỹ thuật / bảo mật chính |
| :--- | :--- | :--- | :--- | :--- | :--- |
| [#1](https://github.com/codevcn/clipboard-quick-send/issues/1) | Tự động dò quét & ghép nối thiết bị LAN không cần QR (kiểu LocalSend) | Windows, Android, Protocol | `network`, `security`, `ux` | `backlog` | Vẫn phải giữ **TLS pinning** + xác nhận 2 phía (đề xuất mã ngắn SAS / fingerprint); không giữ `MulticastLock` liên tục ở nền; cần viết ADR & cập nhật `protocol/SPEC.md` trước khi code. |
| [#2](https://github.com/codevcn/clipboard-quick-send/issues/2) | Tùy chọn tự động lưu ảnh nhận được vào thư mục trên máy | Windows | `storage`, `ux` | `backlog` | Mặc định **Tắt**; cần chốt hành vi *(copy clipboard + lưu file)* hay *(chỉ lưu file)*; lưu định dạng gốc đã verify `SHA-256`; tuân thủ [ADR-0002](./decisions/0002-win32-cleanup-over-std-filesystem.md). |
| [#3](https://github.com/codevcn/clipboard-quick-send/issues/3) | Cấu hình đường dẫn thư mục tự động lưu ảnh trong Cài đặt | Windows, Android | `storage`, `ux`, `security` | `backlog` | Phụ thuộc `#2` cho Windows (`IFileOpenDialog` + `settings.json`). Android bắt buộc dùng **SAF `ACTION_OPEN_DOCUMENT_TREE`**, **không** thêm `MANAGE_EXTERNAL_STORAGE` để tránh cảnh báo Play Protect ([ADR-0001](./decisions/0001-android-updater-level-1.md)). |

## Câu hỏi thiết kế cần chốt trước khi triển khai

- **Cho `#1` (ghép nối kiểu LocalSend):** Giữ QR làm phương án dự phòng và chọn độ dài mã xác minh (vd: 6 chữ số SAS) + thời gian chờ xác nhận chấp nhận trên thiết bị kia.
- **Cho `#2` (lưu ảnh Windows):** Khi bật tự động lưu, ảnh có đồng thời copy vào clipboard Windows hay có thêm lựa chọn *"chỉ lưu file, không ghi đè clipboard"*?
- **Cho `#3` (chọn thư mục):** Khi thư mục tùy chỉnh bị xóa / mất quyền truy cập (nhất là URI SAF trên Android), tự fallback về `Pictures/ClipboardQuickSend` hay dừng lưu và báo lỗi?

## Đã hoàn thành

Toàn bộ lịch sử tính năng đã phát hành (`v1.0.0` → Android `v1.6.0` / Windows `v1.5.2`) được ghi tại [../CHANGELOG.md](../CHANGELOG.md).
