# Báo cáo Phase 0 — Clipboard Compatibility & Semantics Validation

> **Trạng thái:** Tham chiếu lịch sử (Phase 0 PoC, hoàn tất `2026-12-19` — kết quả ngữ nghĩa clipboard Windows/Android vẫn hữu ích; trạng thái sản phẩm hiện hành xem tại [docs/README.md](./README.md)).  
> **Kế hoạch & Test Cases liên quan:** [phase0-plan.md](./phase0-plan.md) · [phase0-test-cases.md](../tests/phase0-test-cases.md)  
> **Code PoC:** [apps/windows/](../apps/windows/) · [apps/android/](../apps/android/)

---

## 1. Môi trường kiểm thử thực tế

### Windows
- **Hệ điều hành:** Windows 10/11 Host (`10.0.26300`).
- **Toolchain sử dụng:** MSYS2 UCRT64 `g++.exe` 15.2.0 (`-std=c++20`) + CMake 3.22.1 + Ninja (do máy hiện chưa cài MSVC / Visual Studio Build Tools; `CMakeLists.txt` hỗ trợ cả MSVC và MinGW UCRT64).
- **Win32 APIs:** `user32` (`OpenClipboard`, `EnumClipboardFormats`, `SetClipboardData`), `ole32`, `windowscodecs` (WIC), `bcrypt` (Windows CNG SHA-256).
- **Tương tác bên thứ ba đã kiểm chứng:** PowerShell 5.1 (`Set-Clipboard` / `Get-Clipboard`), .NET WinForms (`System.Windows.Forms.Clipboard`), và WPF (`System.Windows.Clipboard` / `PresentationCore`).

### Android
- **Thiết bị chạy thực tế:** Điện thoại thật `samsung SM-A505F` (`R58M48142LT`), **Android 11 (API 30)**, One UI.
  - *Ghi chú về emulator:* Đã tạo AVD `clip_poc_api36` (Android 16 / API 36, `google_apis/x86_64`), nhưng khi boot headless với SwiftShader trên host này, `system_server` bị watchdog khởi động lại vòng lặp (`PID 775` → `PID 8203`) trong lúc `dex2oat64` lần đầu nên đã dừng emulator và thực hiện kiểm thử trực tiếp trên máy thật `SM-A505F` theo xác nhận của người dùng.
- **Toolchain:** Gradle 8.13, AGP 8.13.0, Kotlin/JVM 2.3.20, Android Views + XML (`minSdk = 26`, `compileSdk = 36`, `targetSdk = 36` — các mốc SDK tạm cho PoC).
- **Kiến trúc kiểm thử:** 2 APK độc lập (2 Linux UID khác nhau): `:poc-app` (`com.cliptransfer.poc`, UID `10057`) và `:paste-target` (`com.cliptransfer.pastetarget`, UID `10062`).

---

## 2. Kết quả & Phát hiện trên Windows Clipboard

### 2.1. Bảng format thực tế quan sát được

