# Kế hoạch PoC Phase 0 — Validate Clipboard Semantics

> [!NOTE]
> **LƯU TRỮ LỊCH SỬ (Phase 0):** Kế hoạch này đã hoàn tất trước khi triển khai sản phẩm. Xem tài liệu hiện hành tại [docs/README.md](./README.md).

> Căn cứ: Task 001 & Mục 25 trong [clipboard-transfer-project-handover.md](../clipboard-transfer-project-handover.md)

## 1. Mục tiêu Phase 0

Chứng minh bằng code chạy thực tế (không suy đoán) toàn bộ ngữ nghĩa đọc/ghi clipboard trên **Windows 10/11** và **Android** trước khi thiết kế protocol mạng (Phase 1–2) hay giao diện sản phẩm đầy đủ (Phase 4):

1. **Định dạng & mã hóa dữ liệu (Text & Image):**
   - Windows: đọc/ghi `CF_UNICODETEXT` (UTF-16LE ↔ UTF-8, bảo toàn Unicode, emoji surrogate pairs, CRLF/LF); đọc/ghi ảnh với `CF_DIBV5`, `CF_DIB`, và registered format `"PNG"` / `"image/png"`, dùng WIC để chuyển DIB/DIBV5 ↔ PNG không làm hỏng pixel.
   - Android: đọc/ghi `ClipData` text (`CharSequence`, `coerceToText`), đọc `ClipData.Item.uri` qua `ContentResolver` (`openInputStream`, MIME sniffing, `OpenableColumns.SIZE`), ghi ảnh qua app-owned `ContentProvider` với `FLAG_GRANT_READ_URI_PERMISSION`.
2. **Ngữ nghĩa Canonical Logical Item vs Multi-Item:**
   - Chứng minh trên Windows: một nội dung ảnh có thể xuất hiện đồng thời dưới `CF_DIBV5`, `CF_DIB`, `CF_BITMAP`, `PNG` — chỉ ánh xạ thành **1 logical item** theo thứ tự ưu tiên, tuyệt đối không nhân bản thành nhiều item.
   - Chứng minh trên Android: một `ClipData` có thể mang nhiều `ClipData.Item` (ví dụ 2 text items, 2 image URIs, hoặc mixed text + image URI). Ghi nhận cách giữ nguyên thứ tự item và kiểm tra thực tế mức độ tương thích khi app đích Paste.
3. **Vòng đời, quyền truy cập & ràng buộc hệ điều hành:**
   - Windows: `OpenClipboard(hwnd)` với hidden message-only window (`HWND_MESSAGE`), snapshot nhanh ra buffer riêng rồi `CloseClipboard()` ngay, xử lý retry ngắn khi clipboard đang bị process khác lock, tuân thủ quy tắc chuyển ownership `HGLOBAL` khi `SetClipboardData()` thành công.
   - Android: kiểm chứng hành vi Android 10+ (API 29+) chặn đọc clipboard khi app ở background (không focus), kiểm chứng app đích **khác UID** có thể đọc `content://` image URI do app PoC đặt vào clipboard kể cả sau khi app PoC rời foreground (trong vòng đời cache TTL), và kiểm tra `ClipDescription.EXTRA_IS_SENSITIVE` trên API 33+.
4. **Giới hạn an toàn chống cạn kiệt tài nguyên (Decompression Bomb / OOM):**
   - Áp đặt giới hạn kích thước byte và kích thước pixel tối đa (`maxWidth`, `maxHeight`, `maxPixels`, `maxFileSizeBytes`) trước khi decode toàn bộ bitmap.

## 2. Kiến trúc PoC tối thiểu (Không networking, không clipboard listener)

- **Tuyệt đối không dùng** `AddClipboardFormatListener` (Windows) hoặc `OnPrimaryClipChangedListener` (Android).
- Mọi thao tác đọc/ghi clipboard chỉ xảy ra khi người dùng hoặc test harness bấm nút / gọi lệnh trực tiếp.

### Thành phần Windows (`apps/windows/`)
- `clip_poc.exe`: công cụ C++20 + Win32 + WIC chạy được ở hai chế độ:
  - **CLI subcommands** (`inspect`, `read-text`, `write-text`, `read-image`, `write-image`, `lock-test`, `self-test`): phục vụ kiểm thử tự động lặp lại được và kiểm chứng giao tiếp với clipboard hệ thống thật.
  - **Minimal Win32 GUI/tray-less window (`--gui`)**: cửa sổ Win32 tối thiểu có nút `Inspect Clipboard`, `Read & Save`, `Write Test Text`, `Write Test Image` để test thủ công Paste qua lại với Notepad, Paint, Chrome/Edge, Snipping Tool.

### Thành phần Android (`apps/android/`)
- **`poc-app` (`com.cliptransfer.poc`)**: ứng dụng Kotlin/JVM + Android Views/XML gồm:
  - Màn hình chính hiển thị nội dung `getPrimaryClip()` hiện tại (số lượng item, `ClipDescription` MIME types, text preview, image stream metadata + SHA-256 + kích thước).
  - Các nút chủ động: `Read Current Clipboard`, `Write Sample Text`, `Write Sensitive Text`, `Write Sample Image (ContentProvider)`, `Write Multi-Item Clip (2 Texts)`, `Write Mixed Clip (Text + Image)`, `Delayed Background Read Test (5s)` (để test Android 10+ chặn background read).
  - `ClipboardImageProvider` (`ContentProvider` riêng của app): phục vụ `query()`, `getType()`, `getStreamTypes()`, `openFile()`, `openAssetFile()` cho ảnh trong app-private cache với TTL/quota.
  - Instrumented test (`androidTest`) + unit test (`test`) xác thực đọc/ghi clip và URI stream.
- **`paste-target` (`com.cliptransfer.pastetarget`)**: ứng dụng Android **khác package / khác UID** chạy độc lập để kiểm chứng `ContentProvider` URI permission khi Paste giữa hai app thật trên Android 16 (API 36), kết hợp test thử trên các app hệ thống sẵn có trên emulator (Chrome/Messages/WebView/Files nếu có).

## 3. Tiêu chí hoàn thành Phase 0

1. Toàn bộ test suite Windows (`clip_poc.exe self-test` + kiểm tra clipboard thật) chạy pass 100% và có log thực nghiệm.
2. Android PoC (`poc-app` + `paste-target`) build thành APK, cài đặt và chạy thực tế trên Android Emulator (API 36) / thiết bị thật qua `adb`, kiểm chứng đủ text, image URI cross-app, multi-item, và background restriction.
3. Tài liệu hóa đầy đủ bảng format thực tế, hành vi multi-item, giới hạn kích thước/pixel đề xuất ban đầu, và những điểm cần chốt UX trong [docs/clipboard-compatibility.md](./clipboard-compatibility.md).
