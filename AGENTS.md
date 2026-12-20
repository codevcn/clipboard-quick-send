# AGENTS.md — Hướng dẫn cho AI Coding Agent

Tài liệu ngắn gọn này giúp AI coding agent nắm đúng kiến trúc, lệnh build/test và các ràng buộc không được phá vỡ khi làm việc trong repo **Clipboard Quick Send**.

- **Ngôn ngữ phản hồi với chủ repo:** Tiếng Việt (code, commit message Conventional Commits, identifier giữ tiếng Anh).
- **Trạng thái phát hành hiện tại:** Windows **`v1.5.2`** · Android **`v1.6.0`** (`versionCode = 9`) · Protocol **`v1-draft` (`protocolVersion = 1`)**.

## 1. Bản đồ thư mục

```text
apps/windows/       C++20 Win32 GUI/Tray, Boost.Asio/Beast, OpenSSL 3.6.5, WIC, libwebp
apps/android/       Kotlin app (minSdk 26, compileSdk/targetSdk 36, ViewBinding, OkHttp, ZXing)
  paste-target/     App phụ khác UID phục vụ kiểm thử cross-UID ContentProvider (C13)
protocol/           SPEC.md, JSON Schema Draft 2020-12, test-vectors/vectors.json
branding/           logo.svg (Single Source of Truth) + dist/ + scripts/sync-branding.py
installer/          Inno Setup script (onedir) + THIRD_PARTY_LICENSES.txt
scripts/            fetch-windows-deps.ps1, package-windows-onedir.ps1, sync-branding.py
docs/               Tài liệu sống: features/, decisions/ (ADR); phase0-* là lưu trữ lịch sử
evidence/           Snapshot kiểm chứng v1.0.0 Post-R5 + release-checksums.sha256 hiện hành
update-manifest.json  Nguồn kiểm tra cập nhật tự động (raw.githubusercontent.com)
```

