# Quyết định kiến trúc (Architecture Decision Records — ADR)

ADR ghi lại **vì sao** dự án chọn một giải pháp thay vì phương án khác. File ADR cũ **không bị xóa** — khi đổi hướng, tạo ADR mới và cập nhật trạng thái ADR cũ thành `Superseded by ADR-XXXX`.

## Danh sách ADR

| Số | Quyết định | Trạng thái | Ngày |
| :--- | :--- | :--- | :--- |
| [0001](./0001-android-updater-level-1.md) | Chuyển Android updater về Mức 1 (bỏ `REQUEST_INSTALL_PACKAGES`) | Accepted | 2026-12-20 |
| [0002](./0002-win32-cleanup-over-std-filesystem.md) | Thay `std::filesystem::remove_all` / `directory_iterator` bằng Win32 API có giới hạn | Accepted | 2026-12-20 |
| [0003](./0003-android-fgs-special-use.md) | Dùng Foreground Service `specialUse` tùy chọn (mặc định Tắt) cho nhận nền Android | Accepted | 2026-12-20 |
| [0004](./0004-split-platform-versioning-and-manifest.md) | Phát hành phiên bản Windows/Android độc lập qua `update-manifest.json` | Accepted | 2026-12-20 |

## Mẫu tạo ADR mới (`NNNN-tieu-de-ngan.md`)

```markdown
# ADR-NNNN: <Tiêu đề ngắn>

- **Trạng thái:** Proposed | Accepted | Superseded by ADR-XXXX
- **Ngày:** YYYY-MM-DD

## Bối cảnh
Vấn đề thực tế hoặc ràng buộc gặp phải là gì?

## Quyết định
Chọn phương án nào và các chi tiết bắt buộc phải giữ.

## Hệ quả
Ưu điểm, đánh đổi và lưu ý cho các lần sửa sau.
```
