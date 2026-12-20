# ADR-0001: Chuyển Android updater về Mức 1 (bỏ `REQUEST_INSTALL_PACKAGES`)

- **Trạng thái:** Accepted (thay thế Mức 2 trên Android của `v1.4.0`)
- **Ngày:** 2026-12-20

## Bối cảnh
Ở bản `v1.4.0`, cả Windows và Android đều triển khai updater **Mức 2** (tự tải gói cài và gọi cài đè trong app). Sau khi cài `v1.4.0` lên điện thoại Android thật, **Google Play Protect** bật cảnh báo nguy hiểm — hiện tượng thường gặp với APK sideload không ký bởi Play Store nhưng khai báo quyền `REQUEST_INSTALL_PACKAGES` kèm luồng tự tải và cài APK (dấu hiệu giống *dropper*).

## Quyết định
- **Android chuyển sang Mức 1 (từ `v1.5.0`):**
  - Gỡ hoàn toàn `REQUEST_INSTALL_PACKAGES`, `FileProvider .updates`, `update_file_paths.xml` và mã tải/cài APK trong `UpdateManager.kt`.
  - Giữ nguyên tự động kiểm tra `update-manifest.json` mỗi 12 giờ, chấm tròn cam `#F59E0B` trên icon Cài đặt và mục cập nhật inline.
  - Khi người dùng bấm **"Cập nhật ngay"**, app mở đường dẫn tải APK / GitHub Release bằng trình duyệt hệ thống để người dùng tự mở cài đè.
- **Windows giữ nguyên Mức 2:** Không chịu ràng buộc Play Protect; tự tải bộ cài qua WinHTTP HTTPS, kiểm tra `SHA-256` và mở installer Inno Setup.

## Hệ quả
- **Ưu:** Bộ quyền Android sạch như `v1.0.0–v1.3.0`, giảm mạnh rủi ro cảnh báo Play Protect và thu hẹp bề mặt tấn công.
- **Đánh đổi:** Người dùng Android cần thêm 1 thao tác mở file APK vừa tải từ trình duyệt để cài đè.
- **Quy tắc duy trì:** Không thêm lại `REQUEST_INSTALL_PACKAGES` vào `apps/android/app/src/main/AndroidManifest.xml`.
