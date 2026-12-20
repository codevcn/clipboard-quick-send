# Cross-Device Clipboard Transfer
## Project Handover and Technical Brief

> [!NOTE]
> **LƯU TRỮ LỊCH SỬ (2026-12-18):** Đây là tài liệu bàn giao ban đầu trước khi triển khai code; nhiều giả định (tên dự án, tên repo, kiến trúc Android foreground-only) đã được cập nhật qua các phiên bản `v1.0.0` → `v1.6.0`.  
> Tài liệu hiện hành xem tại [README.md](./README.md), [docs/README.md](./docs/README.md), [CHANGELOG.md](./CHANGELOG.md) và [AGENTS.md](./AGENTS.md).

> **Mục đích tài liệu:** Bàn giao toàn bộ bối cảnh, yêu cầu, quyết định kiến trúc, giới hạn kỹ thuật, các lựa chọn đã thảo luận và kế hoạch tiếp tục triển khai cho một AI Agent khác.
>
> **Ngày lập:** 2026-12-18  
> **Ngôn ngữ dự án/tài liệu:** Tiếng Việt; tên API, class, protocol và identifier giữ nguyên tiếng Anh.  
> **Tên sản phẩm:** Chưa quyết định. `Clipboard Transfer` chỉ là tên mô tả tạm thời.  
> **Repository name:** Chưa quyết định. `clipboard-transfer/` chỉ là tên thư mục minh họa.

---

# 0. Hướng dẫn đọc và sử dụng tài liệu này

Đây là tài liệu bàn giao dự án, không phải bằng chứng rằng ứng dụng đã được code hoặc benchmark. Những nội dung dưới đây được phân loại thành:

- **Đã xác định:** Yêu cầu người dùng đã nói rõ và cần được giữ nguyên.
- **Baseline đề xuất:** Kiến trúc/phương án đã được phân tích và đề xuất làm hướng triển khai mặc định. Vẫn phải kiểm chứng bằng PoC trước khi xem là tối ưu đã được chứng minh.
- **Chưa quyết định / cần kiểm chứng:** Chi tiết chưa có đủ dữ liệu hoặc chưa được người dùng xác nhận.

AI tiếp nhận cần đọc toàn bộ tài liệu trước khi đề xuất thay đổi kiến trúc. Không được tự ý chuyển sản phẩm thành clipboard synchronization, clipboard manager hoặc file sharing app tổng quát.

## Tóm tắt trong một câu

Xây dựng **một ứng dụng Android native và một ứng dụng Windows native**, cho phép người dùng chủ động chuyển **nội dung text/ảnh đang có trong clipboard hiện tại** giữa hai thiết bị ở gần nhau qua mạng cục bộ, ưu tiên mở nhanh, truyền nhanh, toàn vẹn, bảo mật, gọn nhẹ và có kiến trúc đủ mở để mở rộng sau này.

---

# 1. Bối cảnh và mục tiêu sản phẩm

## 1.1. Bài toán người dùng muốn giải quyết

Người dùng thường làm việc luân phiên giữa máy tính Windows 10/11 và điện thoại Android. Khi cần lấy nội dung vừa Copy ở thiết bị này sang thiết bị kia, người dùng muốn:

1. Mở ứng dụng ở thiết bị gửi.
2. Nhấn một nút để truyền clipboard hiện tại.
3. Ứng dụng ở thiết bị còn lại nhận dữ liệu và ghi vào clipboard hệ thống.
4. Người dùng quay lại ứng dụng đích và thực hiện Paste bình thường.

Sản phẩm không nhằm lưu lại mọi thứ người dùng từng Copy. Nó chỉ là một **cầu nối clipboard theo yêu cầu (on-demand cross-device clipboard transfer)**.

## 1.2. Hai loại dữ liệu trong phạm vi

- **Text:** Plain text, Unicode, URL và nội dung text thông thường.
- **Image:** Các định dạng ảnh phổ biến như PNG, JPEG, WebP và bitmap/image representation mà clipboard hệ điều hành cung cấp.

MVP không cần xử lý file/folder tổng quát, video, audio, HTML/RTF phức tạp hoặc lịch sử clipboard.

## 1.3. Năm tiêu chí ưu tiên

Thứ tự trọng tâm do người dùng đặt ra:

1. **Khởi động nhanh chóng.**
2. **Truyền tải data tốc độ cao.**
3. **Truyền tải toàn vẹn data.**
4. **Bảo mật dữ liệu.**
5. **Đơn giản, gọn nhẹ, tiêu thụ ít tài nguyên nhưng vẫn có khả năng scale về sau.**

Các tiêu chí này phải được dùng để đánh giá mọi quyết định kỹ thuật. Không thêm công nghệ chỉ vì nó hiện đại hoặc phổ biến.

## 1.4. Phạm vi kết nối

Hai thiết bị ở gần nhau, ưu tiên kết nối trực tiếp qua:

- Cùng mạng Wi-Fi LAN.
- Wi-Fi Hotspot do một trong hai thiết bị phát.
- Không bắt buộc có Internet.
- Không có cloud/server trung gian.

Wi-Fi Direct có thể là hướng mở rộng. Bluetooth không thuộc MVP vì không phải lựa chọn ưu tiên cho truyền ảnh tốc độ cao.

---

# 2. Quyết định và trạng thái hiện tại

## 2.1. Những yêu cầu đã xác định rõ

| ID | Nội dung | Trạng thái |
|---|---|---|
| D-001 | Có một ứng dụng Android và một ứng dụng desktop Windows 10/11 | Đã xác định |
| D-002 | Truyền clipboard hai chiều giữa Android và Windows | Đã xác định |
| D-003 | Chỉ hỗ trợ text và image trong phạm vi ban đầu | Đã xác định |
| D-004 | Chỉ lấy nội dung đang có trong clipboard hiện tại | Đã xác định |
| D-005 | Không đọc clipboard history/lịch sử các lần Copy | Đã xác định |
| D-006 | Không theo dõi clipboard liên tục | Đã xác định |
| D-007 | Không cần Android chạy nền để chờ dữ liệu | Đã xác định |
| D-008 | Người dùng chủ động mở app và nhấn Transfer | Đã xác định |
| D-009 | Ưu tiên kết nối trực tiếp, không phụ thuộc Internet/cloud | Đã xác định |
| D-010 | Ưu tiên native app, gọn nhẹ và khởi động nhanh | Đã xác định |
| D-011 | Kotlin là lựa chọn ngôn ngữ Android; C++ là lựa chọn Windows | Định hướng đã xác định |

## 2.2. Baseline kiến trúc đang đề xuất

Các lựa chọn dưới đây là phương án được đề xuất ở cuối quá trình trao đổi. Chúng nên là baseline để thực hiện PoC, nhưng không được mô tả thành kết quả benchmark đã xác nhận.

| ID | Lựa chọn baseline | Lý do |
|---|---|---|
| B-001 | Android dùng Kotlin/JVM, không dùng Kotlin/Native | Tích hợp Android SDK trực tiếp, phù hợp với Android app native |
| B-002 | Windows dùng C++20 + Win32 API | App nhỏ, ít UI, cần startup/RAM thấp và tích hợp Windows sâu |
| B-003 | Windows là receiver/server thường trực dạng System Tray | Android có thể gửi mà không cần người dùng mở cửa sổ Windows trước mỗi lần |
| B-004 | Windows server chạy trong cùng process với desktop app | Tránh Windows Service và tránh tách process không cần thiết |
| B-005 | Android chỉ chạy khi người dùng mở app | Người dùng chủ động mở, đọc clipboard và kết nối khi cần |
| B-006 | Android là WebSocket client; Windows là WebSocket server | Giữ một kênh hai chiều trong khi Android ở foreground |
| B-007 | WebSocket Secure (WSS) cho control/event và text; HTTPS streaming cho image payload | Tách control plane và data plane, hỗ trợ binary streaming/backpressure tốt hơn |
| B-008 | Boost.Asio + Boost.Beast cho Windows networking | Một nền tảng C++ hỗ trợ async I/O, HTTP và WebSocket |
| B-009 | OkHttp + Kotlin Coroutines cho Android networking | Thư viện JVM/Android phổ biến, tích hợp thuận tiện |
| B-010 | mDNS/DNS-SD để phát hiện thiết bị trong LAN | Không bắt người dùng nhập IP trong trường hợp thông thường |
| B-011 | TLS + pairing + pinned device identity + SHA-256 | Bảo vệ kết nối và xác minh nội dung sau truyền |
| B-012 | Không cần SQLite/ORM trong MVP | Không có clipboard history; chỉ có cấu hình thiết bị và file tạm |
| B-013 | Win32 UI thay cho Qt Widgets trong MVP | UI rất nhỏ, không cần framework UI lớn hơn |

**Lưu ý về trạng thái:** Người dùng chưa đưa ra một thông điệp xác nhận riêng cho từng lựa chọn B-001 đến B-013 sau khi được đề xuất. Hãy xem đây là baseline kiến trúc hiện tại, không phải các lựa chọn bất khả thay đổi. Nếu PoC hoặc benchmark chứng minh có lựa chọn tốt hơn, hãy trình bày bằng dữ liệu và chi phí chuyển đổi trước khi thay đổi.

## 2.3. Những lựa chọn không dùng trong MVP

