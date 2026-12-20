# THEME.md — Single Source of Truth cho giao diện website

Mọi thay đổi màu sắc, font chữ, tỷ lệ chữ, khoảng cách tái sử dụng, bo góc, đổ bóng hay chuyển động trên website **phải đi qua [`styles/tokens.css`](./styles/tokens.css)**.

## 1. Bảng màu thương hiệu

| Token | Giá trị | Mục đích |
| :--- | :--- | :--- |
| `--color-brand` | `#0D9488` | Màu nhấn chính (logo *Dot Matrix*, viền active, chấm trạng thái, điểm nhấn) |
| `--color-brand-strong` | `#0F766E` | Nền nút chính có **chữ trắng** (đạt **WCAG AA ≥ 5.4:1**) |
| `--color-brand-strong-hover` | `#115E59` | Trạng thái hover của nút chính |
| `--color-brand-soft` | `#E6F4F2` | Nền nhấn dịu trên giao diện sáng |
| `--color-brand-on-dark` | `#5EEAD4` | Liên kết / điểm nhấn độ tương phản cao trên nền `#14212B` |
| `--color-ink-surface` | `#14212B` | Bề mặt tối chủ đạo (khớp `logo-app-tile.svg` và đồng bộ sang `<meta name="theme-color">`) |
| `--color-ink-surface-raised` | `#1C2E3B` | Khối nổi nhẹ trên nền tối |
| `--color-update` | `#F59E0B` | **Chỉ dùng** cho chỉ báo phiên bản / cập nhật (không dùng trang trí tùy ý) |
| `--color-surface` / `--color-surface-muted` | `#FFFFFF` / `#F4F7F8` | Bề mặt sáng xen kẽ nhịp section |
| `--color-ink` / `--color-ink-muted` | `#14212B` / `#475966` | Chữ chính & phụ trên nền sáng (tương phản ≥ 6.75:1) |

## 2. Ranh giới Token vs Literal CSS hợp lệ

- **Bắt buộc dùng token trong `tokens.css`:**
  - Mọi giá trị màu (`#hex`, `rgb()`, `rgba()`, `hsl()`, `hsla()`, `oklch()`, `oklab()`, `color()`).
  - Mọi `box-shadow`, `font-family`, `font-size`, `border-radius`, `gap` (ngoài `0`), `transition` duration/easing (ngoài `none`).
  - Thẻ `<meta name="theme-color">` trong `index.html` dùng placeholder `__THEME_COLOR__`, được `build-site.mjs` trích tự động từ `--color-ink-surface` trong `tokens.css` (không nhập tay 2 nơi).
- **Literal CSS được phép ngoài `tokens.css`:**
  - Breakpoint trong `@media (...)` (CSS thuần chưa hỗ trợ custom property trong media query).
  - Kích thước hình học/tỷ lệ riêng của một section (vd: `max-inline-size: 16ch`, `19rem` cho khung điện thoại, `minmax(0, 1.65fr)`), `padding` vi chỉnh nội bộ của control, hoặc `1px` / `2px` hairline border.
  - Từ khóa cấu trúc (`transparent`, `currentColor`, `none`, `auto`, `0`, `100%`).

## 3. Typography & Accessibility

- **Font chính:** `Be Vietnam Pro` (`400`, `500`, `600`, `700`), **self-hosted WOFF2** tại `assets/fonts/` kèm `OFL.txt` (không gọi Google Fonts CDN).
- Fallback: `system-ui, -apple-system, "Segoe UI", sans-serif`.
- **Reduced motion:** `@media (prefers-reduced-motion: reduce)` bắt buộc tắt `scroll-behavior`, scroll reveal, `transition` và `transform` trên `.ts-button` (kể cả `:active`) và `.segmented button`.

## 4. Khi muốn đổi theme sau này

1. Chỉ sửa biến trong [`styles/tokens.css`](./styles/tokens.css).
2. Chạy `node website/tests/verify-site.mjs` (kiểm tra validator, allowlist, màu CSS & token `theme-color`).
3. Chạy `node website/build-site.mjs` để tạo `_site/`.
4. Kiểm tra trực quan tại `320px`, `768px`, `1440px` bằng `.agents/skills/design-taste-frontend/scripts/look.mjs`.
