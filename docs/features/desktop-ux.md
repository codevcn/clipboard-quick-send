# Giao diện & Trải nghiệm Desktop (Windows)

> Áp dụng cho **Windows `v1.5.2`**.

## 1. Hành vi người dùng (UX)

- **Tiêu đề & trạng thái kết nối:** Chấm tròn trạng thái lớn bên trái tiêu đề (xanh `#0D9488` khi đã kết nối, xám khi chưa kết nối). Chấm tròn cam `#F59E0B` xuất hiện trên thanh tiêu đề & menu khay hệ thống khi có bản cập nhật mới.
- **Ô nhập văn bản nhanh:**
  - Để trống rồi gửi → lấy dữ liệu hiện tại từ clipboard Windows.
  - Có văn bản → tự copy vào clipboard Windows trước rồi gửi; hiện nút `X` xóa ô nhập và đổi dòng gợi ý tương ứng (reset chính xác cả khi xóa hết bằng nút `X`, `Ctrl+A` + `Backspace`, hoặc `WM_SETTEXT`).
  - **`Enter`** để gửi, **`Shift+Enter`** để xuống dòng.
  - Nhấn vào bất kỳ vùng trống nào ngoài ô nhập để bỏ focus (`WM_LBUTTONDOWN` → `SetFocus(hwnd_)`).
- **Nút hành động chính:**
  - Khi đã kết nối: **"Gửi clipboard đến điện thoại"** kèm icon gửi (`lucide:send-horizontal`).
  - Khi chưa kết nối: đổi thành **"Kết nối điện thoại để bắt đầu"** và ẩn icon gửi.
- **Nút phụ & điều khiển cửa sổ:**
  - **Ghép nối (QR):** Có icon QR, dùng phong cách nút chuẩn hệ thống (`DrawFrameControl` / `DFCS_BUTTONPUSH`).
  - **Cài đặt:** Nút icon Settings (`lucide:settings`, có tooltip).
  - **Ẩn ứng dụng:** Ẩn xuống khay hệ thống (vẫn chờ nhận dữ liệu LAN, không theo dõi clipboard nền). Phím **`Esc`** cũng thực hiện ẩn ứng dụng.
  - **Không ẩn, thoát hoàn toàn:** Thoát hẳn tiến trình ngay lập tức.
- **Cửa sổ Cài đặt & Giới thiệu:**
  - Nút **"Lưu thay đổi"** có icon Save (`lucide:save`) bên trái chữ.
  - Tùy chọn khởi động cùng Windows, ẩn xuống khay hệ thống khi bấm `[X]` (chú thích rõ: *"Không ngầm theo dõi clipboard, bạn thoát hẳn ứng dụng bằng icon ở khay hệ thống"*), tự động kiểm tra cập nhật (12h), và quản lý/thu hồi thiết bị tin cậy.
  - **Phím tắt toàn cục:** Bật/tắt và tự đặt tổ hợp phím (chỉ cho phép tổ hợp `Ctrl` / `Alt` / `Shift` + phím; mặc định **`Ctrl+Alt+8`**).
  - **Giới thiệu (About):** Hiển thị phiên bản, cổng TLS, trạng thái mDNS, link GitHub và giấy phép bên thứ ba; logo *Dot Matrix* đặt trên nền tối để chấm trắng nổi bật rõ ràng.

## 2. Ràng buộc kỹ thuật

- Một tiến trình Win32 duy nhất (`apps/windows/src/ui/`); không cần Electron/WebView2.
- Cấu hình lưu tại `%LOCALAPPDATA%\ClipboardQuickSend\settings.json`; khóa/thiết bị tin cậy lưu bằng DPAPI (`CurrentUser`).
- Nút owner-draw có icon (`send-action.ico`, `qr-action.ico`, `settings-action.ico`, `save-action.ico`) dùng `DrawFrameControl` để đồng bộ với classic Win32 `BS_PUSHBUTTON` (không lệch kiểu với non-manifested theme).
- Bộ cài **Inno Setup `onedir`** (`installer/ClipboardQuickSend.iss`) cài firewall rule `Clipboard Quick Send (LAN TLS)` (`Private`/`Domain`, `LocalSubnet`) khi chạy quyền Admin UAC.

## 3. Mã nguồn chính

- `apps/windows/src/ui/main_window.cpp`
- `apps/windows/src/ui/settings_dialog.cpp`
- `apps/windows/src/ui/pairing_dialog.cpp`
- `apps/windows/src/ui/tray_icon.cpp`
- `apps/windows/src/ui/app_controller.cpp`