| Nguồn ghi clipboard | Danh sách format `EnumClipboardFormats` (theo thứ tự) | Canonical Logical Item | Ghi chú kỹ thuật |
|---|---|---|---|
| `clip_poc write-text` (chỉ đặt `CF_UNICODETEXT`) | `CF_UNICODETEXT` → `CF_LOCALE` → `CF_TEXT` → `CF_OEMTEXT` | `TEXT` (`CF_UNICODETEXT`) | Windows tự động synthesize `CF_LOCALE`, `CF_TEXT`, `CF_OEMTEXT` ở phía sau. Đọc lại `CF_UNICODETEXT` giữ nguyên tiếng Việt và emoji (`🚀 🧑‍💻`). |
| PowerShell `Set-Clipboard -Value` (OLE/WinForms) | `DataObject` → `CF_UNICODETEXT` → `Ole Private Data` → `CF_LOCALE` → `CF_TEXT` → `CF_OEMTEXT` | `TEXT` (`CF_UNICODETEXT`) | 6 formats đều đại diện cho cùng 1 chuỗi text; đọc qua `CF_UNICODETEXT` khớp SHA-256 100%. |
| PowerShell `Set-Clipboard -Path` (File copy) | `DataObject` → `CF_HDROP` → `FileNameW` → `FileName` → `Ole Private Data` | `UNSUPPORTED` | `has_hdrop = true`, không có `CF_UNICODETEXT` hay ảnh; từ chối sạch ngoài phạm vi MVP. |
| Custom private format | `ClipTransferPoc.CustomBinaryFormat` | `UNSUPPORTED` | Phân loại `UNSUPPORTED`, không crash, không ghi đè. |
| `clip_poc write-image` (đặt `PNG` + `CF_DIBV5` + `CF_DIB`) | `PNG` → `CF_DIBV5` → `CF_DIB` → `CF_BITMAP` | `IMAGE` (chọn `PNG`) | Có ≥3 formats nhưng ánh xạ thành **đúng 1 logical image item**. Ưu tiên lấy raw `PNG` nguyên vẹn không re-encode. |
| Chỉ đặt `CF_DIBV5` (32bpp BGRA có alpha) | `CF_DIBV5` → `CF_BITMAP` → `CF_DIB` | `IMAGE` (chọn `CF_DIBV5`) | Windows tự synthesize `CF_BITMAP` và `CF_DIB` phía sau. Chuyển WIC sang PNG giữ nguyên từng byte RGBA + kênh alpha. |
| Chỉ đặt `CF_DIB` (24bpp `BI_RGB` hoặc 32bpp top-down) | `CF_DIB` → `CF_BITMAP` → `CF_DIBV5` | `IMAGE` (chọn `CF_DIB`) | Windows tự synthesize `CF_BITMAP` và `CF_DIBV5` phía sau. Chọn format xuất hiện trước trong `EnumClipboardFormats` giúp đọc thẳng `CF_DIB` mà không kích hoạt OS synthesize `CF_DIBV5`. |
| WinForms `Clipboard.SetImage(Bitmap)` | `DataObject` → `System.Drawing.Bitmap` → `CF_BITMAP` → `Ole Private Data` → `CF_DIB` → `CF_DIBV5` | `IMAGE` (`CF_DIB` / `CF_DIBV5`) | Chuyển sang PNG 48×32 thành công (167 bytes). |

### 2.2. Những phát hiện kỹ thuật quan trọng trên Windows

1. **Thứ tự `EnumClipboardFormats` phân biệt format gốc và format synthesized:**  
   Khi app chỉ gọi `SetClipboardData(CF_DIB, ...)`, Windows tự sinh thêm `CF_BITMAP` và `CF_DIBV5` nhưng luôn xếp format gốc do app đặt lên trước (`[CF_DIB, CF_BITMAP, CF_DIBV5]`). Do đó, ngoài việc ưu tiên `"PNG"` / `"image/png"`, bộ chọn canonical giữa `CF_DIBV5` và `CF_DIB` nên chọn format xuất hiện **sớm hơn** trong `EnumClipboardFormats` để tránh ép Windows synthesize dư thừa khi app nguồn chỉ cung cấp `CF_DIB`, đồng thời vẫn ưu tiên `CF_DIBV5` (giữ alpha) khi app nguồn đặt `CF_DIBV5` trực tiếp.
2. **Tương thích hai tầng khi ghi ảnh xuống Windows clipboard:**  
   Khi ghi đồng thời `PNG` + `CF_DIBV5` (32bpp BGRA với `BI_BITFIELDS` + `LCS_sRGB`) + `CF_DIB` (24bpp `BI_RGB` composite nền trắng):
   - **WPF (`System.Windows.Clipboard`)** đọc được cả stream `PNG` (166 bytes nguyên vẹn) lẫn `GetImage()` với `Format=Bgra32` (giữ alpha).
   - **WinForms (`System.Windows.Forms.Clipboard.GetImage()`)** đọc được `48x32 Format32bppRgb` (WinForms nội bộ dùng GDI nên luôn bỏ alpha, đây là hành vi của WinForms).
