---
name: deploy-cloudflare-pages
description: >-
  Deploys the Clipboard Quick Send static website (_site/) to Cloudflare Pages
  using website/deploy-cloudflare-pages.mjs. Use when the user asks to deploy,
  publish, redeploy, dry-run, or verify a Cloudflare Pages deployment for the
  website (including Vietnamese requests like "deploy website lên Cloudflare Pages").
---

# Deploy Website lên Cloudflare Pages

Luôn dùng script tự động [deploy-cloudflare-pages.mjs](../../../website/deploy-cloudflare-pages.mjs) (Node.js built-ins thuần) thay vì gọi lẻ từng lệnh `cf` hoặc `wrangler`.

## Lý do bắt buộc dùng script này

- `cf` CLI `1.2.0` không hỗ trợ upload Legacy Pages (`"Legacy Pages is not supported in cf"`). Script tự dùng `npx --yes wrangler@4 pages deploy` để giữ nguyên project Pages `clipboard-quick-send` (không migrate sang Workers/`cf deploy`).
- Tự chạy `website/tests/verify-site.mjs`, rebuild `_site/` qua allowlist của `website/build-site.mjs`, nạp credentials tạm thời (tự che `<REDACTED>` trong log), tự dọn `.wrangler/` nếu script tạo mới, và kiểm chứng deployment sau upload.

## Quy trình thực thi

1. **Xác nhận nguồn credentials (không đọc/in nội dung file secrets):**
   - Nếu user cung cấp đường dẫn file credentials (`KEY=VALUE` hoặc `KEY: VALUE` chứa `CLOUDFLARE_ACCOUNT_ID` và `CLOUDFLARE_API_TOKEN`), truyền qua `--credentials-file "<path>"`.
   - Hoặc dùng biến môi trường sẵn có `CLOUDFLARE_CREDENTIALS_FILE`, hoặc cặp `CLOUDFLARE_ACCOUNT_ID` + `CLOUDFLARE_API_TOKEN`.
   - Tuyệt đối không in, echo, lưu vào repo hoặc hardcode đường dẫn/giá trị credentials.

2. **Chạy `--dry-run` trước khi deploy (khi thay đổi lớn hoặc lần đầu chạy trên máy mới):**
   ```powershell
   node website/deploy-cloudflare-pages.mjs --dry-run
   # Hoặc kiểm tra cả việc nạp file credentials (giá trị vẫn bị che):
   node website/deploy-cloudflare-pages.mjs --dry-run --credentials-file "<path-to-credentials>"
   ```

3. **Deploy production (`clipboard-quick-send`, nhánh `main`):**
   ```powershell
   node website/deploy-cloudflare-pages.mjs --credentials-file "<path-to-credentials>"
   ```
   Nếu đã có env vars `CLOUDFLARE_ACCOUNT_ID` và `CLOUDFLARE_API_TOKEN` (hoặc `CLOUDFLARE_CREDENTIALS_FILE`), bỏ cờ `--credentials-file`.

4. **Deploy nhánh preview (nếu được yêu cầu):**
   ```powershell
   node website/deploy-cloudflare-pages.mjs --branch "<preview-branch>" --credentials-file "<path-to-credentials>"
   ```
   Khi `--branch` khác `main`, script tự kiểm tra HTTP trên deployment URL của nhánh đó thay vì đánh vào URL production (trừ khi truyền `--production-url`).

5. **Kiểm chứng & báo cáo kết quả:**
   - Script tự kiểm tra `cf pages deployments list` (nếu `cf` có trên máy) và `GET` kiểm tra `200` trên `/` (`index.html`), font `bricolage-grotesque-latin.woff2`, `update-manifest.json`, và `404` khớp kích thước `404.html`.
   - Báo lại cho user: Production URL, Deployment URL, kết quả các bước kiểm chứng, trạng thái `git` (có file chưa commit hay không) và không tiết lộ credentials.
   - Nêu rõ nếu dùng `--skip-tests` hoặc `--skip-verify` (chỉ dùng khi user yêu cầu rõ hoặc debug cục bộ).

## Tham số script

- `--project-name <name>`: mặc định `clipboard-quick-send`
- `--branch <branch>`: mặc định `main`
- `--credentials-file <path>`: file chứa `CLOUDFLARE_ACCOUNT_ID` / `CLOUDFLARE_API_TOKEN`
- `--production-url <url>`: mặc định `https://clipboard-quick-send.pages.dev` (chỉ nhận `https://`)
- `--commit-dirty <true|false>`: ghi đè tự phát hiện từ `git status --porcelain`
- `--dry-run`: chạy test + build + kiểm tra cấu hình/credentials, không upload
- `--skip-tests`: bỏ qua `website/tests/verify-site.mjs`
- `--skip-verify`: bỏ qua bước kiểm tra `cf` và HTTP sau deploy
- `--keep-wrangler-cache`: giữ lại thư mục `.wrangler/` do script tạo
- `-h, --help`: xem hướng dẫn đầy đủ