| Công nghệ/tính năng | Quyết định hiện tại | Lý do |
|---|---|---|
| Kotlin/Native | Không dùng | Không đem lại lợi ích thực tế rõ ràng cho tác vụ I/O-bound; tích hợp Android SDK bất tiện hơn Kotlin/JVM |
| Android NDK/JNI | Chưa cần | Không có workload CPU-bound đủ lớn để biện minh cho native core dùng chung |
| Shared C++ Core | Không dùng ở MVP | Clipboard API đặc thù từng OS; logic dùng chung chủ yếu là protocol/data contract |
| Qt Widgets | Không dùng ở baseline | UI Windows nhỏ và chỉ dành cho Windows; Win32 ít dependency hơn |
| Electron | Không dùng | Runtime/resource footprint không phù hợp ưu tiên gọn nhẹ |
| Flutter | Không dùng | Không cần cross-platform UI framework |
| Windows Service | Không dùng | Session 0 và clipboard/session interaction làm thiết kế phức tạp hơn; System Tray app phù hợp hơn |
| Long Polling | Loại khỏi baseline | WebSocket phù hợp hơn cho kênh hai chiều tồn tại trong thời gian app Android mở |
| Socket.IO | Không dùng | WebSocket chuẩn là đủ; không cần thêm protocol/framework |
| MQTT/gRPC | Không dùng | Không cần broker hoặc hệ sinh thái RPC cho giao tiếp trực tiếp hai thiết bị |
| WebRTC | Không dùng | Không có yêu cầu NAT traversal/Internet peer connectivity |
| QUIC/HTTP/3 | Chưa dùng | Chưa có bottleneck hoặc yêu cầu roaming đủ lớn để thêm độ phức tạp |
| Bluetooth transfer | Không dùng trong MVP | Không phù hợp làm đường truyền chính cho ảnh lớn |
| Clipboard monitoring | Không dùng | Trái với yêu cầu chủ động và riêng tư |
| Clipboard history | Không dùng | Người dùng chỉ yêu cầu clipboard hiện tại |
| Cloud sync/server | Không dùng | Không phù hợp mục tiêu local-first |
| Microservices/message broker | Không dùng | Overengineering cho hai ứng dụng local |

---

# 3. Phân biệt Clipboard Transfer với Clipboard Synchronization

Đây là quyết định sản phẩm quan trọng nhất. Không được nhầm hai khái niệm.

## 3.1. Clipboard Transfer (được chọn)

- Người dùng chủ động mở app.
- Người dùng nhấn `Transfer Clipboard`.
- App chỉ đọc clipboard hiện tại tại thời điểm người dùng yêu cầu.
- App truyền payload sang thiết bị đích.
- App đích xác minh rồi ghi dữ liệu vào clipboard hệ thống.
- Phiên kết nối đóng khi người dùng đóng app Android hoặc kết thúc phiên.

## 3.2. Clipboard Synchronization (không nằm trong phạm vi)

- Theo dõi clipboard mỗi khi nó thay đổi.
- Tự động đồng bộ không cần người dùng nhấn nút.
- Có thể cần chạy nền, listener, lịch sử và chính sách xung đột.
- Có thể truyền dữ liệu nhạy cảm ngoài ý muốn.

Không triển khai `AddClipboardFormatListener` trên Windows hoặc `OnPrimaryClipChangedListener` trên Android để theo dõi clipboard liên tục. Các API listener tồn tại nhưng không phải tính năng của sản phẩm.

---

# 4. Ngữ nghĩa Clipboard và giới hạn nền tảng

Đây là phần phải hiểu đúng trước khi thiết kế payload/protocol.

## 4.1. Android Clipboard

Android có `ClipboardManager` và một **primary clip hiện tại**. Clip được biểu diễn bằng `ClipData`, và `ClipData` có thể chứa một hoặc nhiều `ClipData.Item`.

Một `ClipData.Item` có thể mang:

- `CharSequence`/text.
- `Uri`, thường là URI do `ContentProvider` cung cấp.
- `Intent`.

MVP chỉ xử lý text và URI tham chiếu đến image. Không xử lý Intent.

Các API chính:

- `ClipboardManager.getPrimaryClip()` để lấy clip hiện tại.
- `ClipboardManager.hasPrimaryClip()` để kiểm tra có clip.
- `ClipboardManager.setPrimaryClip(clipData)` để ghi clip mới.
- `ClipData.getItemCount()` và `getItemAt(index)` để duyệt item.
- `ClipDescription` để đọc MIME types.
- `ContentResolver.openInputStream(uri)` hoặc API thích hợp để đọc dữ liệu ảnh từ URI.

**Giới hạn foreground:** Từ Android 10 (API 29), app thông thường chỉ truy cập clipboard khi app đang có focus; ngoại lệ chính là default IME. Do đó, thiết kế yêu cầu người dùng mở app Android và nhấn nút là đúng hướng. Không cần Accessibility Service hoặc tự biến app thành keyboard.

**Ảnh Android:** Clipboard có thể chứa `content://...` URI chứ không phải path file thực. Phải đọc qua `ContentResolver` và tôn trọng quyền truy cập URI. Không giả định mọi app nguồn đều cấp quyền/stream theo cùng một cách. PoC phải kiểm tra với nhiều nguồn clipboard.

**Android clipboard không phải history:** Hệ thống chỉ giữ một clip hiện tại. Clip có thể có nhiều item nhưng đó là nhiều lựa chọn trong cùng một thao tác Copy, không phải các lần Copy độc lập trước đó.

**Thông báo quyền riêng tư:** Android 12+ thường hiển thị thông báo hệ thống khi app đọc clipboard. Android 13+ hiển thị feedback khi app ghi clipboard. Đây là hành vi hệ điều hành, không phải lỗi app.

