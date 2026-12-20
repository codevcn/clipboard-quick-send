# Website — Clipboard Quick Send

Trang mặt tiền chính thức của dự án, viết bằng **HTML / CSS / JS thuần** (không framework, không bundler, không `node_modules`), triển khai qua **GitHub Pages** (`https://codevcn.github.io/clipboard-quick-send/`).

## Cấu trúc

```text
website/
├── index.html          # Trang chính 8 section (đường dẫn tương đối ./...)
├── THEME.md            # Quy tắc sử dụng design tokens & hướng dẫn đổi theme
├── build-site.mjs      # Đóng gói allowlist tài sản vào _site/ (Node built-ins thuần)
├── styles/
│   ├── tokens.css      # Single Source of Truth (màu, font, spacing, radius, motion)
│   ├── fonts.css       # @font-face tự host Be Vietnam Pro (SIL OFL 1.1)
│   ├── base.css        # Reset, typography cơ bản, accessibility, .reveal
│   ├── components.css  # Header, menu mobile, .ts-button, segmented tabs, checksum row
│   └── sections.css    # Bố cục riêng của 8 section
├── scripts/
│   ├── main.js         # Menu mobile, minh họa tương tác & chuyển ảnh chụp
│   ├── manifest.js     # Đọc + kiểm chứng ./update-manifest.json & nút sao chép SHA-256
│   └── motion.js       # Scroll reveal tôn trọng prefers-reduced-motion
└── assets/fonts/       # Be Vietnam Pro WOFF2 (vietnamese + latin) + OFL.txt
```

Logo (`branding/logo.svg`, `branding/dist/logo-app-tile.svg`), 5 ảnh chụp màn hình (`evidence/screenshots/*.png`) và `update-manifest.json` được gom từ nguồn gốc trong repo khi chạy `build-site.mjs` (không nhân đôi trong Git).

## Xem trước cục bộ

```powershell
node website/build-site.mjs
python -m http.server 8080 -d _site
# Mở http://127.0.0.1:8080/
```

## Chuyển sang tên miền riêng (Custom Domain) sau này

Vì toàn bộ đường dẫn đều dùng `./...` (không gắn cứng `/clipboard-quick-send/`), khi có domain riêng bạn chỉ cần:
1. Trỏ DNS (`CNAME` cho subdomain `www` hoặc 4 bản ghi `A` của GitHub Pages cho apex domain).
2. Vào **GitHub Repo → Settings → Pages → Custom domain**, nhập domain và bật **Enforce HTTPS**.
3. Tạo tệp `website/CNAME` chứa tên domain (vd: `clipqs.example.com`) để `build-site.mjs` tự đóng gói vào `_site/CNAME` ở các lần deploy sau.
4. Cập nhật `homepageUrl` của repo GitHub sang domain mới.
