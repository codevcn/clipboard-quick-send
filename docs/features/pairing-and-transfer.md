# Ghép nối & Truyền clipboard

> Áp dụng cho **Windows `v1.5.2`** · **Android `v1.6.0`** · **Protocol `v1-draft` (`protocolVersion = 1`)**.

## 1. Hành vi người dùng (UX)

### Ghép nối lần đầu & kết nối lại
- **Ghép nối bằng QR:** Trên Windows bấm **Ghép nối (QR)**. Mã QR có hiệu lực **`300 giây` (5 phút)** (hiển thị đếm ngược theo giây) và **tự động tạo mã mới** khi hết hạn. Trên Android bấm **Quét QR** và xác nhận chấp nhận trên Windows.
- **Dự phòng nhập thủ công:** Hỗ trợ nhập IP, cổng TLS, host/server ID, tiền tố `SHA-256` và token ghép nối trên Android nếu không dùng được camera.
- **Kết nối lại chủ động:** Android có nút **Kết nối lại** ngay trong section trạng thái kết nối.

### Truyền từ Android → Windows
- **Ô nhập nhanh:** Không tự focus khi mở app; chạm vùng ngoài để ẩn bàn phím; nút `X` chỉ xóa nội dung ô nhập (không đụng clipboard).
  - Nếu ô có chữ: khi bấm **Gửi đến máy tính**, app tự copy văn bản vào clipboard Android trước rồi mới gửi. Dòng gợi ý đổi sang in đậm màu `#0D9488`.
  - Nếu ô trống: lấy nội dung hiện tại trong clipboard Android.
- **Thanh nút đáy cố định:** Tự đổi nhãn & ẩn icon gửi theo trạng thái kết nối (`"Kết nối máy tính để bắt đầu"` / `"Đang kết nối máy tính…"` / `"Chưa kết nối được máy tính"` / `"Gửi đến máy tính"`).
- **Chọn ảnh từ thư viện:** Dùng **Android Photo Picker**, chọn xong gửi ngay đến Windows (không cần copy ảnh thủ công).
- **Share Sheet & Direct Share:** Hỗ trợ nhận chia sẻ `image/*` (`SEND`, `SEND_MULTIPLE`) và `text/plain` (`SEND`), kèm shortcut Direct Share; tự gửi ngay khi đang kết nối PC.
- **Khi nhận trên Windows:** Nếu lượt truyền có nhiều mục, Windows mở hộp thoại chọn mục (`chooser_dialog.cpp`) thay vì ghi đè mù.

### Truyền từ Windows → Android
- Trên Windows bấm **Gửi clipboard đến điện thoại** (hoặc gửi nhanh từ menu khay hệ thống / nhấn `Enter` trong ô nhập — xem [desktop-ux.md](./desktop-ux.md)).
- Trên Android, khi đang mở app (hoặc qua chế độ nền tùy chọn — xem [background-receive.md](./background-receive.md)):
  - Nếu bật **"Hỏi xác nhận trước khi nhận từ máy tính vào clipboard"**: hiện hộp thoại xác nhận trước khi ghi clipboard.
  - Nếu nhận **ảnh**: hiển thị thẻ **preview ảnh**; chạm ảnh để mở **Lightbox hỗ trợ pinch-to-zoom**; có nút **Lưu ảnh vào điện thoại** (`Pictures/ClipboardQuickSend` trên Android 10+ hoặc SAF picker trên Android 8–9).
  - Công tắc **"Tự động lưu ảnh nhận được vào Thư viện (Pictures/ClipboardQuickSend)"** (mặc định Tắt) tự lưu ngay khi nhận ảnh.

## 2. Ràng buộc kỹ thuật & bảo mật

- **Đơn cổng TLS `48721`:** Control plane qua `WSS /v1/ws` + payload lớn qua `HTTPS` streaming `128 KiB` ([protocol/SPEC.md](../../protocol/SPEC.md)).
- **Giới hạn payload (`ProtocolLimits` / `ProtocolConstants`):**
  - Control frame tối đa `64 KiB`; text inline tối đa `32 KiB`; text UTF-8 tối đa `8 MiB`.
  - Ảnh tĩnh `PNG`, `JPEG`, `WebP` (chặn WebP động): tối đa `50 MiB`, `16384 × 16384 px`, `64 MP`.
  - Tối đa `8` mục / lượt, tổng `100 MiB`, `1` lượt truyền đồng thời (`transfer_expiry_seconds = 120`, `pairing_ttl_seconds = 300`).
- **Xác thực & lưu khóa:** Token ghép nối CSPRNG 256-bit dùng 1 lần; ghim chứng chỉ (`certSha256` + `SPKI` + `SAN`); lưu khóa bằng Windows DPAPI và Android Keystore `AES-256-GCM`.
- **mDNS discovery:** Windows quảng bá DNS-SD, Android dò qua `NsdManager` (chỉ giữ `MulticastLock` khi cần). Nhập IP thủ công vẫn **bắt buộc** đi qua TLS pinning.
- **Tệp tạm & ContentProvider:** Android phục vụ ảnh qua `ClipboardImageProvider` read-only (`TTL 30 phút`, quota `100 MiB / 20 tệp`, bảo vệ URI đang nằm trong clipboard); lỗi quyền ảnh hết hạn hiển thị câu chữ thân thiện (không lộ thuật ngữ `URI`).
- **Dọn tệp tạm Windows:** Dùng Win32 API có giới hạn thay vì `std::filesystem::remove_all()` ([ADR-0002](../decisions/0002-win32-cleanup-over-std-filesystem.md)).

## 3. Mã nguồn chính

- Windows: `apps/windows/src/transfer/transfer_coordinator.cpp`, `apps/windows/src/clipboard/`, `apps/windows/src/security/trust_store.cpp`, `apps/windows/src/discovery/mdns_win.cpp`
- Android: `apps/android/app/src/main/java/com/clipquicksend/app/transfer/TransferController.kt`, `clipboard/ClipboardRepository.kt`, `clipboard/ClipboardImageProvider.kt`, `media/MediaStoreImageSaver.kt`, `discovery/MdnsDiscoveryManager.kt`