Nguồn tham khảo:
- [Android: Copy and paste](https://developer.android.com/develop/ui/views/touch-and-input/copy-paste)
- [Android: ClipboardManager API](https://developer.android.com/reference/android/content/ClipboardManager)
- [Android: ClipData API](https://developer.android.com/reference/android/content/ClipData)
- [Android 10 privacy changes: Limited access to clipboard data](https://developer.android.com/about/versions/10/privacy/changes)

## 4.2. Windows Clipboard

Windows clipboard có một nội dung clipboard hiện tại, nhưng nội dung đó có thể được cung cấp dưới nhiều **clipboard formats**.

Ví dụ, một image có thể được cung cấp ở một hoặc nhiều format tương đương. Các format này thường là các cách biểu diễn thay thế của cùng nội dung, không phải nhiều item độc lập.

API thường dùng:

- `OpenClipboard(hwnd)`.
- `EnumClipboardFormats()`.
- `IsClipboardFormatAvailable()`.
- `GetClipboardData()`.
- `EmptyClipboard()`.
- `SetClipboardData()`.
- `CloseClipboard()`.

Format ưu tiên ban đầu:

- Text: `CF_UNICODETEXT`.
- Image: thử `CF_DIBV5`, sau đó `CF_DIB`; có thể kiểm tra registered PNG format nếu source app cung cấp.
- Không xử lý `CF_HDROP`/file list trong MVP.

**Không biến mọi format thành item riêng.** Nếu clipboard có nhiều format của cùng một hình, chỉ chọn format phù hợp nhất hoặc giữ một canonical logical item. Không được gửi một bản PNG, một bản DIB và một bản bitmap như ba ảnh khác nhau.

**Ghi clipboard:** Cần tuân thủ ownership và memory rules của Win32 Clipboard. Sau `SetClipboardData` thành công, ownership của memory handle thường được chuyển cho hệ thống. Sử dụng global memory phù hợp, đóng clipboard đúng cách và không giải phóng handle đã chuyển quyền sở hữu.

Khi gọi `OpenClipboard`, sử dụng một HWND hợp lệ của app (có thể là hidden/message window), không cần cửa sổ phải được foreground. Không giữ clipboard mở trong lúc truyền network; đọc/copy snapshot xong thì đóng clipboard rồi mới network I/O.

Nguồn tham khảo:
- [Microsoft: Clipboard Operations](https://learn.microsoft.com/en-us/windows/win32/dataxchg/clipboard-operations)
- [Microsoft: Clipboard API overview](https://learn.microsoft.com/en-us/windows/win32/dataxchg/clipboard)

## 4.3. Khác biệt giữa Android multi-item và Windows formats

Không được giả định hai hệ điều hành có cùng mô hình danh sách.

- Android `ClipData` có thể chứa nhiều `ClipData.Item` thực sự.
- Windows clipboard thường cung cấp một đối tượng nội dung hiện tại với nhiều format biểu diễn.
- Windows Clipboard History là tính năng riêng và không thuộc phạm vi.
- Windows clipboard API thông thường không có khái niệm chung để đặt một danh sách nhiều text/image item độc lập như Android `ClipData`.

### Quy tắc đề xuất cho MVP

1. Nếu payload chỉ có **một logical item**, ghi thẳng vào clipboard đích sau khi xác minh.
2. Nếu Android gửi sang Windows nhiều `ClipData.Item` độc lập, không thể giả vờ rằng Win32 clipboard sẽ chứa cả danh sách để ứng dụng bất kỳ có thể Paste tất cả. Hiển thị danh sách ngắn trong cửa sổ nhận và cho người dùng chọn item cần đưa vào Windows clipboard. Sau khi chọn, app gọi Win32 clipboard API.
3. Nếu Windows gửi sang Android một logical item, Android tạo một `ClipData` tương ứng.
4. Nếu Windows thực sự có nhiều nội dung độc lập (không chỉ nhiều format của một nội dung), phải thể hiện là trường hợp đặc biệt và có UI chọn. Không tự nối các text hoặc gộp ảnh nếu chưa được người dùng cho phép.
5. Chỉ hỗ trợ một số dạng item hỗn hợp khi PoC chứng minh app đích có thể Paste đúng. Tài liệu Android khuyến nghị các item trong một clip thường cùng loại dữ liệu. Không mặc định mọi app nhận đều hiểu một clip mixed text/image.

**Điểm chưa quyết định:** Người dùng muốn “danh sách item hiện tại” ở mức bao nhiêu item và muốn xử lý trường hợp Android `ClipData` có nhiều item sang Windows như thế nào. Baseline là auto-apply nếu đúng một item; nếu nhiều item thì mở bộ chọn trên Windows. Cần xác nhận UX khi bắt đầu phát triển UI.

---

# 5. User Flows

## 5.1. Android → Windows

Điều kiện: Windows receiver đang chạy và đã được ghép nối với Android.

1. Người dùng Copy text/image ở Android bằng ứng dụng bất kỳ.
2. Người dùng mở app Clipboard Transfer trên Android.
3. App tìm/nhận diện Windows đã ghép nối và tạo WSS connection.
4. Người dùng nhấn `Transfer Clipboard`.
5. Android đọc duy nhất `ClipboardManager.getPrimaryClip()` tại thời điểm này.
6. Android tạo snapshot của text/image, xác định MIME type, kích thước và checksum.
7. Android gửi metadata/control qua WSS.
8. Text gửi qua WSS; image gửi binary qua HTTPS upload endpoint.
9. Windows kiểm tra authentication, giới hạn payload, size và SHA-256.
10. Windows ghi clipboard nếu chỉ có một logical item; nếu nhiều item độc lập thì hiển thị lựa chọn hoặc UI nhận.
11. Windows gửi ACK/status về Android qua WSS.
12. Người dùng Paste bằng `Ctrl+V` trong ứng dụng đích trên Windows.

## 5.2. Windows → Android

Điều kiện: Windows receiver đang chạy; Android app đang mở/foreground và có WSS connection.

1. Người dùng Copy text/image trên Windows.
2. Người dùng mở hoặc kích hoạt cửa sổ Windows app từ System Tray.
3. Người dùng nhấn `Transfer Clipboard`.
4. Windows đọc clipboard hiện tại đúng một lần tại thời điểm này.
5. Windows tạo snapshot, chọn canonical format, tính size/hash.
6. Windows gửi metadata/offer tới Android bằng WSS.
7. Text được gửi qua WSS. Với image, Android request HTTPS download endpoint do Windows cung cấp.
8. Android tải stream vào app-private temporary storage, xác minh size và SHA-256.
9. Android ghi text vào `ClipboardManager.setPrimaryClip()` hoặc tạo `ClipData` URI trỏ đến image qua ContentProvider.
10. Android trả ACK/status qua WSS.
11. Người dùng Paste trong ứng dụng đích trên Android.

## 5.3. Điều kiện kết nối và vòng đời

- Windows có thể ở System Tray, không cần cửa sổ chính đang mở.
- Android chỉ cần chạy foreground khi người dùng muốn transfer.
- Nếu Android đóng app hoặc rời khỏi foreground, WSS connection có thể đóng hoặc không còn được duy trì; app có thể cần reconnect khi mở lại.
- Không có chức năng auto-sync khi người dùng Copy.
- Không cần Android listener/server.

---

# 6. Lựa chọn Windows Receiver: Background hay Manual

Hai hướng đã được so sánh:

## A. Background Receiver (baseline đề xuất)

- Windows app chạy một process nhỏ dưới System Tray.
- Process chứa giao diện Win32 và server WSS/HTTPS nhúng.
- Server lắng nghe kết nối nhưng không đọc clipboard, không poll clipboard và không monitor clipboard.
- Khi không có client, event loop chờ I/O. CPU idle phải gần như không đáng kể.
- Người dùng có thể bật `Start with Windows` để app sẵn sàng sau đăng nhập.
- Đóng cửa sổ chính sẽ minimize/hide to tray; chọn `Exit` mới kết thúc process và server.

**Ưu điểm:** Android có thể gửi mà không cần user mở Windows app trước mỗi lần. Tốt hơn về trải nghiệm.

**Nhược điểm:** Process chiếm một lượng RAM nền; server mở cổng nội bộ trong khi app đang chạy; cần firewall và pairing chắc chắn.

## B. Manual Receiver

- Windows app chỉ chạy khi user mở thủ công.
- Server được start cùng app và stop khi app exit.
- Không có process nền nếu user không mở app.

**Ưu điểm:** Ít tài nguyên nền hơn, phạm vi thời gian lắng nghe ngắn hơn.

**Nhược điểm:** Người dùng phải mở app Windows trước mỗi lần Android gửi. Thêm một bước thao tác.

## Quyết định baseline

Ưu tiên **A. Background Receiver dạng System Tray**, không phải Windows Service. Có thể cung cấp cấu hình tùy chọn:

- `Start with Windows`: mặc định nên để người dùng chủ động bật.
- `Keep running in system tray`: nếu bật, đóng cửa sổ chỉ ẩn xuống tray.
- `Manual receiver mode`: người dùng không muốn process thường trực có thể tắt receiver khi không cần.

Một process duy nhất; không tạo service process hoặc server executable riêng.

Nguồn tham khảo:
- [Microsoft: Notification Area / System Tray](https://learn.microsoft.com/en-us/windows/win32/shell/notification-area)
- [Microsoft: RegisterHotKey](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-registerhotkey)

---

# 7. Kiến trúc ứng dụng

## 7.1. Tổng quan

```mermaid
flowchart TB
    subgraph WIN[Windows App: C++20 + Win32]
      WUI[Win32 UI / System Tray]
      WCLIP[Windows Clipboard Adapter]
      WAPP[Application / Transfer Coordinator]
      WDISC[Discovery + Pairing]
      WSEC[Security / Identity]
      WNET[Boost.Asio + Boost.Beast Server]
      WUI --> WAPP
      WAPP --> WCLIP
      WAPP --> WDISC
      WAPP --> WSEC
      WAPP --> WNET
    end

    subgraph AND[Android App: Kotlin/JVM]
      AUI[Android Views UI]
      ACLIP[Android Clipboard Adapter]
      AAPP[Application / Transfer Coordinator]
      ADISC[NSD Discovery + Pairing]
      ASEC[Security / Identity]
      ANET[OkHttp WSS + HTTPS Client]
      AUI --> AAPP
      AAPP --> ACLIP
      AAPP --> ADISC
      AAPP --> ASEC
      AAPP --> ANET
    end

    WNET <--> |WSS: control, text, events| ANET
    WNET <--> |HTTPS: image binary stream| ANET
```

## 7.2. Vai trò network

- **Windows:** Server/receiver endpoint, chạy embedded WSS + HTTPS server.
- **Android:** Client, chủ động discover/connect khi app mở.
- Đây là client-server ở tầng transport, dù hai thiết bị có khả năng gửi/nhận clipboard hai chiều.
- Không cần HTTP Server trên Android.
- Không cần Internet relay hoặc signaling server.

## 7.3. Modular Monolith

Mỗi app là một executable/package duy nhất, nhưng code được chia module theo trách nhiệm.

### Modules chung về mặt domain/protocol

- `clipboard-model`: khái niệm payload/item và MIME.
- `transfer`: state machine và điều phối transfer.
- `protocol`: message type, version, error code, schema.
- `security`: device identity, pair/session auth, hash verification.

Không nhất thiết phải chia sẻ source code giữa Kotlin và C++. Hai implementation phải tuân theo cùng `protocol/SPEC.md`, JSON schemas và test vectors.

### Modules đặc thù nền tảng

- Windows Clipboard Adapter, Win32 UI, System Tray, DNS-SD registration, DPAPI.
- Android Clipboard Adapter, Activity lifecycle, ContentProvider, NsdManager, Android Keystore.

---

# 8. Networking và Protocol

## 8.1. Network transport

MVP ưu tiên:

1. Wi-Fi LAN.
2. Wi-Fi Hotspot.
3. Manual IP/QR fallback nếu mDNS không hoạt động.

Không triển khai ngay:

- Wi-Fi Direct.
- Bluetooth Classic/BLE.
- Relay qua Internet.
- NAT traversal.

Tình huống router bật AP/client isolation hoặc firewall chặn multicast có thể khiến discovery hoặc kết nối trực tiếp thất bại. Cần có fallback manual IP/QR và hiển thị lỗi rõ ràng.

## 8.2. Discovery

Dùng mDNS + DNS-SD.

- Android API: `NsdManager`.
- Windows API có thể PoC: `DnsServiceRegister`, `DnsServiceBrowse`, `DnsServiceResolve` trong Windows DNS API (`windns.h`, `dnsapi.lib`).
- Service type tạm: `_cliptransfer._tcp.local.` (tên service cần chuẩn hóa khi đặt tên sản phẩm).
- Service metadata nên chứa service name, port, protocol version và device ID; không đưa bí mật dài hạn vào record mDNS.

mDNS chỉ giúp tìm endpoint, không xác thực thiết bị. Mọi kết nối phải trải qua TLS và device authentication.

Nguồn tham khảo:
- [Android: Use network service discovery](https://developer.android.com/develop/connectivity/wifi/use-nsd)
- [Microsoft: DnsServiceRegister](https://learn.microsoft.com/en-us/windows/win32/api/windns/nf-windns-dnsserviceregister)
- [Microsoft: DnsServiceBrowse](https://learn.microsoft.com/en-us/windows/win32/api/windns/nf-windns-dnsservicebrowse)
- [Microsoft: DnsServiceResolve](https://learn.microsoft.com/en-us/windows/win32/api/windns/nf-windns-dnsserviceresolve)

## 8.3. Vì sao chọn WebSocket thay Long Polling

Long Polling cần tạo lại HTTP request sau mỗi response/timeout. WebSocket giữ một kết nối hai chiều sau HTTP Upgrade handshake.

WebSocket phù hợp vì:

- Android có thể gửi transfer request và text.
- Windows có thể chủ động gửi transfer offer/event đến Android.
- Một kênh full-duplex được duy trì trong khi Android app đang foreground.
- Không cần Android mở server hoặc duy trì long-poll request.
- WebSocket message hỗ trợ text và binary; tuy nhiên baseline không gửi image lớn bằng một WebSocket message nguyên khối.

WebSocket vẫn chạy trên TCP. TLS cho WebSocket Secure là WSS. WSS không tự động làm dữ liệu nhanh hơn raw TCP; lý do chọn là framing/control/full-duplex thuận tiện với overhead thấp sau handshake.

Nguồn tham khảo:
- [Boost.Beast: WebSocket](https://www.boost.org/latest/libs/beast/doc/html/beast/using_websocket.html)
- [Boost.Beast: Introduction](https://www.boost.org/doc/libs/latest/libs/beast/doc/html/beast/introduction.html)
- [OkHttp WebSocket API](https://square.github.io/okhttp/5.x/okhttp/okhttp3/-web-socket/)

## 8.4. Baseline: WSS Control Plane + HTTPS Data Plane

Đây là kiến trúc network được đề xuất.

### WSS Control Plane

Dùng cho:

- Device hello/authentication/session state.
- Transfer offer/metadata.
- Text payload có kích thước hợp lý.
- Progress/status/ACK.
- Cancel/error.
- Ping/Pong/heartbeat.

### HTTPS Data Plane

Dùng cho:

- Upload image binary Android → Windows.
- Download image binary Windows → Android.
- Streaming từng phần, không Base64.
- Giới hạn buffer và backpressure.

### Cách truyền hai chiều

**Android → Windows**

1. Android gửi `transfer.offer` qua WSS.
2. Text: gửi message qua WSS.
3. Image: Android gửi raw bytes qua HTTPS `POST` hoặc `PUT` vào endpoint transfer của Windows.
4. Windows stream vào temporary file, kiểm tra size/hash, rồi commit clipboard.
5. Windows gửi `transfer.complete` qua WSS.

**Windows → Android**

1. Người dùng nhấn Transfer trên Windows.
2. Windows đọc clipboard và gửi `transfer.offer` qua WSS.
3. Text: gửi message qua WSS.
4. Image: Windows thông báo resource/transfer ID; Android gọi HTTPS `GET` để download stream.
5. Android stream vào app-private temporary file, kiểm tra size/hash, sau đó set clipboard.
6. Android gửi `transfer.complete` qua WSS.

### Một port hay hai port?

Ưu tiên thử một TLS listener/port trên Windows:

- Upgrade route `/v1/ws` để xử lý WSS.
- HTTP routes `/v1/transfers/...` để xử lý binary upload/download.
- Boost.Beast có thể xây dựng server HTTP/WebSocket dựa trên cùng Boost.Asio model; việc multiplex HTTP request và WebSocket Upgrade trên cùng listener cần được chứng minh bằng PoC.

Nếu triển khai cùng port làm code quá phức tạp, có thể dùng hai port nhưng cần bổ sung discovery/firewall configuration. Không mở thêm port chỉ vì tiện nếu không cần.

### Pure WebSocket có phải phương án tốt hơn không?

Pure WSS có thể gửi text và binary frame, nên có thể đơn giản hơn cho payload nhỏ. Nhưng với image lớn cần chunking, ACK/backpressure và giới hạn queue. OkHttp WebSocket có queue gửi hữu hạn; tài liệu API hiện hành cung cấp `queueSize()` và `send()` trả boolean để theo dõi việc enqueue.

Do đó baseline là WSS + HTTPS cho ảnh, nhưng phải benchmark với Pure WSS chunked trong PoC. Nếu ảnh clipboard thường nhỏ và Pure WSS có implementation đơn giản hơn mà không gây queue/memory issue, có thể rút gọn về Pure WSS.

## 8.5. Protocol routes đề xuất

Các route dưới đây là thiết kế sơ bộ, cần được mô tả chính xác trong `protocol/SPEC.md` trước khi code production.

| Kênh | Method/Message | Endpoint/Type | Mục đích |
|---|---|---|---|
| WSS | Upgrade | `/v1/ws` | Kết nối control hai chiều |
| HTTPS | `GET` | `/v1/device` | Device/server info |
| HTTPS | `POST` | `/v1/pair/complete` | Hoàn tất ghép nối lần đầu (nếu không làm toàn bộ qua WSS) |
| WSS | `device.hello` | Message | Gửi device ID/protocol version |
| WSS | `device.auth` | Message | Xác thực session/device |
| WSS | `transfer.offer` | Message | Khai báo transfer và metadata |
| WSS | `transfer.text` | Message | Text item |
| HTTPS | `PUT` | `/v1/transfers/{transferId}/items/{itemId}` | Upload image binary |
| HTTPS | `GET` | `/v1/transfers/{transferId}/items/{itemId}` | Download image binary |
| WSS | `transfer.progress` | Message | Progress nếu cần |
| WSS | `transfer.complete` | Message | ACK hoàn tất |
| WSS | `transfer.cancel` | Message | Hủy transfer |
| HTTPS | `DELETE` | `/v1/transfers/{transferId}` | Dọn transfer tạm/hủy |

Chỉ có các route thật sự cần trong MVP mới được implement. Không cần dựng REST API lớn chỉ vì bảng đề xuất có nhiều endpoint.

## 8.6. Message envelope đề xuất

Ví dụ metadata, không phải schema đã khóa:

```json
{
  "protocolVersion": 1,
  "type": "transfer.offer",
  "messageId": "message-uuid",
  "transferId": "transfer-uuid",
  "senderDeviceId": "device-a",
  "targetDeviceId": "device-b",
  "createdAt": "2026-12-18T15:00:00Z",
  "items": [
    {
      "itemId": "item-1",
      "kind": "image",
      "mimeType": "image/png",
      "sizeBytes": 2457600,
      "sha256": "hex-digest",
      "order": 0,
      "payloadTransport": "https"
    }
  ]
}
```

Không nhúng Base64 image vào JSON. JSON chỉ mang control/metadata.

## 8.7. State machine

Transfer state đề xuất:

`IDLE → OFFERED → ACCEPTED → TRANSFERRING → VERIFYING → APPLYING_TO_CLIPBOARD → COMPLETED`

Nhánh lỗi:

- `REJECTED`
- `CANCELLED`
- `FAILED`
- `EXPIRED`
- `INTEGRITY_FAILED`

Không báo `COMPLETED` chỉ vì socket đã gửi xong. Chỉ complete sau khi receiver xác minh dữ liệu và clipboard write thành công (hoặc UI đã chuyển sang trạng thái chọn item nếu có nhiều item).

---

# 9. Data Model và định dạng nội dung

## 9.1. Domain model

```text
ClipboardPayload
  protocolVersion
  transferId
  senderDeviceId
  createdAt
  items[]

ClipboardItem
  itemId
  order
  kind: TEXT | IMAGE
  mimeType
  sizeBytes
  sha256
  textEncoding (TEXT only, normally UTF-8)
  payloadSource (in-memory / temp-file / content-uri snapshot)
```

Đây là domain model trung lập, không yêu cầu dùng TypeScript trong implementation.

## 9.2. Text

- Wire encoding: UTF-8.
- Android `CharSequence` cần được chuyển về text phù hợp.
- Windows `CF_UNICODETEXT` thường là UTF-16; cần chuyển đổi chuẩn sang UTF-8 khi truyền.
- Bảo toàn Unicode, emoji và newline nếu có thể.
- Không normalize hoặc sửa text một cách âm thầm.
- Text dài bất thường phải chịu payload limit; nếu quá lớn, có thể chuyển sang HTTPS stream.

## 9.3. Image

- Ưu tiên giữ binary source nếu có thể lấy trực tiếp.
- PNG/JPEG/WebP có thể giữ MIME và binary.
- Windows clipboard có thể cung cấp DIB/DIBV5 thay vì file PNG/JPEG. Dùng Windows Imaging Component (WIC) để decode/encode khi cần.
- DIB → PNG có thể giữ pixel lossless nếu cấu hình đúng, nhưng không đồng nghĩa giữ nguyên file bytes hoặc metadata gốc.
- Android clipboard image thường là content URI; đọc bằng ContentResolver.
- Không chuyển ảnh sang Base64.
- Không resize/recompress ảnh trong MVP.
- Giới hạn kích thước file, pixel dimensions và thời gian decode để chống resource exhaustion/decompression bomb.

## 9.4. Temporary storage

Không cần database lịch sử, nhưng có thể cần file tạm để:

- Snapshot ảnh từ content URI trước khi bắt đầu upload.
- Tính SHA-256/size trước khi gửi.
- Nhận ảnh stream mà không load toàn bộ vào RAM.
- Cung cấp image qua Android ContentProvider sau khi set clipboard.

Quy tắc:

- Lưu trong app-private temp/cache directory.
- Tạo tên file từ random transfer/item ID, không dùng filename đầu vào làm path.
- Xóa file dở dang khi transfer thất bại/hủy.
- Dọn các file hết TTL khi app khởi động hoặc khi phiên mới bắt đầu.
- Nếu image đang được Android clipboard tham chiếu, không xóa ngay sau khi Activity đóng. Dùng TTL và quota có giới hạn, vì ứng dụng đích có thể Paste sau đó.
- Không log hoặc lưu nội dung text/image trong lịch sử.

---

# 10. Bảo mật

Clipboard có thể chứa password, token, OTP và dữ liệu cá nhân. Bảo mật và quyền riêng tư là yêu cầu cốt lõi.

## 10.1. Device pairing

Baseline đề xuất:

1. Windows sinh device identity/key pair.
2. Windows hiển thị QR code pairing.
3. Android scan QR để lấy device ID, địa chỉ/service info, port và fingerprint/public-key pin.
4. Pairing token là random, dùng một lần, có expiration ngắn.
5. Hai thiết bị xác thực fingerprint qua QR/out-of-band.
6. Lưu trust relationship an toàn để lần sau không phải pair lại.

Không đặt private key hoặc permanent shared secret trực tiếp trong QR. QR không nên chứa một token dài hạn có thể tái sử dụng.

Hình thức QR chính xác và protocol pairing handshake vẫn cần thiết kế ở Phase Security.

## 10.2. Transport security

- WSS và HTTPS bắt buộc TLS.
- TLS 1.3 là ưu tiên; TLS 1.2 chỉ bật nếu cần tương thích thực tế.
- Không sử dụng trust-all certificate verifier.
- Nếu dùng self-signed certificate, phải pin certificate hoặc public-key identity đã được xác thực qua pairing.
- Pin rotation/revocation cần có cơ chế: khi người dùng remove/re-pair thiết bị, pin cũ phải bị hủy.
- Tất cả HTTPS image routes cũng phải dùng cùng cơ chế xác thực, không chỉ WSS.

## 10.3. Authorization và local network exposure

- Chỉ trusted device mới được gửi transfer.
- Không bind listener ra mọi network interface nếu không cần; ưu tiên Private LAN interface.
- Firewall rule chỉ mở trên Private Network và giới hạn Local Subnet khi có thể.
- Không port-forward router, không public Internet exposure.
- Có giới hạn request rate, payload size, connection count và timeout.
- Pairing endpoint chỉ dùng trong thời gian ngắn; đóng sau pair.
- Session credential ngắn hạn, gắn với device pair và transfer context.
- Có transfer ID, message ID/nonce và expiration để tránh replay.

## 10.4. Clipboard poisoning protection

Baseline đề xuất:

- Sender phải chủ động nhấn Transfer.
- Receiver chỉ nhận từ trusted device.
- Sau xác minh, auto-apply clipboard có thể bật cho trusted device để UX nhanh, nhưng phải có notification/visual feedback.
- Có setting `Require confirmation before replacing clipboard` cho người dùng muốn an toàn hơn.
- Untrusted device không được tự động thay clipboard.
- Nếu transfer đến nhiều item không thể ghi trực tiếp vào system clipboard, yêu cầu người dùng chọn.

Không được nhận request từ thiết bị lạ rồi âm thầm ghi đè clipboard.

## 10.5. Integrity

- Sender khai báo size và SHA-256.
- Receiver tính SHA-256 độc lập trên payload thực nhận.
- Hash mismatch hoặc size mismatch: không ghi clipboard, không complete, xóa temp file và báo lỗi.
- TLS bảo vệ dữ liệu trên đường truyền; SHA-256 bổ sung kiểm chứng end-to-end và hỗ trợ deduplication sau này.
- ACK chỉ sau khi verify và apply clipboard thành công.

## 10.6. Logging và privacy

Không ghi các nội dung sau vào log:

- Text clipboard.
- Image bytes hoặc thumbnail.
- API token/credential.
- QR pairing secret.
- Private key.

Log chỉ chứa metadata cần debug: transfer ID, device ID đã mask, loại item, size, thời gian, state và error code.

---

# 11. Windows implementation baseline

## 11.1. Ngôn ngữ và UI

- C++20.
- MSVC.
- Win32 API cho UI, message loop và System Tray.
- CMake.
- vcpkg để quản lý dependency native.

UI dự kiến rất nhỏ:

- Main window: thiết bị đang kết nối, nút `Transfer Clipboard`, trạng thái.
- Pairing window: QR/pairing status.
- Settings: auto-start, tray behavior, trusted devices, confirmation preference.
- System Tray context menu: Open, Status, Settings, Exit.

Không cần Qt Widgets trong MVP. Win32 đem lại dependency thấp và tích hợp trực tiếp với Windows. Tuy nhiên Qt Widgets vẫn là lựa chọn thay thế nếu UI sau này trở nên phức tạp hoặc yêu cầu cross-platform. Không được tuyên bố Win32 nhanh hơn Qt theo tỷ lệ cố định khi chưa benchmark.

## 11.2. System Tray/process lifecycle

- Một `.exe`/process duy nhất.
- Process có hidden/message window và native windows khi cần.
- `Shell_NotifyIcon` cho tray icon.
- Có thể dùng `RegisterHotKey` cho thao tác mở nhanh hoặc gửi clipboard, nhưng global hotkey là optional, không phải core requirement.
- Close button có thể minimize to tray nếu setting bật.
- Menu `Exit` phải đóng listener, cancel pending I/O, deregister DNS-SD, xóa tray icon và terminate sạch.
- `Start with Windows` là setting opt-in, không nên tự ý tạo startup task trong lúc cài nếu chưa được user đồng ý.
- Không chạy Windows Service.

## 11.3. Event loop và concurrency

- Win32 UI/message loop xử lý UI và message cần HWND.
- Boost.Asio `io_context` xử lý network async.
- Không busy-wait.
- Không polling clipboard.
- Giữ thread count thấp; bắt đầu với một I/O thread hoặc pool nhỏ, benchmark trước khi tăng.
- Clipboard operation nên được marshal về thread/message context thích hợp của app; không giữ clipboard open trong network operation.
- UI thread không được block trong lúc hashing/streaming/connection.

## 11.4. Clipboard implementation

- Dùng `CF_UNICODETEXT` cho text.
- Dùng `CF_DIBV5`/`CF_DIB` hoặc registered image format phù hợp cho image.
- Dùng WIC để convert image khi cần.
- `OpenClipboard(hwnd)` chỉ trong khoảng thời gian ngắn.
- Read: enumerate/select format, copy bytes sang buffer/temp owned by app, `CloseClipboard`, sau đó mới truyền.
- Write: nhận + verify xong mới `OpenClipboard`, `EmptyClipboard`, `SetClipboardData`, `CloseClipboard`.
- Không bao giờ `EmptyClipboard` trước khi payload được verify thành công.
- Nếu set clipboard thất bại, giữ nguyên clipboard cũ nếu có thể; báo lỗi và không ACK completed.

## 11.5. Windows DNS-SD

PoC với các API:

- `DnsServiceRegister`.
- `DnsServiceBrowse`.
- `DnsServiceResolve`.

Các API này yêu cầu Windows 10 desktop trở lên theo tài liệu Microsoft. Tuy nhiên discovery còn phụ thuộc network profile, multicast support, firewall và router. Phải kiểm thử trên Windows 10/11 thật.

---

# 12. Android implementation baseline

## 12.1. Ngôn ngữ/runtime

- Kotlin/JVM.
- Android SDK chuẩn.
- Không dùng Kotlin/Native làm Android target.
- Không thêm Android NDK/JNI ở MVP.

Kotlin/JVM bytecode chạy trên Android Runtime (ART), vốn có AOT/JIT/profile-guided optimization. Kotlin/Native biên dịch native không đồng nghĩa sẽ nhanh hơn trong tác vụ mạng/clipboard I/O; đồng thời nó không thay thế Android SDK/Activity/ClipboardManager/ContentResolver. Chỉ cân nhắc NDK nếu benchmark chứng minh CPU-bound operation là bottleneck.

## 12.2. UI

- Android Views + XML là lựa chọn baseline vì UI đơn giản và dependency/runtime nhỏ.
- Không tuyên bố XML chắc chắn nhanh hơn Compose khi chưa benchmark.
- Main screen: Windows devices/discovery status, connected state, `Transfer Clipboard` button, status/result.
- Settings: trusted devices, auto-connect, confirmation preference, cache cleanup.

## 12.3. Lifecycle

- App mở: xin discovery, tìm Windows, kết nối WSS.
- Khi user nhấn Transfer: đọc clipboard hiện tại.
- Khi user chọn nhận transfer hoặc Windows push transfer: nhận/verify/set clipboard.
- Khi Activity/app bị đóng: disconnect WSS và cancel operation phù hợp.
- MVP không duy trì Foreground Service để đồng bộ nền.
- Nếu transfer ảnh lớn cần tiếp tục sau khi người dùng rời app/khóa màn hình, đó là yêu cầu mở rộng; khi đó đánh giá Foreground Service và Android background execution policy riêng. Không thêm trước khi có nhu cầu thực tế.

## 12.4. Clipboard implementation

- `ClipboardManager.getPrimaryClip()` chỉ gọi khi app đang có focus và người dùng chủ động Transfer.
- Kiểm tra `hasPrimaryClip()` và MIME.
- Duyệt tất cả `ClipData.Item` có trong current clip.
- Text: đọc `item.text`/coerce theo chính sách rõ ràng.
- Image: xử lý `item.uri` và đọc stream qua `ContentResolver`.
- Không mặc định URI là local file path.
- Ghi text bằng `ClipData.newPlainText()` và `setPrimaryClip()`.
- Ghi image bằng content URI trỏ tới file app-private thông qua ContentProvider/FileProvider tương thích; phải test quyền đọc từ app đích.
- Lưu file ảnh nhận đủ lâu để app đích có thể Paste sau khi app transfer đóng; dọn theo TTL/quota, không xóa ngay khi transfer ACK.

## 12.5. Android clipboard notification

- Android 12+ có thể hiển thị toast khi app đọc clipboard.
- Android 13+ có thể hiện visual confirmation/preview khi app ghi clipboard.
- Nếu set clipboard chứa nội dung nhạy cảm, dùng `ClipDescription.EXTRA_IS_SENSITIVE` theo API level phù hợp để tránh preview nhạy cảm.

---

# 13. Performance và Resource Strategy

Các mục sau là chiến lược, không phải benchmark result.

## 13.1. Startup

Windows:

- Win32 app, không khởi tạo UI framework lớn.
- System Tray startup path không cần dựng main window đầy đủ.
- Lazy-init các thành phần chỉ cần khi có connection/pairing.
- Server có thể start sau khi load identity/config.
- Tránh scan/discovery loop quá dày.

Android:

- Kotlin/JVM + release build/R8.
- Baseline Profile khi có thể.
- Không load ảnh lớn hoặc dựng preview trước khi user yêu cầu.
- Discovery và WSS connect chạy async, UI hiển thị sớm.
- Không khởi tạo mọi networking/security object trước màn hình đầu nếu chưa cần.

## 13.2. Network throughput

- Wi-Fi LAN làm đường truyền chính.
- TCP + TLS.
- WSS giữ control channel.
- HTTPS stream binary image.
- Dùng HTTP keep-alive khi có lợi.
- Không Base64.
- Không encode/decode ảnh không cần thiết.
- Không nén ảnh đã là JPEG/WebP/PNG.
- Dùng bounded buffer; bắt đầu PoC với chunk/buffer cỡ 64-256 KiB rồi benchmark.
- Có backpressure; không enqueue vô hạn.
- Giới hạn concurrent transfer ban đầu ở một transfer để giữ code/resource đơn giản.

## 13.3. Memory

- Không đọc toàn bộ ảnh lớn vào RAM hai lần.
- Snapshot có thể dùng temp file để lấy size/hash trước khi network transfer.
- Network streaming từ file/InputStream sang socket và ngược lại.
- Dọn buffer/temp file ngay khi hoàn tất hoặc fail.
- Đặt max image size và max pixel dimensions trong cấu hình protocol.

## 13.4. Idle behavior

Windows receiver khi idle:

- Chỉ giữ process, listener và một vài async I/O object.
- Không polling CPU.
- Không polling clipboard.
- Không discovery scan liên tục; dùng service registration và event-based callback khi phù hợp.
- Heartbeat chỉ cần khi client WSS đang kết nối; interval phải cân bằng detection và overhead.

Android:

- Không giữ process/service nền để chờ Windows.
- Không giữ socket khi app đã đóng.

## 13.5. KPI dự kiến để benchmark

Các con số từng được nêu trong trao đổi là mục tiêu ban đầu, không phải cam kết:

| Metric | Target hypothesis | Cách đo |
|---|---:|---|
| Windows tray process idle CPU | Gần 0% khi không có I/O | Performance Monitor/Process Explorer |
| Windows idle private working set | Mục tiêu thấp; ngưỡng cuối cần đo | Process Explorer |
| Windows main UI activation | Mục tiêu dưới vài trăm ms | Timestamp từ hotkey/tray đến first paint |
| Android cold start | Mục tiêu dưới khoảng 800 ms, cần đo trên máy thật | Android Macrobenchmark/Perfetto |
| Text transfer | Cảm nhận gần tức thì trên LAN | Timestamp user action đến ACK |
| Image throughput | So sánh với TCP goodput cùng mạng, mục tiêu ban đầu 80%+ | iperf3 baseline + app transfer benchmark |
| Integrity | 100% payload phải hash-match | Automated test |

Không dùng các target này để tuyên bố thành tích trước khi có benchmark lặp lại trên nhiều network/device.

---

# 14. Repository Layout Đề xuất

Monorepo để một AI Agent hoặc team có thể quản lý protocol và hai app trong cùng workspace.

```text
clipboard-transfer/
├── apps/
│   ├── android/
│   │   ├── app/
│   │   └── README.md
│   └── windows/
│       ├── src/
│       │   ├── app/
│       │   ├── ui/
│       │   ├── tray/
│       │   ├── clipboard/
│       │   ├── discovery/
│       │   ├── transport/
│       │   ├── transfer/
│       │   └── security/
│       └── README.md
├── protocol/
│   ├── SPEC.md
│   ├── schemas/
│   ├── examples/
│   └── test-vectors/
├── tests/
│   ├── protocol/
│   ├── integration/
│   ├── performance/
│   └── security/
├── docs/
│   ├── architecture.md
│   ├── security-model.md
│   ├── clipboard-compatibility.md
│   ├── protocol-decisions.md
│   └── testing-strategy.md
├── scripts/
├── .gitignore
└── README.md
```

Không cần tạo module `shared-cpp-core` lúc đầu. Nếu về sau có logic CPU-intensive thật sự dùng chung, có thể đánh giá lại.

---

# 15. Development Roadmap

## Phase 0: Requirement lock + Clipboard Compatibility PoC

**Ưu tiên cao nhất. Không nên bắt đầu app hoàn chỉnh trước khi PoC chứng minh được clipboard semantics.**

### Android PoC

- Lấy text hiện tại bằng ClipboardManager.
- Lấy một `ClipData.Item` URI image và đọc được stream.
- Lấy `ClipData` chứa nhiều item nếu tạo được từ app thử nghiệm.
- Ghi text bằng `setPrimaryClip` và Paste ở app khác.
- Ghi image URI thông qua app-owned ContentProvider và Paste ở app khác.
- Đo hành vi khi app đang foreground, background, screen lock.
- Test với clipboard được tạo từ nhiều nguồn khác nhau.

### Windows PoC

- Đọc `CF_UNICODETEXT`.
- Đọc `CF_DIB` và `CF_DIBV5`.
- Kiểm tra registered PNG format.
- Dùng WIC chuyển DIB ↔ PNG khi cần.
- Ghi text và image về clipboard.
- Test paste qua Notepad, browser, image editor và ứng dụng office phổ biến.
- Xác minh clipboard owner/memory ownership và tránh giữ clipboard lock.

### Output Phase 0

- Bảng clipboard formats thực tế theo nguồn ứng dụng.
- Kết quả paste compatibility.
- Định nghĩa chính xác logical item/multi-item behavior.
- Giới hạn file size và image dimensions ban đầu.

## Phase 1: Minimal Network PoC

- Nhập IP thủ công, chưa cần discovery.
- Windows WSS/HTTPS server.
- Android WSS/HTTPS client.
- Pairing tạm cho dev, không dùng trust-all TLS trong bản kiểm thử security.
- Gửi text hai chiều.
- Gửi/nhận image binary qua HTTPS streaming.
- SHA-256 verify và ACK.
- Test disconnect, timeout và cancel.

## Phase 2: Protocol & Security

- Khóa `protocol/SPEC.md` version 1.
- Device identity/key storage.
- QR pairing one-time token.
- Pinned certificate/public key.
- Trusted device list.
- Session token/nonce/replay protection.
- Payload limits và rate limits.
- Negative security tests.

## Phase 3: Discovery

- Android `NsdManager`.
- Windows DNS-SD API.
- Advertise device/service name và port.
- Fallback QR/manual IP.
- Test router/firewall/AP isolation.

## Phase 4: Native App UX

Windows:

- Win32 main window.
- System Tray.
- Embedded background receiver.
- Start with Windows tùy chọn.
- Minimize to tray.
- Settings/trusted devices.
- Notifications/transfer status.

Android:

- Main Activity.
- Device discovery/connection state.
- Transfer Clipboard button.
- Received/sent status.
- Settings/trusted devices.
- ContentProvider image paste support.

## Phase 5: Reliability & Performance

- Stress test ảnh lớn.
- Memory/CPU profiling.
- Hash mismatch tests.
- Connection loss/retry.
- Temporary storage cleanup.
- Cold/warm startup benchmark.
- Compare WSS binary chunking vs HTTPS streaming.
- Benchmark LAN và hotspot.

## Phase 6: Future Expansion (chỉ làm khi có nhu cầu)

- Wi-Fi Direct.
- Nhiều thiết bị được pair.
- Hỗ trợ thêm clipboard formats như HTML/RTF.
- Better multi-item UI/behavior.
- Optional foreground transfer on Android nếu cần chuyển app trong lúc gửi.
- Cross-platform UI hoặc platform khác nếu product scope thay đổi.

---

# 16. Test Plan và Acceptance Criteria

## 16.1. Functional tests

| ID | Test | Expected result |
|---|---|---|
| F-001 | Android text → Windows | Text được set vào Windows clipboard và Paste được |
| F-002 | Windows text → Android | Text được set vào Android clipboard và Paste được |
| F-003 | Android PNG → Windows | Ảnh được set vào Windows clipboard và Paste được vào app hỗ trợ image |
| F-004 | Windows bitmap/DIB → Android | Android có image URI và app đích đọc được ảnh |
| F-005 | Unicode/emoji/newline | Text không lỗi encoding |
| F-006 | Clipboard empty | App báo không có dữ liệu, không ghi đè clipboard đích |
| F-007 | Unsupported MIME | Báo không hỗ trợ, không crash |
| F-008 | One current clip with multiple Android items | Items được đọc đúng thứ tự và xử lý theo multi-item policy |
| F-009 | Multiple formats for one Windows clipboard object | Không tạo duplicate items |
| F-010 | Transfer canceled | Không apply payload chưa hoàn chỉnh |
| F-011 | User changes clipboard during transfer | Transfer dùng snapshot tại thời điểm bấm, không trộn dữ liệu mới |
| F-012 | Receiver clipboard locked by another app | Retry ngắn có giới hạn rồi báo lỗi; không treo UI |

## 16.2. Network tests

- Hai thiết bị cùng Wi-Fi router.
- Windows Ethernet + Android Wi-Fi cùng LAN.
- Windows phát hotspot hoặc Android phát hotspot.
- Mạng không có Internet.
- Router chặn multicast.
- AP/client isolation.
- Windows firewall Private/Public profile.
- IP đổi giữa phiên.
- Wi-Fi disconnect/reconnect.
- WSS handshake fail.
- HTTPS upload/download fail.
- Server app Exit khi Android đang kết nối.

## 16.3. Security tests

- Unknown device không thể authenticate.
- QR pairing token hết hạn không dùng lại được.
- Device đã revoke không thể kết nối.
- Wrong certificate/public-key pin bị từ chối.
- Replay transfer message bị từ chối.
- Hash mismatch không ghi clipboard.
- Declared size không khớp thực tế bị từ chối.
- MIME spoofing không dẫn đến parser nguy hiểm.
- Oversized body bị chặn.
- Malformed JSON/message không crash.
- Không expose listener ra public WAN.
- Không log clipboard contents hoặc secret.

## 16.4. Lifecycle/resource tests

Windows:

- Start bình thường.
- Start with Windows bật/tắt.
- Close window → tray.
- Exit → listener đóng và process kết thúc.
- Không có client → CPU idle gần 0.
- Không monitor clipboard.

Android:

- Open app → discover/connect.
- Tap Transfer khi app foreground.
- App chuyển background trước khi đọc clipboard: báo lỗi/đợi foreground, không cố bypass policy.
- App bị background trong lúc transfer: behavior phải được kiểm tra và hiển thị trạng thái; MVP có thể yêu cầu user giữ app mở.
- App đóng → WSS disconnect và cleanup.
- No foreground/background service trong MVP.

## 16.5. Performance tests

- Cold start và warm start.
- Time to device discovered.
- WSS connect/auth latency.
- Text transfer end-to-end latency.
- Image transfer throughput.
- CPU/RAM idle và active.
- TLS handshake overhead.
- Hashing cost.
- WSS large binary vs HTTPS stream.
- Compare app throughput against iperf3 TCP goodput trên đúng network path.

---

# 17. Rủi ro và các điểm cần xác minh

| ID | Rủi ro/điểm chưa rõ | Vì sao quan trọng | Cách xử lý |
|---|---|---|---|
| R-001 | Windows current clipboard có format nào theo từng app nguồn | Không phải app nào cũng copy image thành PNG | PoC CF_DIBV5/CF_DIB/registered PNG và WIC |
| R-002 | Android clipboard URI permission khác nhau theo nguồn | Không phải mọi content URI đều đọc được giống nhau | PoC với Gallery, browser, Files, messaging apps |
| R-003 | Multi-item Android sang Windows không có generic list clipboard | Windows clipboard không giống ClipData | Chọn item qua UI nếu >1 |
| R-004 | Mixed text + image clipboard compatibility | App đích có thể không support mixed clip | Hạn chế MVP hoặc test từng target app |
| R-005 | Windows DNS-SD/mDNS bị chặn | Discovery có thể fail dù network direct vẫn được | Manual IP/QR fallback |
| R-006 | TLS self-signed/pinning design | Không được dùng trust-all | Thiết kế pairing/pinning và rotation |
| R-007 | WSS + HTTPS dùng chung port | Có thể phức tạp khi route upgrade và HTTP | PoC bằng Boost.Beast trước |
| R-008 | WebSocket large message/backpressure | Queue có giới hạn; ảnh lớn dễ tốn RAM | Dùng HTTPS stream hoặc chunk + ACK |
| R-009 | Android app backgrounded during transfer | Clipboard read policy và lifecycle | Snapshot sớm; MVP yêu cầu giữ app foreground |
| R-010 | Clipboard image content provider lifetime | Paste có thể diễn ra sau khi transfer app đóng | App-owned provider + temp file TTL/quota |
| R-011 | Windows clipboard locked by another process | Ghi clipboard có thể fail tạm thời | Retry ngắn, bounded, báo lỗi |
| R-012 | Auto-receive có thể ghi đè clipboard | Rủi ro clipboard poisoning | Trusted devices + user-initiated sender + confirmation setting |
| R-013 | Windows 10 support lifecycle | Windows 10 Home/Pro đã kết thúc hỗ trợ chung 2025-10-14 | Vẫn giữ compatibility target theo yêu cầu, nhưng ghi chú hệ điều hành cũ và test build 22H2 |

## 17.1. Multi-item behavior cần chốt trước UI final

Đây là quyết định sản phẩm chưa được xác nhận hoàn toàn:

- Nếu Android current `ClipData` chứa nhiều item và gửi sang Windows: đề xuất hiển thị mini chooser để user chọn một item làm system clipboard. Không tự ghép text và không bỏ item im lặng.
- Nếu Windows current clipboard chỉ đại diện một logical item: truyền đúng logical item, bất kể nó có nhiều clipboard formats.
- Nếu sau này muốn hỗ trợ danh sách nhiều item như clipboard manager, đó là feature khác và không nằm trong MVP.

## 17.2. WSS + HTTPS cần benchmark với Pure WSS

Không được tuyên bố Hybrid luôn nhanh hơn Pure WSS.

- Hybrid: separation tốt, streaming HTTP tiện hơn, có thêm HTTPS request/connection handling.
- Pure WSS: ít endpoint hơn, một channel, nhưng image phải chunk và quản lý backpressure/queue.
- PoC cả hai với kích thước image thực tế; chọn phương án đơn giản nhất đạt throughput/RAM mục tiêu.

---

# 18. Lựa chọn Win32 API vs Qt Widgets

## Win32 API được chọn làm baseline

Lý do:

- Ứng dụng Windows chỉ có vài màn hình đơn giản.
- Tích hợp trực tiếp clipboard, System Tray, message loop và global hotkey.
- Ít framework runtime/plugin hơn.
- Có thể đóng gói gọn hơn.
- Phù hợp một tiện ích Windows-only.

## Qt Widgets là phương án thay thế

Ưu điểm:

- Layout/widget/signal-slot tiện lợi.
- Dễ xây UI phức tạp và maintain.
- Có abstraction cho clipboard, tray, networking, WebSocket và JSON.
- Dễ mở rộng sang nền tảng desktop khác.

Nhược điểm trong scope hiện tại:

- Phải deploy Qt runtime/plugins phù hợp.
- Dependency footprint lớn hơn Win32 thuần.
- Một phần chức năng vẫn cần platform-specific native API.

**Không có tuyên bố benchmark rằng Win32 chắc chắn nhanh hơn Qt với một tỷ lệ cụ thể.** Đây là lựa chọn dựa trên scope nhỏ và mục tiêu dependency/footprint thấp. Nếu UI scope tăng nhiều hoặc cần đa nền tảng, đánh giá Qt lại.

Nguồn:
- [Qt for Windows deployment](https://doc.qt.io/qt-6/windows-deployment.html)

---

# 19. Tech Stack Baseline

## Android

| Layer | Technology |
|---|---|
| Language | Kotlin/JVM |
| UI | Android Views + XML |
| App lifecycle | Activity lifecycle |
| Clipboard | ClipboardManager + ClipData |
| Image access | ContentResolver + ContentProvider |
| Async | Kotlin Coroutines |
| WebSocket | OkHttp WebSocket |
| HTTPS | OkHttp |
| Discovery | NsdManager |
| Secure key storage | Android Keystore |
| Build | Gradle |
| Release optimization | R8, Baseline Profile |

## Windows

| Layer | Technology |
|---|---|
| Language | C++20 |
| UI | Win32 API |
| System Tray | Shell_NotifyIcon |
| Hotkey | RegisterHotKey (optional) |
| Clipboard | Win32 Clipboard API |
| Image conversion | Windows Imaging Component |
| Async I/O | Boost.Asio |
| HTTP/WebSocket | Boost.Beast |
| TLS | OpenSSL |
| JSON | nlohmann/json |
| Secure storage | Windows DPAPI |
| Discovery | Windows DNS-SD API |
| Build | CMake + MSVC |
| Package manager | vcpkg |

## Wire protocol

| Layer | Baseline |
|---|---|
| Local discovery | mDNS/DNS-SD |
| Transport | TCP |
| Control | WSS |
| Text | WSS text/control message |
| Image | HTTPS binary streaming |
| Encryption | TLS 1.3 preferred, TLS 1.2 fallback if needed |
| Integrity | SHA-256 |
| Metadata | JSON UTF-8 |
| Image payload | Raw binary |
| Versioning | Explicit protocolVersion |

---

# 20. Những điều AI tiếp nhận KHÔNG được tự ý thay đổi

1. Không biến sản phẩm thành clipboard synchronization.
2. Không thêm clipboard listener/monitoring mặc định.
3. Không cố đọc clipboard history của Gboard/Windows history.
4. Không yêu cầu Android chạy nền liên tục.
5. Không triển khai Android server nếu kiến trúc client-to-Windows-server đáp ứng được.
6. Không thêm cloud/server trung gian.
7. Không dùng Base64 cho ảnh.
8. Không đọc toàn bộ ảnh lớn vào RAM nếu có thể stream.
9. Không dùng trust-all TLS certificate verifier.
10. Không ghi clipboard trước khi verify payload.
11. Không xem nhiều clipboard formats của Windows là nhiều item độc lập.
12. Không dùng Kotlin/Native chỉ với lý do “native sẽ nhanh hơn”.
13. Không thêm NDK/JNI/shared C++ core nếu chưa có benchmark chứng minh cần thiết.
14. Không thêm Qt chỉ để làm một giao diện rất nhỏ nếu Win32 đủ đáp ứng.
15. Không tuyên bố các KPI là kết quả đã đạt khi chưa benchmark.
16. Không bỏ qua API/lifecycle restrictions của Android.

---

# 21. Việc AI tiếp theo nên làm

AI tiếp nhận cần tiếp tục theo thứ tự sau, không bắt đầu bằng việc tạo toàn bộ project ngay lập tức.

## Task 001: Validate Clipboard Semantics

- Lập PoC Android Kotlin cho current clipboard read/write text/image.
- Lập PoC Windows C++/Win32 cho current clipboard read/write text/image.
- Xác minh Windows image formats thực tế.
- Xác minh Android URI/content provider access.
- Xác minh multi-item behavior và đề xuất UX cụ thể.
- Ghi lại kết quả và limitation.

**Deliverable:** `docs/clipboard-compatibility.md` + PoC code.

## Task 002: Protocol Design

- Soạn `protocol/SPEC.md`.
- Định nghĩa message types, state machine, data model, error codes, payload limits, version negotiation.
- Chốt một hay hai TCP/TLS port.
- PoC WSS + HTTPS trên Boost.Beast/OkHttp.
- Benchmark Pure WSS chunking so với hybrid.

**Deliverable:** Protocol specification, JSON schemas và test vectors.

## Task 003: Secure Pairing Design

- Định nghĩa device identity.
- QR pairing one-time token, expiry, replay protection.
- TLS certificate/public-key pinning.
- Credential storage Android Keystore/Windows DPAPI.
- Firewall binding/local subnet rules.

**Deliverable:** `docs/security-model.md` và threat model.

## Task 004: Minimal End-to-End Vertical Slice

- Windows server start thủ công.
- Android nhập IP/scan QR.
- WSS kết nối.
- Text transfer hai chiều.
- Một image transfer hai chiều qua HTTPS streaming.
- SHA-256 verify.
- Clipboard apply.

Chưa cần UI đẹp, discovery tự động hoặc auto-start ở task này.

## Task 005: Discovery and Receiver Lifecycle

- Thêm mDNS/DNS-SD.
- Thêm System Tray Windows.
- Embedded server lifecycle.
- Optional Start with Windows.
- Android discovery/connect khi app foreground.

## Task 006: Reliability, UX, Performance

- Error handling.
- Retry/cancel.
- Multi-item chooser.
- Image URI lifetime.
- Memory and throughput benchmark.
- Security test suite.

---

# 22. Chưa quyết định / cần người dùng xác nhận sau PoC

| Topic | Baseline hiện tại | Khi nào cần quyết định |
|---|---|---|
| Product name/package ID | Chưa đặt | Trước khi tạo release identity |
| Android minSdk | Chưa chọn | Sau khi kiểm tra target device/base requirement |
| Android targetSdk/compileSdk | Dùng latest stable tại thời điểm code | Khi khởi tạo Gradle project |
| Windows supported builds | Windows 10/11 | Chốt baseline Windows 10 22H2 và Windows 11 builds |
| Windows auto-start default | Opt-in | Khi thiết kế installer/settings |
| Windows background/manual mode | Background System Tray baseline, manual option | Khi làm settings |
| Pairing UX | QR + one-time token baseline | Sau threat model/PoC |
| WSS + HTTPS same port | Ưu tiên PoC | Trước khi khóa server architecture |
| Pure WSS vs hybrid | Hybrid baseline | Sau benchmark payload thực tế |
| Multi-item to Windows | Mini chooser nếu nhiều logical item | Trước UI final |
| Mixed text/image ClipData | Chỉ nếu app đích tương thích | Sau compatibility tests |
| Max image size | Chưa chốt | Sau workload và memory benchmark |
| Temp image TTL/quota | Chưa chốt | Trước release |
| Auto-apply from trusted device | Baseline đề xuất, có setting confirmation | Khi hoàn tất security/UX review |
| Wi-Fi Direct | Future | Nếu LAN/hotspot không đáp ứng use case |
| Bluetooth | Không thuộc MVP | Chỉ mở lại nếu có use case cụ thể |

---

# 23. Tài liệu kỹ thuật tham khảo

Các link dưới đây là tài liệu chính thức hoặc tài liệu dự án nền tảng. AI tiếp nhận nên kiểm tra lại phiên bản/latest docs trước khi code, vì SDK và thư viện có thể thay đổi.

## Android

- [Copy and paste](https://developer.android.com/develop/ui/views/touch-and-input/copy-paste)
- [ClipboardManager API](https://developer.android.com/reference/android/content/ClipboardManager)
- [ClipData API](https://developer.android.com/reference/android/content/ClipData)
- [Android 10 privacy changes](https://developer.android.com/about/versions/10/privacy/changes)
- [Use network service discovery (NSD)](https://developer.android.com/develop/connectivity/wifi/use-nsd)
- [Android Keystore system](https://developer.android.com/privacy-and-security/keystore)
- [OkHttp](https://github.com/square/okhttp)
- [OkHttp WebSocket API](https://square.github.io/okhttp/5.x/okhttp/okhttp3/-web-socket/)

## Windows

- [Clipboard Operations](https://learn.microsoft.com/en-us/windows/win32/dataxchg/clipboard-operations)
- [Clipboard API](https://learn.microsoft.com/en-us/windows/win32/dataxchg/clipboard)
- [Notification Area / System Tray](https://learn.microsoft.com/en-us/windows/win32/shell/notification-area)
- [RegisterHotKey](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-registerhotkey)
- [DnsServiceRegister](https://learn.microsoft.com/en-us/windows/win32/api/windns/nf-windns-dnsserviceregister)
- [DnsServiceBrowse](https://learn.microsoft.com/en-us/windows/win32/api/windns/nf-windns-dnsservicebrowse)
- [DnsServiceResolve](https://learn.microsoft.com/en-us/windows/win32/api/windns/nf-windns-dnsserviceresolve)
- [Windows DPAPI / Data Protection](https://learn.microsoft.com/en-us/windows/win32/secauthn/data-protection)
- [Windows 10 release information and end of support](https://learn.microsoft.com/en-us/windows/release-health/release-information)

## C++ Networking / Qt alternative

- [Boost.Asio](https://www.boost.org/doc/libs/latest/doc/html/boost_asio.html)
- [Boost.Beast introduction](https://www.boost.org/doc/libs/latest/libs/beast/doc/html/beast/introduction.html)
- [Boost.Beast WebSocket](https://www.boost.org/latest/libs/beast/doc/html/beast/using_websocket.html)
- [Boost.Beast examples](https://www.boost.org/latest/libs/beast/doc/html/beast/examples.html)
- [OpenSSL](https://www.openssl.org/docs/)
- [nlohmann/json](https://github.com/nlohmann/json)
- [Qt for Windows deployment](https://doc.qt.io/qt-6/windows-deployment.html)

---

# 24. Kết luận kiến trúc hiện tại

Baseline kiến trúc đề xuất:

```text
Android
  Kotlin/JVM
  Android Views + XML
  ClipboardManager + ClipData
  OkHttp WebSocket + HTTPS client
  NsdManager
  Android Keystore
       |
       | WSS: control, text, events, ACK
       | HTTPS: image binary upload/download
       |
Windows
  C++20 + Win32 API
  System Tray (single process)
  Embedded Boost.Beast WSS/HTTPS server
  Boost.Asio async I/O
  Win32 Clipboard API + WIC
  Windows DNS-SD API
  OpenSSL + DPAPI
```

Nguyên tắc sản phẩm:

- **On-demand:** Chỉ transfer khi user nhấn nút.
- **Current clipboard only:** Không history, không monitor.
- **Windows always-ready (opt-in):** Receiver ở System Tray; không phải Windows Service.
- **Android foreground-only:** App mở thì kết nối; đóng app thì disconnect.
- **Local-first:** LAN/Hotspot, không cần cloud.
- **Secure by default:** Pairing, pinned identity, TLS, trusted devices, checksum.
- **Streaming-first:** Không Base64, không load toàn bộ ảnh lớn vào RAM.
- **Small modular apps:** Không microservices, không database history, không framework nặng nếu không cần.
- **Evidence-based:** PoC và benchmark quyết định các điểm chưa chắc chắn.

Đây là source of truth tạm thời để tiếp tục phân tích và triển khai. Hãy giữ phạm vi hẹp, ưu tiên chứng minh clipboard interoperability và end-to-end transfer trước khi đầu tư vào giao diện hoặc tính năng mở rộng.

---

# 25. Prompt bàn giao để khởi động AI Agent tiếp theo

Có thể dùng nguyên văn prompt dưới đây khi gửi file này cho AI Agent mới:

> Bạn được giao tiếp quản dự án Cross-Device Clipboard Transfer. Hãy đọc đầy đủ file `clipboard-transfer-project-handover.md` trước khi đưa ra bất kỳ quyết định hoặc viết code nào.
>
> Mục tiêu là xây dựng một ứng dụng Android native và một ứng dụng Windows 10/11 native để người dùng chủ động chuyển text/image đang có trong clipboard hiện tại giữa hai thiết bị ở gần nhau. Đây là clipboard transfer theo yêu cầu, tuyệt đối không phải clipboard synchronization: không theo dõi clipboard, không lưu clipboard history, không tự đồng bộ khi Copy và không cần cloud/server trung gian.
>
> Baseline hiện tại là Android Kotlin/JVM + Android Views/XML; Windows C++20 + Win32 API, chạy một process có System Tray và embedded receiver; Android là foreground WebSocket client; Windows là WSS/HTTPS server. WSS được đề xuất cho control/events/text, HTTPS streaming cho image binary. Discovery ưu tiên mDNS/DNS-SD, có manual IP/QR fallback. Security gồm QR pairing/one-time credential, pinned device identity, TLS, trusted devices và SHA-256. Đây là baseline cần kiểm chứng, không phải kết quả benchmark.
>
> Hãy phân biệt rõ các quyết định người dùng đã xác định với các lựa chọn kiến trúc mới chỉ là đề xuất. Không được nói rằng một target hiệu năng đã đạt nếu chưa có phép đo. Không tự ý thêm Kotlin/Native, NDK/JNI, Shared C++ Core, Qt, Windows Service, Android background service, clipboard listener, clipboard history, Bluetooth, Wi-Fi Direct, cloud, microservices hoặc file-transfer scope tổng quát.
>
> Bước tiếp theo phải là Phase 0: tạo PoC nhỏ để xác minh Android clipboard text/image URI, Windows clipboard text/image formats, multi-item semantics, và khả năng Paste ở app đích. Sau đó mới khóa protocol. Không bắt đầu bằng việc tạo toàn bộ giao diện hoặc viết toàn bộ sản phẩm.
>
> Đặc biệt chú ý: Android `ClipData` có thể có nhiều `ClipData.Item`, trong khi Windows clipboard formats thường là các biểu diễn thay thế của cùng một nội dung. Không được coi chúng là cùng một khái niệm. Nếu nhiều item Android được gửi sang Windows, dùng mini chooser cho người dùng chọn item cần đặt vào Windows system clipboard, trừ khi PoC chứng minh một cách biểu diễn tương thích tốt hơn.
>
> Khi có điểm chưa rõ, trước tiên hãy kiểm tra tài liệu chính thức và tạo PoC. Chỉ hỏi người dùng khi cần một quyết định sản phẩm thực sự, không hỏi lại các yêu cầu đã được ghi rõ trong handover. Mọi thay đổi khỏi baseline phải nêu lý do, trade-off, tác động đến năm tiêu chí trọng tâm và bằng chứng benchmark/test nếu có.
>
> Deliverable đầu tiên: kế hoạch PoC Phase 0, danh sách test cases, cấu trúc repo tối thiểu và kết quả kiểm tra clipboard interoperability trên cả hai hệ điều hành.

---

**End of handover document.**
