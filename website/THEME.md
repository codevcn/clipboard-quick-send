# THEME.md — Single Source of Truth cho giao diện website

Hướng thiết kế hiện hành (**`WEB-002`**): **Taste Skill 2.6 `dispatch` (`--seed 3164953276`)** + ý tưởng thị giác **Dot Matrix Transfer** (mẩu nội dung trượt giữa hai thiết bị trên bề mặt giấy lưới chấm tiết chế).

Mọi thay đổi màu sắc, font chữ, tỷ lệ chữ, khoảng cách tái sử dụng, bo góc, đổ bóng hay chuyển động trên website **phải đi qua [`styles/tokens.css`](./styles/tokens.css)**.

## 1. Bảng màu thương hiệu

| Token | Giá trị | Mục đích |
| :--- | :--- | :--- |
| `--color-brand` | `#0D9488` | Màu nhấn chính (logo *Dot Matrix*, viền mẩu gửi, đường kẻ bước) |
| `--color-brand-strong` | `#0F766E` | Nền nút chính có **chữ trắng** (đạt **WCAG AA ≥ 5.47:1**) |
| `--color-brand-strong-hover` | `#115E59` | Trạng thái hover của nút chính |
| `--color-brand-soft` | `#E6F4F2` | Nền dịu khi đã chọn tab hoặc khi mẩu tin đã tới máy nhận |
| `--color-brand-on-dark` | `#5EEAD4` | Điểm nhấn độ tương phản cao trên nền `#14212B` |
| `--color-ink-surface` | `#14212B` | Bề mặt tối chủ đạo (khớp `logo-app-tile.svg` và đồng bộ sang `<meta name="theme-color">`) |
| `--color-surface` / `--color-surface-muted` / `--color-surface-paper` | `#FFFFFF` / `#F4F7F8` / `#F7F9FA` | Bề mặt sáng xen kẽ nhịp section và vùng giấy chấm *Dot Matrix* |
| `--color-header-glass` / `--color-header-glass-border` | `rgba(255,255,255,0.86)` / `rgba(20,33,43,0.11)` | Nền kính mờ bán trong suốt và viền mảnh khép kín của header viên thuốc nổi |
| `--color-ink` / `--color-ink-muted` | `#14212B` / `#475966` | Chữ chính & phụ trên nền sáng (tương phản ≥ 6.75:1) |
| `--color-update` | `#F59E0B` | **Chỉ dùng** cho chỉ báo bản cập nhật khi thực sự cần (không dùng làm cảnh báo hay trang trí) |

## 2. Ranh giới Token vs Literal CSS hợp lệ

- **Bắt buộc dùng token trong `tokens.css`:**
  - Mọi giá trị màu (`#hex`, `rgb()`, `rgba()`, `hsl()`, `hsla()`, `oklch()`, `oklab()`, `color()`).
  - Mọi `box-shadow`, `font-family`, `font-size`, `border-radius`, `gap` (ngoài `0`), `transition` duration/easing (ngoài `none`).
  - Họa tiết lưới chấm `--bg-dot-grid` chỉ khai báo trong `tokens.css` và chỉ dùng tại Hero stage + khung demo.
  - Thẻ `<meta name="theme-color">` trong `index.html` dùng placeholder `__THEME_COLOR__`, được `build-site.mjs` trích tự động từ `--color-ink-surface` trong `tokens.css`.
- **Literal CSS được phép ngoài `tokens.css`:**
  - Breakpoint trong `@media (...)` (CSS thuần chưa hỗ trợ custom property trong media query).
  - Kích thước hình học/tỷ lệ riêng của một section (vd: `max-inline-size: 18ch`, `aspect-ratio: 4 / 3`, `19rem` cho khung điện thoại, `minmax(0, 8fr)`), `padding` vi chỉnh nội bộ của control, hoặc `1px` / `2px` hairline border.
  - Từ khóa cấu trúc (`transparent`, `currentColor`, `none`, `auto`, `0`, `100%`).

## 3. Quy tắc ngôn ngữ & chống AI-slop

- Mặt tiền viết cho **người dùng phổ thông** bằng tiếng Việt đời thường: không đặt pill thông báo kỹ thuật (`update-manifest.json`), không xếp hai card trắng đổ bóng giống hệt nhau, không đưa mã `SHA-256` cuộn ngang hay ghi chú `std::filesystem`/`Win32 API` trước nút tải.
- Toàn bộ thông tin xác minh (`SHA-256`, số byte chính xác, `versionCode`, release notes gốc, lệnh kiểm tra, ghép nối thủ công 64-hex `certSha256`/`SAN`, chi tiết bảo mật) đặt gọn trong `<details>`.
- **Dung lượng thân thiện** hiển thị theo hệ SI thập phân tính trực tiếp từ `sizeBytes` (`Khoảng 6,6 MB` cho `6.602.339 bytes`, `Khoảng 2,4 MB` cho `2.387.929 bytes`).

## 4. Typography & Reduced Motion

- **Font chính:** `Be Vietnam Pro` (`400`, `500`, `600`, `700`), **self-hosted WOFF2** tại `assets/fonts/` kèm `OFL.txt`.
- **Font tên thương hiệu (`--font-brand`):** `Bricolage Grotesque` (variable `200–800`, Latin), **self-hosted WOFF2** tại `assets/fonts/bricolage-grotesque-latin.woff2` kèm `BRICOLAGE-GROTESQUE-OFL.txt`, dùng cho chữ `"Clipboard Quick Send"` trên header với `font-size` đồng nhất kích thước logo (`--brand-size` / `--brand-size-sm`).
- **Reduced motion:** `@media (prefers-reduced-motion: reduce)` đặt ở cuối `base.css`, `components.css` và `sections.css`, tắt `scroll-behavior`, scroll reveal, `transition` (kể cả biến hình header pill), `transform` trên `.ts-button` / `.nav-list a[data-ts-keep]` (kể cả `:active`), `.hero-slip-link` và hoạt ảnh trượt của demo.
