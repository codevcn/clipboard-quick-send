# ADR-0004: Phát hành phiên bản Windows/Android độc lập qua `update-manifest.json`

- **Trạng thái:** Accepted
- **Ngày:** 2026-12-20

## Bối cảnh
Ban đầu (`v1.0.0–v1.5.1`), cả Windows và Android được đánh số phiên bản giống hệt nhau. Tuy nhiên, từ `v1.5.2` (hotfix riêng cho lỗi treo cứng Windows) và `v1.6.0` (chế độ chạy nền riêng cho Android), việc ép bên còn lại rebuild + upload lại binary không thay đổi vừa tốn thời gian vừa khiến người dùng tưởng nhầm có bản cập nhật mới và phải tải lại vô ích.

## Quyết định
- **Tách version theo nền tảng thay đổi:** Windows và Android chỉ tăng version khi có thay đổi thực tế trên nền tảng đó (hiện tại: Windows `v1.5.2`, Android `v1.6.0`).
- **Schema `update-manifest.json` phân nhánh độc lập:** Gồm `schemaVersion: 1`, `minProtocolVersion: 1`, và 2 object riêng `windows` (`version`, `downloadUrl`, `sha256`, `sizeBytes`, `notes`) và `android` (`versionName`, `versionCode`, ...).
- **Quy tắc phát hành:** Mỗi GitHub Release mới chỉ upload binary của nền tảng được cập nhật kèm `evidence/release-checksums.sha256`, và chỉ cập nhật nhánh tương ứng trong `update-manifest.json` sau khi Release đã upload xong (tránh trỏ manifest vào URL 404).
- **Quy ước tag (từ sau `v1.6.0`):** Giữ nguyên các tag lịch sử `v1.0.0` → `v1.6.0` (không đổi tên/xóa để không hỏng link cũ). Các bản phát hành đơn nền tảng tiếp theo dùng tiền tố rõ ràng **`windows-vX.Y.Z`** hoặc **`android-vX.Y.Z`**; nếu phát hành đồng thời cả 2 nền tảng có thể dùng tag `vX.Y.Z`. Trang `README.md` luôn giữ 2 nút tải trực tiếp cho bản Windows và Android mới nhất.

## Hệ quả
- **Ưu:** Người dùng không bị báo cập nhật giả; changelog và checksum minh bạch; dễ bảo trì khi số lượng tính năng riêng của mỗi nền tảng tăng lên.
- **Đánh đổi:** Số version giữa Windows và Android có thể lệch nhau — do đó `README.md`, `CHANGELOG.md` và `AGENTS.md` phải luôn ghi rõ phiên bản của từng nền tảng.
