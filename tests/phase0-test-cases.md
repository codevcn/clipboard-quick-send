# Danh sách Test Cases — Phase 0 (Clipboard Semantics PoC)

> [!NOTE]
> **LƯU TRỮ LỊCH SỬ (Phase 0):** Danh sách test case PoC ban đầu. Bộ kiểm thử hiện hành nằm trong `apps/windows/tests/` và `apps/android/app/src/test/` (xem [AGENTS.md](../AGENTS.md)).

> Tài liệu này định nghĩa các test case cho Phase 0. Trạng thái thực thi thực tế và bằng chứng chạy lệnh được ghi nhận trong [docs/clipboard-compatibility.md](../docs/clipboard-compatibility.md).

## A. Windows Clipboard PoC (`TC-WIN-*`)

| ID | Mô tả kịch bản | Điều kiện / Input | Kết quả kỳ vọng |
|---|---|---|---|
| `TC-WIN-01` | Đọc/ghi `CF_UNICODETEXT` chuẩn UTF-8 | Text ASCII + tiếng Việt có dấu + emoji (`🚀🧑‍💻`) + CRLF/LF | Chuyển UTF-16LE ↔ UTF-8 không mất ký tự, giữ nguyên newline, không thừa ký tự `\0` ở cuối chuỗi |
| `TC-WIN-02` | Clipboard trống | Gọi `EmptyClipboard()` rồi đọc | Báo trạng thái `EMPTY`, không crash, không trả rác |
| `TC-WIN-03` | Xử lý format không hỗ trợ (ví dụ `CF_HDROP` / custom private format) | Đặt custom registered format không thuộc text/image lên clipboard | Báo `UNSUPPORTED`, không ghi đè hoặc crash |
| `TC-WIN-04` | Đọc ảnh từ `CF_DIBV5` và chuyển PNG qua WIC | Ghi `CF_DIBV5` 32bpp BGRA có alpha (top-down hoặc bottom-up) vào clipboard | Đọc ra PNG hợp lệ, giữ nguyên kích thước pixel & giá trị RGBA (bao gồm alpha hoặc kiểm tra xử lý alpha) |
| `TC-WIN-05` | Đọc ảnh từ `CF_DIB` (24bpp/32bpp) khi không có `CF_DIBV5` | Chỉ ghi `CF_DIB` vào clipboard | WIC hoặc DIB reader decode thành PNG hợp lệ, khớp pixel |
| `TC-WIN-06` | Đọc ảnh từ registered format `"PNG"` / `"image/png"` | Chỉ ghi registered `"PNG"` (hoặc cùng `CF_DIB`) | Ưu tiên lấy raw PNG bytes nguyên vẹn nếu có registered `"PNG"` hợp lệ; kiểm tra magic bytes PNG |
| `TC-WIN-07` | Canonical logical item khi clipboard có nhiều format ảnh cùng lúc | Ghi đồng thời `"PNG"`, `CF_DIBV5`, `CF_DIB` của cùng một ảnh | `inspect` liệt kê đủ formats hệ thống, nhưng tầng logical adapter chỉ xuất **đúng 1 logical image item** (không nhân bản thành 3 item) |
| `TC-WIN-08` | Ghi ảnh xuống Windows clipboard | Nạp file PNG đầu vào, ghi vào clipboard (`PNG` + `CF_DIBV5` / `CF_DIB`) | Mở clipboard đọc lại được; không giữ lock clipboard; không double-free `HGLOBAL` sau `SetClipboardData` |
| `TC-WIN-09` | Clipboard bị process khác giữ lock | Process/thread phụ gọi `OpenClipboard` giữ lock trong thời gian ngắn (ví dụ 300ms hoặc >1s) | PoC retry ngắn có giới hạn; nếu hết retry trả `CLIPBOARD_LOCKED` gọn, không treo vô hạn |
| `TC-WIN-10` | Chống ảnh quá kích thước / decompression bomb | Ảnh có metadata vượt `maxWidth`/`maxHeight`/`maxPixels` hoặc payload vượt `maxBytes` | Từ chối trước khi cấp phát buffer pixel lớn; không OOM, không ghi clipboard |
| `TC-WIN-11` | Tương thích Paste trên ứng dụng Windows thực tế | Paste text vào Notepad/Chrome; Paste ảnh vào Paint / Chrome / Edge / Snipping Tool | App đích nhận và dán đúng nội dung (test thủ công / UI automation) |

## B. Android Clipboard PoC (`TC-AND-*`)

