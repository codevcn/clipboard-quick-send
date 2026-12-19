# Windows Clipboard PoC (Phase 0)

PoC C++20 + Win32 API + WIC dùng để kiểm chứng ngữ nghĩa đọc/ghi clipboard trên Windows 10/11.

## Yêu cầu build

- CMake >= 3.20
- Toolchain C++20 hỗ trợ Win32 SDK:
  - Baseline mục tiêu: **MSVC** (Visual Studio / Build Tools) + Windows SDK
  - Hỗ trợ song song trên môi trường không có MSVC: **MSYS2 UCRT64 (GCC/Clang)** + Ninja
- Không cần cài thư viện ngoài (chỉ link `user32`, `ole32`, `windowscodecs`, `uuid`, `gdi32`, `bcrypt`).

## Build & chạy test (MSYS2 UCRT64 + Ninja)

```powershell
.\scripts\run-windows-poc.ps1
```

Hoặc build thủ công:

```powershell
cmake -S apps/windows -B apps/windows/build -G Ninja
cmake --build apps/windows/build
.\apps\windows\build\clip_poc_tests.exe
.\apps\windows\build\clip_poc.exe inspect
.\apps\windows\build\clip_poc.exe --gui
```

## Các lệnh của `clip_poc.exe`

- `inspect` — Liệt kê tất cả clipboard format đang có và ánh xạ sang canonical logical item.
- `read-text` — Đọc `CF_UNICODETEXT` sang UTF-8 (in ra stdout + SHA-256).
- `write-text "<utf8>"` — Ghi chuỗi UTF-8 xuống `CF_UNICODETEXT`.
- `read-image <out.png>` — Đọc logical image (`PNG` / `CF_DIBV5` / `CF_DIB` / `JFIF`) và lưu ra file PNG/JPEG.
- `write-image <in.png>` — Đọc file PNG/JPEG/WebP, xác thực kích thước/WIC và ghi `PNG` + `CF_DIBV5` + `CF_DIB` lên clipboard.
- `--gui` — Mở cửa sổ Win32 tối thiểu để test thủ công Copy/Paste với Notepad, Paint, Chrome, Snipping Tool.