Đọc thêm khi làm tính năng cụ thể:
- Backlog & định hướng: [docs/roadmap.md](./docs/roadmap.md) ([GitHub Issues](https://github.com/codevcn/clipboard-quick-send/issues))
- Tính năng hiện hành: [docs/features/](./docs/features/)
- Quyết định kiến trúc (ADR): [docs/decisions/](./docs/decisions/)
- Quyền riêng tư: [PRIVACY.md](./PRIVACY.md)
- Lịch sử phiên bản: [CHANGELOG.md](./CHANGELOG.md)
- Đặc tả giao thức: [protocol/SPEC.md](./protocol/SPEC.md)

## 2. Quy tắc bắt buộc ("Không bao giờ phạm")

1. **Windows — Cấm `std::filesystem::remove_all()` và `directory_iterator()`:**
   `MSYS2 GCC 15.2.0 libstdc++` có lỗi vòng lặp vô hạn (`PR libstdc++/127555`). Mọi tác vụ xóa/duyệt cây thư mục tạm phải dùng Win32 API có giới hạn (`FindFirstFileW` / `FindNextFileW` / `DeleteFileW` / `RemoveDirectoryW`, xem [ADR-0002](./docs/decisions/0002-win32-cleanup-over-std-filesystem.md)). Đồng thời **không giữ `TransferCoordinator::mutex_`** khi gọi callback hủy hoặc dọn file.
2. **Android — Không thêm quyền nhạy cảm:**
   Tuyệt đối không thêm lại `REQUEST_INSTALL_PACKAGES`, `SYSTEM_ALERT_WINDOW`, `ACCESSIBILITY`, `REQUEST_IGNORE_BATTERY_OPTIMIZATIONS`, `WAKE_LOCK`, `RECEIVE_BOOT_COMPLETED` hoặc `FileProvider .updates` ([ADR-0001](./docs/decisions/0001-android-updater-level-1.md)).
3. **Android — Một `TransferController` duy nhất & FGS `specialUse`:**
   Luôn lấy controller qua `AppRuntime.getController(context)`. Giữ `backgroundReceiveEnabled = false` mặc định; giữ `BackgroundReceiveService` với `exported="false"` và `foregroundServiceType="specialUse"` (`lan_clipboard_receiver`, [ADR-0003](./docs/decisions/0003-android-fgs-special-use.md)).
4. **Quyền riêng tư & bảo mật:**
   - Không thêm analytics/telemetry hay theo dõi clipboard nền.
   - Không nới lỏng TLS pinning, `allowBackup="false"`, `usesCleartextTraffic="false"`, hoặc `data_extraction_rules.xml`.
   - Không ghi nội dung clipboard văn bản lên thông báo màn hình khóa (`VISIBILITY_PRIVATE`).
5. **Secrets & signing:**
   Không bao giờ in, lưu vào repo hoặc commit keystore (`.jks`), `signing-pass.txt`, `local-signing.properties` hay token cá nhân. Khóa ký Android nằm ngoài repo tại `%USERPROFILE%\.clipqs-keys\`.
6. **Quy ước thương hiệu & màu sắc:**
   - Đổi logo chỉ sửa `branding/logo.svg` rồi chạy `python scripts/sync-branding.py`.
   - Màu nhấn chính: `#0D9488` (`cqs_teal`); chấm tròn thông báo cập nhật: `#F59E0B`.
7. **Môi trường shell Windows:**
   Terminal mặc định là **Windows PowerShell 5.1** — **không dùng `&&` / `||`**, không giả định công cụ POSIX (`grep`, `head`, `tail`, `rm -rf`). Khi dùng `gh release create --notes`, ưu tiên `--notes-file` UTF-8 và single-quoted here-string `@'...'@` để tránh lỗi backtick/encoding.

## 3. Lệnh build, test & đóng gói

### Windows (`MSYS2 UCRT64`, `CMake`, `Ninja`, `Inno Setup 6`)
```powershell
$env:PATH = "D:\Programs-ver-Later\msys64\ucrt64\bin;D:\Programs-ver-Later\Android\cmake\3.22.1\bin;$env:PATH"
cmake -S apps/windows -B apps/windows/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build apps/windows/build --parallel 2
.\apps\windows\build\clip_poc_tests.exe
.\apps\windows\build\clipqs_tests.exe
powershell -ExecutionPolicy Bypass -File scripts/package-windows-onedir.ps1
```
- File version Windows khai báo tại `apps/windows/assets/app_version.h` và `installer/ClipboardQuickSend.iss`.
- Sau khi sửa khởi động/dọn temp, luôn chạy Clean-PATH smoke test và kiểm tra thoát sạch (exit code `0`).

### Android (`Gradle 8.13`, `OpenJDK 21`, `build-tools 35.0.0`)
```powershell
cd apps\android
.\gradlew.bat :app:testDebugUnitTest :app:assembleRelease :app:lintVitalRelease --console=plain
```
- Phiên bản Android: `versionCode` và `versionName` trong `apps/android/app/build.gradle.kts`.
- Nếu Gradle xuất `app-release-unsigned.apk`, thực hiện `zipalign -f -p 4` rồi ký `apksigner` (v2/v3) với `%USERPROFILE%\.clipqs-keys\clipqs-release.jks`.
- Kiểm tra quyền sau khi build bằng `aapt2 dump badging` (đảm bảo không lọt quyền nhạy cảm).
- Lỗi quen thuộc với test `MockWebServer` trên Windows host: dùng `"http://127.0.0.1:${server.port}/..."` thay vì `server.url()` nếu hostname phân giải sai.

## 4. Quy trình phát hành & đồng bộ tài liệu

1. Cập nhật code + tăng version đúng nền tảng thay đổi (Windows và Android được phép lệch version — [ADR-0004](./docs/decisions/0004-split-platform-versioning-and-manifest.md)).
2. Cập nhật tài liệu liên quan (`CHANGELOG.md`, `docs/features/*.md`, `PRIVACY.md` nếu đổi quyền/mạng/lưu trữ, `evidence/release-checksums.sha256`).
3. Commit + push `main`, gắn tag (`windows-vX.Y.Z` hoặc `android-vX.Y.Z` cho bản đơn nền tảng; giữ nguyên các tag cũ `v1.0.0`–`v1.6.0`), tạo GitHub Release và upload binary + `release-checksums.sha256`.
4. Cập nhật **chỉ phần nền tảng vừa phát hành** trong [update-manifest.json](./update-manifest.json) (đúng `sha256`, `sizeBytes`, `downloadUrl`) và 2 nút tải trực tiếp trong [README.md](./README.md), push `main`, xác minh `RAW HTTP 200` và `HEAD HTTP 200` của asset.
5. Nếu có sửa đổi kiến trúc quan trọng, thêm ADR mới vào `docs/decisions/` (không xóa ADR cũ; đánh dấu `Superseded` khi thay thế).

## 5. Giới hạn môi trường kiểm chứng cục bộ

Khi báo cáo kết quả, luôn ghi trung thực những gì **chưa** kiểm chứng được trên máy dev hiện tại:
- Chưa build thử Windows bằng `MSVC cl.exe` (chỉ build `MSYS2 g++ 15.2.0`).
- Thiết bị Android cắm trực tiếp để test là `SM-A505F` (API 30) — chưa test trực tiếp quyền `POST_NOTIFICATIONS` (API 33+), `specialUse` trên API 36 và tối ưu pin ColorOS trên OPPO A60.
- Chưa test installer trên VM Windows 10 22H2 / Windows 11 sạch tách biệt.
