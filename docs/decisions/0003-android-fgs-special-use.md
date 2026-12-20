# ADR-0003: Dùng Foreground Service `specialUse` tùy chọn (mặc định Tắt) cho nhận nền Android

- **Trạng thái:** Accepted
- **Ngày:** 2026-12-20

## Bối cảnh
Từ `v1.0.0–v1.5.1`, Android app hoạt động *foreground-only*: ngắt kết nối khi rời app. Khi người dùng muốn luôn nhận clipboard từ máy tính mà không phải mở sẵn app, có hai ràng buộc Android hiện đại cần giải quyết:
1. Từ **Android 10+**, ứng dụng nền không được ghi thẳng vào clipboard khi chưa có window focus.
2. Từ **Android 14–16 (`targetSdk = 36`)**, mọi Foreground Service phải khai báo `foregroundServiceType` hợp lệ:
   - `dataSync` bị giới hạn timeout **6 giờ** trên Android 15/16.
   - `connectedDevice` đòi thêm quyền Bluetooth/vị trí/Companion không phù hợp với công cụ Wi-Fi LAN thuần.

## Quyết định
- **Opt-in, mặc định Tắt:** Thêm công tắc `"Chạy nền chờ nhận từ máy tính"` (`backgroundReceiveEnabled = false`). Khi Tắt, giữ nguyên hành vi *foreground-only*.
- **Loại service:** Dùng `android:foregroundServiceType="specialUse"` kèm `<property android:name="android.app.PROPERTY_SPECIAL_USE_FGS_SUBTYPE" android:value="lan_clipboard_receiver" />` và `android:exported="false"`. Không xin `WAKE_LOCK`, `RECEIVE_BOOT_COMPLETED`, hay `REQUEST_IGNORE_BATTERY_OPTIMIZATIONS`.
- **Single-owner controller (`AppRuntime`):** Dùng chung duy nhất 1 `TransferController` giữa `MainActivity` và `BackgroundReceiveService`; tách `backgroundSessionGeneration` khỏi `foregroundGeneration`.
- **UX tuân thủ giới hạn OS:** Khi nhận ở nền, rung + hiện thông báo `IMPORTANCE_HIGH` riêng tư (`VISIBILITY_PRIVATE`, không lộ văn bản trên màn hình khóa); chạm 1 lần để mở app nạp vào Clipboard. Riêng ảnh khi bật tự động lưu sẽ ghi thẳng vào `Pictures/ClipboardQuickSend` qua `MediaStoreImageSaver` (không lưu trùng khi mở preview).
- **Tiết kiệm pin:** Gỡ `MulticastLock` ngay khi WebSocket kết nối xong ở nền; không làm gì trong chu kỳ 15s khi đang kết nối.

## Hệ quả
- **Ưu:** Rất nhẹ máy, tôn trọng quyền riêng tư (không đọc clipboard nền, mặc định Tắt), không đụng quyền nguy hiểm, tương thích chuẩn Android 14–16.
- **Đánh đổi:** Trên ROM tùy biến mạnh (vd: ColorOS), hệ thống có thể vẫn hạn chế app nền khi khóa máy lâu; thông báo tĩnh sẽ xuất hiện trên thanh trạng thái khi tính năng được bật (có nút **Tắt** trực tiếp).
