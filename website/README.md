# Website — Clipboard Quick Send

Trang mặt tiền chính thức của dự án, viết bằng **HTML / CSS / JS thuần** (không framework, không bundler, không `node_modules`), triển khai trên **Cloudflare Pages** (`https://clipboard-quick-send.pages.dev/`).

## Cấu trúc

```text
website/
├── index.html          # Trang chính 8 section (đường dẫn tương đối ./...)
├── 404.html            # Trang 404 tĩnh (tắt SPA fallback trên Cloudflare Pages)
├── THEME.md            # Quy tắc sử dụng design tokens & hướng dẫn đổi theme
├── build-site.mjs      # Đóng gói allowlist tài sản vào _site/ (Node built-ins thuần)
├── deploy-cloudflare-pages.mjs  # Tự động kiểm thử, build, deploy & verify Cloudflare Pages
├── serve-site.mjs      # Server xem trước cục bộ (build + mở trình duyệt + phím w / q / Ctrl+C)
├── run-website.cmd     # Launcher Windows chạy nhanh serve-site.mjs
├── styles/
│   ├── tokens.css      # Single Source of Truth (màu, font, spacing, radius, motion)
│   ├── fonts.css       # @font-face tự host Be Vietnam Pro (SIL OFL 1.1)
│   ├── base.css        # Reset, typography cơ bản, accessibility, .reveal
│   ├── components.css  # Header, menu mobile, .ts-button, segmented tabs, checksum row
│   └── sections.css    # Bố cục riêng của 8 section
├── scripts/
│   ├── main.js         # Menu mobile, minh họa tương tác & chuyển ảnh chụp
│   ├── manifest.js     # Đọc + kiểm chứng ./update-manifest.json & nút sao chép SHA-256
│   ├── manifest-validator.js # Bộ kiểm chứng manifest dùng chung build-time & runtime
│   └── motion.js       # Scroll reveal tôn trọng prefers-reduced-motion
└── assets/fonts/       # Be Vietnam Pro WOFF2 (vietnamese + latin) + OFL.txt
```

Logo (`branding/logo.svg`, `branding/dist/logo-app-tile.svg`), 5 ảnh chụp màn hình (`evidence/screenshots/*.png`) và `update-manifest.json` được gom từ nguồn gốc trong repo khi chạy `build-site.mjs` (không nhân đôi trong Git).

## Xem trước cục bộ

Cách nhanh nhất trên Windows: nháy đúp [run-website.cmd](./run-website.cmd) (tự build `_site/`, mở trình duyệt cục bộ, in log chi tiết; nhấn **`w`** để mở lại trình duyệt, **`q`** hoặc **`Ctrl+C`** để tắt an toàn).

Hoặc chạy thủ công:

```powershell
node website/tests/verify-site.mjs
node website/serve-site.mjs
# Tùy chọn: node website/serve-site.mjs --port 8080 --no-build --no-open
```

## Triển khai Cloudflare Pages

Project Cloudflare Pages: **`clipboard-quick-send`** (`https://clipboard-quick-send.pages.dev/`), nhánh production: `main`.

- **Deploy tự động bằng script (khuyến nghị):**
  [deploy-cloudflare-pages.mjs](./deploy-cloudflare-pages.mjs) tự động chạy `verify-site.mjs`, build `_site/` theo allowlist, nạp credentials từ biến môi trường (`CLOUDFLARE_ACCOUNT_ID` + `CLOUDFLARE_API_TOKEN`, hoặc `CLOUDFLARE_CREDENTIALS_FILE`) / `--credentials-file` (che `<REDACTED>` trong log, **không** commit credential hoặc đường dẫn cá nhân vào repo), upload qua `npx --yes wrangler@4 pages deploy` (do `cf` CLI `1.2.0` báo `"Legacy Pages is not supported in cf"`), dọn `.wrangler/` tạm do script tạo, kiểm tra `cf pages deployments list` và kiểm chứng HTTP các route chính (`200` trên `/`, font, `update-manifest.json`; `404` đúng `404.html`):
  ```powershell
  # Chạy thử không upload:
  node website/deploy-cloudflare-pages.mjs --dry-run

  # Deploy production (khi đã có env vars hoặc truyền --credentials-file):
  node website/deploy-cloudflare-pages.mjs --credentials-file "<path-to-credentials>"
  ```
  Các cờ hỗ trợ khác: `--project-name`, `--branch`, `--production-url`, `--commit-dirty <true|false>`, `--skip-tests`, `--skip-verify`, `--keep-wrangler-cache`, `--help`.

- **Lệnh thủ công (tham khảo):**
  - Tạo project & kiểm tra deployment bằng `cf` CLI:
    ```powershell
    cf pages create --name clipboard-quick-send --production-branch main
    cf pages deployments list --project-name clipboard-quick-send
    ```
  - Đẩy thư mục `_site/` lên Cloudflare Pages (Direct Upload):
    ```powershell
    node website/build-site.mjs --print-inventory
    npx wrangler pages deploy _site --project-name clipboard-quick-send --branch main
    ```
- **CI tự động (`.github/workflows/deploy-cloudflare-pages.yml`):** Chạy `verify-site.mjs` và `build-site.mjs --print-inventory` trên mọi push liên quan; bước deploy lên Cloudflare Pages sẽ tự chạy khi repo được cấu hình hai GitHub Actions secrets `CLOUDFLARE_ACCOUNT_ID` và `CLOUDFLARE_API_TOKEN`.

## Chuyển sang tên miền riêng (Custom Domain)

1. Vào **Cloudflare Dashboard → Workers & Pages → `clipboard-quick-send` → Custom domains → Set up a custom domain**.
2. Nhập domain (vd: `clipqs.example.com`) và xác nhận DNS record do Cloudflare gợi ý (HTTPS tự cấp miễn phí).
3. Cập nhật `homepageUrl` của repo GitHub sang domain mới.