3. **`CF_DIB` 32bpp `BI_RGB` thiếu alpha mask:**  
   Nhiều ứng dụng GDI Win32 để byte thứ 4 của pixel 32bpp `BI_RGB` bằng `0x00`. PoC áp dụng heuristic: nếu header là `BITMAPINFOHEADER` (không có `bV4AlphaMask`/`bV5AlphaMask`) và toàn bộ pixel có byte alpha = `0`, chuyển thành `255` (opaque) để ảnh không bị trong suốt hoàn toàn.
4. **Ownership, Lock & `HWND_MESSAGE`:**  
   - Sử dụng cửa sổ ẩn `HWND_MESSAGE` cho `OpenClipboard(hwnd)`.
   - Sau khi `clip_poc.exe` ghi xong và thoát process, `GetClipboardOwner()` trả về `0` (`Owner PID: 0`), dữ liệu `HGLOBAL` đã commit vẫn tồn tại an toàn trên clipboard hệ thống.
   - Mọi `HGLOBAL` đều được chuẩn bị và kiểm tra giới hạn **trước** khi gọi `EmptyClipboard()`; chỉ giải phóng `HGLOBAL` nếu `SetClipboardData` trả `nullptr`.
   - Khi process/thread khác đang giữ `OpenClipboard`, retry ngắn có giới hạn (`RetryPolicy{3, 15ms}` trong test; mặc định `{6, 15ms}`) trả `LOCKED` gọn thay vì treo UI.

---

## 3. Kết quả & Phát hiện trên Android Clipboard (`SM-A505F`, Android 11 / API 30)

### 3.1. Hành vi đọc/ghi & Cross-App `ContentProvider` URI

1. **Plain text (`TC-AND-01`):**  
   Ghi 82 UTF-8 bytes (tiếng Việt có dấu + emoji `🚀`, ZWJ `🧑‍💻`), đọc lại cả trong `:poc-app` (UID `10057`) và `:paste-target` (UID `10062`) khớp SHA-256 `c8b60826...`; `EditText.onTextContextMenuItem(android.R.id.paste)` dán đúng toàn bộ chuỗi 63 ký tự.
2. **Image URI qua `ContentProvider` riêng (`TC-AND-04`):**  
   `ClipboardImageProvider` (`exported=false`, `grantUriPermissions=true`) phục vụ ảnh trong `filesDir/clipboard_cache/` (có dọn TTL/quota và kiểm tra tên file chống path traversal). Khi `:poc-app` đặt `content://com.cliptransfer.poc.clipboard/items/<uuid>.png` lên clipboard:
   - `:paste-target` (UID `10062`) truy vấn được `getType=image/png`, `getStreamTypes=[image/png]`, `OpenableColumns` (`DISPLAY_NAME`, `SIZE=1730`), và đọc qua `ContentResolver.openInputStream()` ra đúng 1730 bytes PNG 96×96, khớp SHA-256 `e90cba8a...`.
3. **Vòng đời quyền đọc URI sau khi app rời foreground (`TC-AND-06`):**  
   - **Rời app bình thường (`KEYCODE_HOME`) + bị OS thu hồi bộ nhớ (`am kill`):** Khi `:poc-app` bị kill bằng `am kill` (lần chạy tiếp theo đổi từ PID `22264` sang `22626`), `:paste-target` **vẫn đọc được** URI ảnh 1730 bytes thành công (Android tự khởi tạo lại `ClipboardImageProvider` và giữ transient `UriPermission`).
   - **Bị người dùng/hệ thống `force-stop` (`am force-stop`):** Android thu hồi toàn bộ transient `UriPermission`; `:paste-target` nhận `SecurityException: Permission Denial: opening provider ... that is not exported from UID 10057`.  
   → **Kết luận thiết kế:** Giữ `exported=false` + `grantUriPermissions=true` + lưu file trong `filesDir/clipboard_cache/` (tránh `cacheDir` dễ bị hệ thống xóa và tránh `MediaStore` làm lộ ảnh nhạy cảm vào Gallery), chấp nhận giới hạn hệ điều hành nếu user chủ động Force Stop app.
