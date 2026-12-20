# Protocol (`v1-draft`)

Thư mục chứa đặc tả giao thức điều khiển & truyền dữ liệu giữa Windows và Android qua một cổng TLS `48721`:

- [SPEC.md](./SPEC.md) — Đặc tả chính (`protocolVersion = 1`, `WSS /v1/ws` + `HTTPS` streaming `128 KiB`).
- `schemas/` — JSON Schema Draft 2020-12 cho các thông điệp giao thức.
- `test-vectors/vectors.json` — Bộ vector kiểm thử chuẩn dùng chung giữa Windows C++ và Android Kotlin.

Chi tiết tính năng cấp sản phẩm xem tại [../docs/features/pairing-and-transfer.md](../docs/features/pairing-and-transfer.md).
