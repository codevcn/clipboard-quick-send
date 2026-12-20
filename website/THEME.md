# THEME.md — Single Source of Truth cho giao diện website

Mọi thay đổi màu sắc, font chữ, kích thước, khoảng cách, bo góc hay chuyển động trên website **phải đi qua [`styles/tokens.css`](./styles/tokens.css)** — không hardcode lặp lại giá trị rời rạc trong `base.css`, `components.css`, `sections.css` hay `index.html`.

## 1. Bảng màu thương hiệu

| Token | Giá trị | Mục đích |
| :--- | :--- | :--- |
| `--color-brand` | `#0D9488` | Màu nhấn chính (logo *Dot Matrix*, viền active, chấm trạng thái, highlight trên nền tối) |
| `--color-brand-strong` | `#0F766E` | Nền nút chính có **chữ trắng** (đạt tương phản **WCAG AA ≥ 5.4:1**) |
| `--color-brand-strong-hover` | `#115E59` | Trạng thái hover của nút chính |
| `--color-brand-soft` | `#E6F4F2` | Nền nhấn dịu trên giao diện sáng |
| `--color-ink-surface` | `#14212B` | Bề mặt tối chủ đạo (khớp ô nền của `logo-app-tile.svg`, Hero phụ / dải quy trình / nút phụ) |
| `--color-ink-surface-raised` | `#1C2E3B` | Khối nổi nhẹ trên nền tối |
| `--color-update` | `#F59E0B` | **Chỉ dùng** cho chỉ báo phiên bản / cập nhật (không dùng trang trí tùy ý) |
| `--color-surface` | `#FFFFFF` | Bề mặt sáng chính |
| `--color-surface-muted` | `#F4F7F8` | Bề mặt sáng phụ xen kẽ nhịp section |
| `--color-ink` | `#14212B` | Chữ tiêu đề & nội dung chính trên nền sáng |
| `--color-ink-muted` | `#475966` | Chữ phụ (đảm bảo tương phản ≥ 4.5:1 trên `#FFFFFF` và `#F4F7F8`) |
| `--color-border` | `#D7E1E6` | Đường kẻ mảnh phân tách vùng |

## 2. Typography

- **Font chính:** `Be Vietnam Pro` (`400`, `500`, `600`, `700`), **self-hosted WOFF2** tại `assets/fonts/` kèm `OFL.txt`.
  - Hỗ trợ trọn bộ glyph tiếng Việt (`vietnamese` + `latin`), không phụ thuộc Google Fonts CDN lúc runtime (đúng triết lý *No Tracking*).
- Fallback: `system-ui, -apple-system, "Segoe UI", sans-serif`.
- Tỷ lệ chữ dùng `clamp()` trong `tokens.css` (`--text-hero`, `--text-h2`, `--text-h3`, `--text-lead`, `--text-body`, `--text-small`).

## 3. Breakpoints & Layout

- Container tối đa: `--container-max: 1120px` (lề co giãn `--space-gutter`).
- Breakpoints quy ước:
  - Mobile nhỏ: `320px` – `760px` (menu gập gọn, 1 cột, CTA kéo rộng dễ chạm)
  - Tablet: `761px` – `1024px`
  - Desktop: `≥ 1025px` (hiển thị chuẩn tại `1440px`)

## 4. Quy tắc thiết kế

- Ưu tiên **1 thông điệp rõ mỗi section**; xen kẽ nhịp nền sáng (`#FFFFFF` / `#F4F7F8`) và tối (`#14212B`).
- Không dùng gradient tím/neon, không glow trang trí, không số thứ tự giả `01/02`, không thẻ bộ ba rập khuôn.
- Mọi ảnh thật giữ nguyên tỷ lệ (`object-fit: contain`), có `width`/`height` khớp pixel gốc để tránh giật bố cục.
- Mọi chuyển động tôn trọng `@media (prefers-reduced-motion: reduce)`.
- Mọi tài nguyên dùng đường dẫn tương đối `./...` để chuyển sang custom domain không phải sửa code.

## 5. Khi muốn đổi theme sau này

1. Chỉ sửa biến trong [`styles/tokens.css`](./styles/tokens.css) (hoặc thêm bộ override dưới `[data-theme="..."]`).
2. Chạy `node website/build-site.mjs` để tạo `_site/`.
3. Kiểm tra lại độ tương phản và chụp màn hình ở `320px`, `768px`, `1440px` bằng `taste-skill` (`look.mjs`).
