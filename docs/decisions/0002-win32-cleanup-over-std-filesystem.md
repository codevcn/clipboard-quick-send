# ADR-0002: Thay `std::filesystem::remove_all` / `directory_iterator` bằng Win32 API có giới hạn

- **Trạng thái:** Accepted
- **Ngày:** 2026-12-20

## Bối cảnh
Ở Windows `v1.5.1`, ứng dụng desktop bị treo cứng (`Responding: False`, 1 thread ăn `100% CPU` liên tục hơn 5 phút, UI và IO đều đứng) sau khi ngắt kết nối trong lúc gửi ảnh từ điện thoại. Phân tích live bằng `gdb` + `objdump` xác định stack trace kẹt trong lời gọi `std::filesystem::remove_all()` thuộc `cleanup_transfer()` khi đang giữ `TransferCoordinator::mutex_`.

Nguyên nhân gốc là lỗi vòng lặp vô hạn trên Windows trong `libstdc++` của **MSYS2 GCC 15.2.0 (`PR libstdc++/127555`)**. Vì `mutex_` bị giữ suốt lúc kẹt, cả luồng UI (`active_peer()`) lẫn luồng mạng (`on_wss_connected()`) đều bị khóa dây chuyền.

## Quyết định
1. Trong `apps/windows/src/clipboard/temp_transfer_storage.cpp` và `apps/windows/src/update/update_manager.cpp`, thay toàn bộ `std::filesystem::remove_all()` và `std::filesystem::directory_iterator()` bằng Win32 API thuần có giới hạn cứng:
   - `FindFirstFileW` / `FindNextFileW` / `DeleteFileW` / `RemoveDirectoryW` / `GetFileAttributesW`.
   - Giới hạn độ sâu (`max_depth = 4`), số entry tối đa (`max_entries = 1024` cho `cleanup_transfer` / `2048` cho `purge_all` / `256` cho dọn gói update tạm).
   - Bỏ qua `FILE_ATTRIBUTE_REPARSE_POINT` và xóa thuộc tính read-only trước khi xóa tệp.
2. Trong `TransferCoordinator::on_wss_disconnected()`, **nhả `mutex_` trước** khi gọi `abort_cb` và `cleanup_transfer()`.
3. Bổ sung bài test hồi quy `test_temp_storage_win32_cleanup_regression()` trong `apps/windows/tests/clipqs_tests.cpp`.

## Hệ quả
- **Ưu:** Loại bỏ hoàn toàn khả năng kẹt CPU 100% và deadlock giữa IO / UI trên bản build MSYS2 GCC 15.2.0.
- **Lưu ý còn lại:** Các lời gọi đơn lẻ không đệ quy như `std::filesystem::temp_directory_path()`, `file_size()`, `remove()`, `rename()`, `exists()` vẫn còn ở một số nơi — chỉ cấm duyệt/xóa cây đệ quy bằng `libstdc++` (`remove_all`, `directory_iterator`, `recursive_directory_iterator`).
