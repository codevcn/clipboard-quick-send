# Chế độ chạy nền chờ nhận trên Android (`v1.6.0+`)

> Áp dụng cho **Android `v1.6.0` (`versionCode = 9`)** trở lên.  
> Quyết định thiết kế liên quan: [ADR-0003](../decisions/0003-android-fgs-special-use.md).

## 1. Hành vi người dùng (UX)

- Công tắc trong **Cài đặt**: **`"Chạy nền chờ nhận từ máy tính"`** — **mặc định Tắt**.
- **Khi Tắt:** Giữ nguyên hành vi *foreground-only* (ngắt WebSocket/mDNS khi rời app). Chân trang hiển thị: `"Chỉ đọc và truyền clipboard khi bạn bấm nút • Không chạy ngầm"`.
- **Khi Bật (và đã ghép nối PC):**
  - Hiện thông báo nền tĩnh, im lặng (`cqs_bg_listener`, icon Dot Matrix `#0D9488`, tiêu đề `"Clipboard Quick Send"`, nội dung trạng thái kết nối và nút **`"Tắt"`**).
  - Chân trang đổi sang: `"Đang bật chạy nền chờ nhận từ máy tính • Chỉ đọc clipboard khi bạn bấm gửi"`.
  - Khi PC gửi dữ liệu lúc app đang ở nền hoặc tắt màn hình:
    - Điện thoại **rung** và hiện thông báo ưu tiên cao (`cqs_incoming_clip`, `VISIBILITY_PRIVATE`, **không** lộ nội dung văn bản trên màn hình khóa).
    - **Chạm 1 lần** vào thông báo mở `MainActivity`, chờ `hasWindowFocus == true` rồi nạp vào Clipboard (và hiện thẻ preview nếu là ảnh). Nếu mở app từ launcher (không chạm thông báo) mà đang bật hỏi xác nhận, app vẫn hỏi xác nhận trước khi nạp.
    - Riêng **ảnh**, nếu đang bật **"Tự động lưu ảnh nhận được vào Thư viện (Pictures/ClipboardQuickSend)"**: ảnh được lưu thẳng vào Thư viện ngay ở nền (không cần chạm mở app) và gắn cờ `alreadyAutoSaved = true` để không lưu trùng khi mở xem preview.
  - Bấm nút **`"Tắt"`** ngay trên thông báo nền sẽ tắt công tắc, dừng dịch vụ, hủy thông báo và cập nhật chân trang ngay lập tức.

## 2. Ràng buộc kỹ thuật & tiết kiệm pin

- **Một kết nối duy nhất (`AppRuntime`):** Singleton `AppRuntime` giữ `TransferController(applicationContext)` dùng chung giữa `MainActivity` và `BackgroundReceiveService`, tránh mở trùng WebSocket.
- **Tách vòng đời (`backgroundSessionGeneration` vs `foregroundGeneration`):** Khi app chuyển xuống nền lúc `backgroundReceiveEnabled = true`, hủy pairing/share/gửi đi nhưng giữ WebSocket và lượt nhận đến đang chạy.
- **Không đốt pin vì mDNS:** Gỡ `MulticastLock` ngay khi WebSocket kết nối thành công ở nền. Vòng lặp kiểm tra mỗi `15s` **không làm gì** khi đang kết nối; chỉ thử kết nối lại (và bật mDNS ngắn nếu IP thay đổi) khi bị mất kết nối.
- **Khai báo Manifest sạch:** `foregroundServiceType="specialUse"` (`PROPERTY_SPECIAL_USE_FGS_SUBTYPE = "lan_clipboard_receiver"`), `android:exported="false"`. Quyền bổ sung chỉ gồm `FOREGROUND_SERVICE`, `FOREGROUND_SERVICE_SPECIAL_USE`, `POST_NOTIFICATIONS`, `VIBRATE`.
- **TTL dữ liệu chờ:** `PendingBackgroundClip` tự hết hạn sau **30 phút** (khớp `ClipboardImageProvider`), bị thay thế nếu có dữ liệu mới hơn, và bị xóa khi tắt chạy nền hoặc ngắt ghép nối.

## 3. Giới hạn cần lưu ý trên Android 13–16

- Trên `SM-A505F` (API 30) đã kiểm chứng chạy thực tế FGS, icon thông báo và nút **Tắt**.
- Trên Android 13+ (vd: OPPO A60 / API 36), hộp thoại xin quyền `POST_NOTIFICATIONS` bật khi người dùng bật công tắc; nếu từ chối quyền thông báo, dịch vụ vẫn chạy không crash nhưng không hiện cảnh báo rung.
- Một số ROM tùy biến mạnh (như ColorOS) có thể tự đóng băng app nền khi khóa máy lâu — người dùng có thể cho phép chạy nền riêng cho app trong cài đặt pin của máy nếu gặp tình trạng này.

## 4. Mã nguồn chính

- `apps/android/app/src/main/java/com/clipquicksend/app/AppRuntime.kt`
- `apps/android/app/src/main/java/com/clipquicksend/app/service/BackgroundReceiveService.kt`
- `apps/android/app/src/main/java/com/clipquicksend/app/transfer/TransferController.kt`
- `apps/android/app/src/main/java/com/clipquicksend/app/media/MediaStoreImageSaver.kt`
- `apps/android/app/src/main/res/drawable/ic_stat_cqs.xml`
