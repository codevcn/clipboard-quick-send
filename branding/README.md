# Branding & Logo — Clipboard Quick Send

## Single Source of Truth

- `branding/logo.svg`: File nguồn duy nhất (Single Source of Truth, `256×256` viewBox, concept **08 — Dot Matrix**, pure flat `<circle>` elements, không `<text>` / raster / blur filter). Toàn bộ biến thể nhỏ (`16–32 px` System Tray, app tile small) được dẫn xuất tự động theo tham số hình học từ `branding/logo.svg` bởi `scripts/sync-branding.py`.

## Bảng màu thương hiệu

| Tên màu | HEX | Vai trò |
|---|---|---|
| Deep Slate | `#14212B` | Khung clipboard, nét chính |
| Signal Teal | `#0D9488` | Mũi tên launch, màu nhấn chính UI |
| Mint Highlight | `#2DD4BF` | Mũi tên trên nền tối (Dark Tray) |
| Ice Surface | `#F8FAFC` | Nền tile icon (Android adaptive background & Windows app tile) |

## Cách thay logo mới sau này

1. Chỉ cần thay thế duy nhất file `branding/logo.svg` (giữ `viewBox="0 0 256 256"`, dùng `<path>` / `<circle>` / `<rect>` / `<polygon>` thuần phẳng, tránh `<text>`, `<filter>`, `<image>`).
2. Chạy một lệnh duy nhất từ thư mục gốc repo:

```powershell
python .\scripts\sync-branding.py
```

Script tự động sinh/cập nhật toàn bộ asset cho cả 3 đích:
- **Android (`apps/android/app/src/main/res/`):** VectorDrawable adaptive icon (`ic_launcher_foreground.xml`, `ic_launcher_monochrome.xml`, `ic_brand_logo.xml`, `ic_launcher_background.xml`) và mipmap WebP (`48..192 px`).
- **Windows App & System Tray (`apps/windows/assets/`):** `app.ico` (đa kích thước `16..256 px`), `tray-light.ico`, `tray-dark.ico`.
- **Inno Setup Installer (`apps/windows/assets/`):** `installer-wizard.bmp` (`164×314`) và `installer-small.bmp` (`55×58`).
3. Build lại Android và Windows để đóng gói bộ icon mới.