4. **Giới hạn đọc clipboard khi ở background (`TC-AND-09`):**  
   Khi `:poc-app` bị đưa ra background (`KEYCODE_HOME`) trước lúc timer đọc clipboard chạy (`hasWindowFocus=false`), Android 11 trả `hasPrimaryClip=false` và `primaryClip=null` (ngay cả khi clipboard đang có dữ liệu). Xác nhận yêu cầu thiết kế **chỉ đọc clipboard khi app đang foreground và có window focus** (`onWindowFocusChanged(true)` / user nhấn Transfer).

### 3.2. Phát hiện quan trọng về Multi-Item & Mixed `ClipData` trên Samsung One UI

Thử nghiệm thực tế trên `SM-A505F` (Android 11, Samsung One UI) cho thấy sự khác biệt lớn giữa API `ClipboardManager` và hành vi Paste của `EditText` hệ thống:

| Kịch bản ghi `ClipData` bởi `:poc-app` | `ClipboardManager.getPrimaryClip()` ở `:paste-target` | `EditText.onTextContextMenuItem(android.R.id.paste)` ở `:paste-target` |
|---|---|---|
| 1 item `text/plain` | `itemCount=1`, đọc đúng SHA-256 | `handled=true`, dán đúng 100% text |
| **Multi-item: 2 `ClipData.Item` text** (`TC-AND-07`) | `itemCount=2`, đọc đủ cả Item #0 và Item #1 theo đúng thứ tự | **`handled=true, len=0` (rỗng!)** khi clipboard trước đó trống; hoặc **dán nhầm text đơn cũ trước đó** nếu clipboard từng có text đơn! |
| **Mixed: Item #0 text + Item #1 PNG URI** (`TC-AND-08`) | `itemCount=2` (`[text/plain, image/png]`), đọc đủ cả text lẫn stream ảnh 1730 bytes | **`handled=true, len=0` (rỗng!)** — không dán được kể cả Item #0 text! |
| 1 item `image/png` URI | `itemCount=1`, đọc đúng stream ảnh 1730 bytes | `handled=true, len=0` (EditText thuần text không nhận binary image nếu chưa implement `OnReceiveContentListener`) |

**Ý nghĩa kiến trúc:** Samsung One UI tích hợp lớp quản lý clipboard riêng (`SemClipboardManager` / `RestrictionPolicy`) cho thao tác Paste vào `EditText`, và lớp này **không tương thích khi `ClipData` có `itemCount > 1` hoặc mixed text+image**. Nếu app nhận (Windows → Android) ghi `ClipData` nhiều item lên clipboard Android, người dùng Samsung sẽ **không thể Paste vào các ô nhập liệu bình thường**.

---

## 4. Quy tắc Logical Item & Multi-Item Policy chốt cho Protocol Design (Task 002)

1. **Windows → Android:**
   - Windows luôn đọc clipboard thành **đúng 1 canonical logical item** (`TEXT` hoặc `IMAGE`), tuyệt đối không nhân bản `PNG` / `CF_DIBV5` / `CF_DIB` thành nhiều item.
   - Android ghi xuống `ClipboardManager` bằng **đúng 1 `ClipData.Item`**: `ClipData.newPlainText(...)` cho text, hoặc `ClipData(desc, ClipData.Item(contentUri))` cho image. Không bao giờ tạo `ClipData` có `itemCount > 1` hoặc mixed khi nhận từ Windows.
2. **Android → Windows:**
   - Android giữ nguyên cấu trúc danh sách `items[]` theo thứ tự từ `0` đến `clip.itemCount - 1`.
   - Nếu `items.size == 1`: Windows ghi thẳng xuống clipboard sau khi kiểm tra trust & SHA-256 (hoặc theo setting xác nhận).
   - Nếu `items.size > 1` (multi-text hoặc mixed text+image): không tự ý nối chuỗi hoặc bỏ rơi item âm thầm; giao thức giữ toàn bộ `items[]` hợp lệ và Windows hiển thị **mini chooser** cho phép người dùng chọn 1 item cụ thể để đưa xuống system clipboard.