| ID | Mô tả kịch bản | Điều kiện / Input | Kết quả kỳ vọng |
|---|---|---|---|
| `TC-AND-01` | Đọc/ghi `ClipData` plain text (Unicode + emoji + newline) | Text tiếng Việt + emoji + nhiều dòng | `setPrimaryClip` + `getPrimaryClip` đọc lại chính xác UTF-8, `ClipDescription` có `text/plain` |
| `TC-AND-02` | Đánh dấu text nhạy cảm (`EXTRA_IS_SENSITIVE`) trên API 33+ | Ghi text với `PersistableBundle` `EXTRA_IS_SENSITIVE = true` | Ghi clipboard thành công trên API 33+, flag được giữ trong `ClipDescription.extras` |
| `TC-AND-03` | Clipboard trống | `clearPrimaryClip()` (API 28+) | `hasPrimaryClip()` trả false hoặc `EMPTY`, không crash |
| `TC-AND-04` | Ghi image URI qua app-owned `ContentProvider` & Paste ở app **khác UID** | `poc-app` ghi `content://com.cliptransfer.poc.clipboard/items/<id>` với `image/png`; mở `paste-target` (UID khác) đọc clipboard | `paste-target` đọc được MIME `image/png`, đọc trọn stream ảnh qua `ContentResolver.openInputStream()`, SHA-256 khớp 100% |
| `TC-AND-05` | Đọc image URI từ app nguồn bên thứ ba | Copy ảnh từ app ngoài (Chrome/Files/Gallery/WebView hoặc `paste-target` tạo URI) rồi mở `poc-app` bấm Read | `poc-app` đọc được stream qua `ContentResolver` mà không giả định URI là file path |
| `TC-AND-06` | `ContentProvider` URI vẫn đọc được sau khi `poc-app` rời foreground | `poc-app` đặt image URI vào clipboard, chuyển sang `paste-target` (hoặc kill `poc-app` rồi mở `paste-target` test lại) | `paste-target` vẫn paste được trong thời gian cache TTL; nếu process bị OS kill, hành vi grant URI được ghi nhận rõ |
| `TC-AND-07` | Multi-item `ClipData` (nhiều text items) | Tạo `ClipData` có 2 `ClipData.Item` text | `poc-app` đọc được đúng `itemCount = 2` theo thứ tự; kiểm tra xem `paste-target` / app hệ thống (`EditText`) paste ra item đầu hay cả 2 |
| `TC-AND-08` | Mixed `ClipData` (text + image URI trong cùng clip) | Tạo `ClipData` có 1 text item và 1 image URI item | `poc-app` đọc được cả 2 item với đúng kind/MIME; ghi nhận app đích hỗ trợ hay bỏ qua item nào khi Paste |
| `TC-AND-09` | Android 10+ background clipboard read restriction | Bấm `Delayed Background Read (5s)`, nhấn Home đưa `poc-app` ra background trước khi timer đọc `getPrimaryClip()` | Hệ điều hành từ chối đọc clipboard khi không có window focus (`getPrimaryClip()` trả `null` hoặc rỗng trên API 29+); app ghi nhận rõ trạng thái `BACKGROUND_RESTRICTED` mà không cố bypass |
| `TC-AND-10` | Bảo vệ ảnh lớn / stream checksum trên Android | Image stream vượt ngưỡng `maxImageBytes` hoặc pixel dimensions vượt ngưỡng | Từ chối an toàn trước khi decode full bitmap (`inJustDecodeBounds = true`), không OOM |

## C. Cross-Platform Semantics Mapping (`TC-XPLAT-*`)

| ID | Kịch bản ánh xạ | Kỳ vọng chuẩn hóa cho Protocol Design (Task 002) |
|---|---|---|
| `TC-XPLAT-01` | Windows multi-format image (`PNG` + `CF_DIBV5` + `CF_DIB`) → Android | Gửi đúng **1** `ClipboardItem(kind=IMAGE, mimeType=image/png)`; Android nhận 1 file PNG và set 1 `ClipData` URI |
| `TC-XPLAT-02` | Android single image URI (`image/png` / `image/jpeg` / `image/webp`) → Windows | Android stream raw bytes; Windows decode bằng WIC và đặt `PNG` + `CF_DIBV5` + `CF_DIB` lên clipboard Windows để mọi app Win32/hiện đại đều paste được |
| `TC-XPLAT-03` | Android multi-item `ClipData` (N > 1 items) → Windows | Giữ nguyên danh sách N items trong payload; Windows hiển thị mini chooser cho phép chọn 1 item đưa lên system clipboard |
| `TC-XPLAT-04` | Mixed text + image `ClipData` | Hỗ trợ đọc/biểu diễn trong model, nhưng cảnh báo mức độ tương thích app đích theo kết quả `TC-AND-08` |
