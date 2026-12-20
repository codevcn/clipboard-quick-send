# Clipboard Quick Send — Windows Desktop

Ứng dụng desktop Windows 10/11 x64 viết bằng C++20 (Win32 GUI/Tray, Boost.Asio/Beast, OpenSSL 3.6.5, WIC, libwebp), đóng gói Inno Setup `onedir`.  
Phiên bản hiện hành: **`v1.5.2` (`1.5.2.0`)**.

## Build, test & đóng gói
Chạy từ thư mục gốc repo (Windows PowerShell 5.1):
```powershell
powershell -ExecutionPolicy Bypass -File scripts/fetch-windows-deps.ps1
# Thêm MSYS2 UCRT64 bin (và CMake/Ninja nếu chưa có) vào PATH trước khi build
$env:PATH = "C:\msys64\ucrt64\bin;$env:PATH"
cmake -S apps/windows -B apps/windows/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build apps/windows/build --parallel 2
.\apps\windows\build\clip_poc_tests.exe
.\apps\windows\build\clipqs_tests.exe
# Script tự dò MSYS2 từ PATH (hoặc truyền -MsysBin <path> / env CLIPQS_MSYS_BIN) và ISCC.exe
powershell -ExecutionPolicy Bypass -File scripts/package-windows-onedir.ps1
```

## Tài liệu liên quan
- Lưu ý quan trọng `MSYS2 GCC 15.2.0` (`PR libstdc++/127555`): [ADR-0002](../../docs/decisions/0002-win32-cleanup-over-std-filesystem.md)
- Giao diện & tính năng Windows: [../../docs/features/desktop-ux.md](../../docs/features/desktop-ux.md), [../../docs/features/auto-update.md](../../docs/features/auto-update.md)
- Quy trình & quy tắc cho AI agent: [../../AGENTS.md](../../AGENTS.md)