3. **Mixed Text + Image:**
   - Hỗ trợ đọc & tách thành `items[0..1]` khi Android gửi sang Windows (vì `:poc-app` và `:paste-target` đọc qua `getPrimaryClip()` thành công).
   - Không tạo mixed `ClipData` khi ghi xuống Android clipboard trong MVP.

---

## 5. Giới hạn kích thước & an toàn đề xuất ban đầu (Trước khi benchmark Phase 5)

| Tham số | Giá trị baseline đề xuất | Lý do & kiểm chứng ở Phase 0 |
|---|---|---|
| `maxTextUtf8Bytes` | `8 MiB` | Đủ lớn cho văn bản/code/JSON dài; tránh OOM khi chuyển UTF-8 ↔ UTF-16LE trên Win32/JVM. |
| `maxImageEncodedBytes` | `50 MiB` | Đủ cho ảnh chụp màn hình độ phân giải cao và ảnh camera chưa recompress; chặn payload quá khổ qua mạng LAN. |
| `maxImageWidth` / `maxImageHeight` | `16384 × 16384` px | Kiểm tra ở header **trước khi decode pixel buffer** (WIC `GetSize()` / `BitmapFactory.inJustDecodeBounds=true`) để chống decompression bomb. |
| `maxImagePixels` | `64,000,000` px (64 MP) | Giới hạn mức RAM giải nén 32bpp BGRA tối đa ~256 MiB trong một thao tác chuyển đổi. |
| Android image cache TTL / quota | `30 phút`, tối đa `20 file` hoặc `100 MiB` | Lưu trong `filesDir/clipboard_cache/`; dọn khi app mở lại hoặc trước khi ghi ảnh mới. |

---

## 6. Tổng hợp kết quả Test Cases Phase 0

### Windows (`TC-WIN-*`)

| ID | Trạng thái | Kết quả thực tế quan sát được |
|---|---|---|
| `TC-WIN-01` | **PASS** | `clip_poc_tests.exe` + `clip_poc.exe` + PowerShell `Get-Clipboard` pass UTF-8/UTF-16LE tiếng Việt, CRLF/LF, emoji surrogate pairs; SHA-256 khớp 100%. |
| `TC-WIN-02` | **PASS** | `EmptyClipboard()` → `inspect`, `read-text`, `read-image` đều trả `EMPTY`. |
| `TC-WIN-03` | **PASS** | Custom format & `Set-Clipboard -Path` (`CF_HDROP`) trả `UNSUPPORTED`, không crash. |
| `TC-WIN-04` | **PASS** | Isolated `CF_DIBV5` → PNG qua WIC giữ nguyên 100% pixel BGRA kể cả kênh alpha. |
| `TC-WIN-05` | **PASS** | Isolated `CF_DIB` 24bpp và 32bpp top-down `BI_RGB` decode/encode PNG thành công (có heuristic opaque khi toàn bộ byte 3 = 0); chọn `CF_DIB` trước `CF_DIBV5` theo thứ tự `EnumClipboardFormats`. |
| `TC-WIN-06` | **PASS** | Registered `"PNG"` giữ nguyên raw bytes và khớp SHA-256 gốc. |
| `TC-WIN-07` | **PASS** | Khi clipboard có `PNG` + `CF_DIBV5` + `CF_DIB` + `CF_BITMAP`, trả về đúng 1 canonical logical item (`IMAGE`). |
| `TC-WIN-08` | **PASS** | `write_clipboard_image` ghi `PNG` + `CF_DIBV5` + `CF_DIB`, giải phóng/chuyển ownership `HGLOBAL` đúng quy tắc. |
| `TC-WIN-09` | **PASS** | Thread phụ giữ `OpenClipboard` → trả `LOCKED` sau retry giới hạn; đọc lại được ngay sau khi nhả lock. |
| `TC-WIN-10` | **PASS** | `validate_encoded_image_metadata` từ chối ảnh vượt limit trước khi cấp phát buffer pixel (`TOO_LARGE`). |
| `TC-WIN-11` | **PASS (API/Framework) / Chưa test GUI thủ công** | Đã xác minh đọc được từ PowerShell/WinForms (`Format32bppRgb`) và WPF (`PNG` + `Bgra32`). Paste thủ công vào Paint/Chrome/Snipping Tool có thể kiểm tra thêm bằng `clip_poc.exe --gui`. |

### Android (`TC-AND-*`)

| ID | Trạng thái | Kết quả thực tế quan sát được |
|---|---|---|
| `TC-AND-01` | **PASS** | `SM-A505F` (API 30): đọc/ghi text Unicode + emoji khớp SHA-256 giữa UID `10057` và `10062`, dán chuẩn vào `EditText`. |
| `TC-AND-02` | **PASS (API guard) / Chưa test UI API 33+** | Chạy sạch trên API 30; `EXTRA_IS_SENSITIVE` được bảo vệ bởi `SDK_INT >= 33` (chỉ có hiệu lực ẩn preview hệ thống trên Android 13+). |
| `TC-AND-03` | **PASS** | `clearPrimaryClip()` → `hasPrimaryClip=false, clipNull=true, STATUS=EMPTY`. |
| `TC-AND-04` | **PASS** | `SM-A505F`: `:paste-target` (UID khác) đọc `content://com.cliptransfer.poc.clipboard/...`, `getType=image/png`, `OpenableColumns` ok, stream 1730 bytes khớp SHA-256. |
| `TC-AND-05` | **Chưa test app nguồn thứ 3** | Chưa copy ảnh từ Chrome/Gallery trên máy thật để giữ nguyên phiên làm việc cá nhân; `:poc-app` đã có nút `Read Current Clipboard` để test thực tế. |
| `TC-AND-06` | **PASS (với điều kiện)** | URI đọc được sau `KEYCODE_HOME` + `am kill` (UID mới khởi tạo lại provider); chỉ bị thu hồi nếu chạy `am force-stop`. |
| `TC-AND-07` | **PASS (phát hiện hạn chế OEM)** | `getPrimaryClip()` đọc đủ 2 items theo thứ tự; **tuy nhiên** Samsung `EditText` dán ra `len=0` (hoặc dán clip cũ) khi `itemCount > 1`. |
| `TC-AND-08` | **PASS (phát hiện hạn chế OEM)** | `getPrimaryClip()` đọc đủ text + image URI; **tuy nhiên** Samsung `EditText` dán ra `len=0`. Không nên auto-apply mixed clip xuống Android clipboard. |
| `TC-AND-09` | **PASS** | Sau `KEYCODE_HOME`, `delayed_bg_read` nhận `hasWindowFocus=false`, `hasPrimaryClip=false`, `clipNull=true` (`BACKGROUND_RESTRICTED_OR_EMPTY`). |
| `TC-AND-10` | **PASS (Unit test)** | `ClipboardCacheRuleTest` kiểm chứng `validateImageDimensions` chặn width/pixel/byte vượt ngưỡng trước decode full bitmap. |

---

## 7. Điểm sẵn sàng cho Phase tiếp theo (Task 002: Protocol Design)

Phase 0 đã hoàn thành xác minh ngữ nghĩa clipboard và khóa các ràng buộc nền tảng cần thiết để bước sang **Task 002 (Protocol Design)**:
- Chốt model `ClipboardPayload.items[]` giữ mảng ordered items cho hướng Android → Windows, và canonical 1-item cho hướng Windows → Android.
- Chốt wire image mặc định dùng raw binary (`image/png`, `image/jpeg`, `image/webp`) với giới hạn 50 MiB / 64 MP / 16384 px.
- Các bước tiếp theo ở Task 002: soạn `protocol/SPEC.md`, JSON schemas, test vectors, và PoC/benchmark **WSS + HTTPS streaming** (1 port vs 2 port) so với **Pure WSS chunking** trên Boost.Beast + OkHttp.
