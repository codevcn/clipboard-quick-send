# Clipboard Quick Send — Wire Protocol Specification (v1)

> **Status:** `v1-draft` (Round 5 role-aware FSM, async writer-flush delivery sync, independent write-stall watchdog, off-main bounded `ContentResolver` snapshot staging, unified idempotent resource ownership, pre-build source provenance, OpenSSL `3.6.5`, and standardized `n=10` loopback + Wi-Fi 5 GHz benchmarks; kept at `v1-draft` pending physical Mobile Hotspot verification and manual consumer-app checklist items in `evidence/manual-verification-checklist.md`)  
> **Source of Truth:** Cả Windows (`C++20`) và Android (`Kotlin/JVM`) phải tuân thủ chính xác tài liệu này, JSON schema tại [schemas/envelope.schema.json](./schemas/envelope.schema.json) và test vectors tại [test-vectors/vectors.json](./test-vectors/vectors.json).

---

## 1. Tổng quan Transport & Ports

- **Kiến trúc:** Windows chạy embedded single-process server; Android là foreground-only client.
- **Một cổng TLS duy nhất (Single-Port TLS):** Mặc định TCP port `48721` (nếu bận khi cấu hình auto có thể chọn cổng rảnh, advertise qua DNS-SD).
  - **WSS (`GET /v1/ws` HTTP Upgrade):** Kênh điều khiển hai chiều (`device.*`, `transfer.offer`, `transfer.accept`, `transfer.text`, `transfer.progress`, `transfer.status`, `transfer.cancel`, `error`, `ping`/`pong`).
  - **HTTPS (`/v1/...`):**
    - `GET /v1/health` — Kiểm tra server readiness (chỉ trả `protocolVersion`, `serverId`, `serverName`; không trả bí mật hoặc danh sách thiết bị đã ghép nối).
    - `POST /v1/pair/complete` — Hoàn tất ghép nối bằng `pairingToken` dùng một lần (bắt buộc qua TLS pinned từ QR).
    - `PUT /v1/transfers/{transferId}/items/{itemId}` — Android upload binary payload (ảnh hoặc UTF-8 text > `32 KiB`).
    - `GET /v1/transfers/{transferId}/items/{itemId}` — Android download binary payload từ Windows.
    - `DELETE /v1/transfers/{transferId}` — Hủy và dọn dữ liệu tạm của transfer trên server (cần session/device auth).
- **Bảo mật vận chuyển bắt buộc:**
  - TLS 1.3 ưu tiên; TLS 1.2 là mức tối thiểu cho phép.
  - Cấm tuyệt đối plain HTTP, plain WebSocket (`ws://`), trust-all `X509TrustManager`, hoặc bypass hostname verification.
  - Khi handshake TLS, Android xác thực đồng thời:
    1. Server certificate SHA-256 fingerprint (`certSha256`) và/hoặc SPKI SHA-256 (`spkiSha256`) khớp với bản đã pin khi pairing.
    2. Certificate SAN DNS khớp với `serverHost` ổn định (`clipqs-<shortServerId>.local`) thông qua custom DNS resolver ánh xạ tới IP LAN đã discover/QR/nhập tay.

---

## 2. Discovery & QR Payload

### 2.1. mDNS / DNS-SD
- **Service type:** `_clipqs._tcp.local.`
- **Instance name:** `<serverName> (<shortId>)`
- **TXT keys (không chứa bí mật dài hạn hay token):**
  - `v=1` (`protocolVersion`)
  - `id=<serverId>`
  - `host=<serverHost>` (ví dụ `clipqs-a1b2c3d4.local`)
  - `fp=<certSha256Prefix16>` (chỉ để gợi ý nhận diện UI; xác thực thực sự luôn kiểm tra full 256-bit pin khi TLS handshake!)

### 2.2. QR Pairing Payload (JSON v1)
QR chỉ được tạo khi người dùng chủ động mở màn hình Pairing trên Windows:

```json
{
  "v": 1,
  "service": "clipqs",
  "serverId": "uuid-v4",
  "serverName": "DESKTOP-WORK",
  "serverHost": "clipqs-a1b2c3d4.local",
  "endpoints": ["192.168.1.25"],
  "port": 48721,
  "certSha256": "<64-hex-lowercase>",
  "spkiSha256": "<base64-sha256>",
  "pairingToken": "<base64url-256bit>",
  "expiresAtMs": 1766078400000
}
```

- `pairingToken`: 32 byte ngẫu nhiên từ CSPRNG (`BCryptGenRandom` / `RAND_bytes`), mã hóa Base64url không padding (`43` ký tự), **dùng một lần**, TTL **300 giây (5 phút)**, vô hiệu hóa ngay sau khi sử dụng thành công, bị từ chối hoặc khi đóng cửa sổ Pairing.
- QR **không** chứa private key của server hoặc `deviceSecret` dài hạn.

---

## 3. Pairing & Session Authentication

### 3.1. `POST /v1/pair/complete`
Android gửi sau khi verify TLS pin khớp `certSha256` & `spkiSha256`:

Request:
```json
{
  "protocolVersion": 1,
  "pairingToken": "<base64url-256bit>",
  "clientDeviceId": "uuid-v4",
  "clientName": "Samsung SM-A505F"
}
```

Windows kiểm tra constant-time `pairingToken` còn hiệu lực, hiển thị thông tin thiết bị xin ghép nối cho người dùng xác nhận (hoặc xác nhận trong modal Pairing đang mở), sinh `deviceSecret` 256-bit CSPRNG riêng cho `clientDeviceId`, lưu `deviceSecret` (được bảo vệ bằng Windows DPAPI `CurrentUser`, không lưu plaintext) + metadata, rồi trả:

Response (`200 OK`):
```json
{
  "protocolVersion": 1,
  "serverId": "uuid-v4",
  "serverName": "DESKTOP-WORK",
  "serverHost": "clipqs-a1b2c3d4.local",
  "deviceSecret": "<base64url-256bit>"
}
```

Android lưu `{ serverId, serverName, serverHost, port, lastKnownIps, certSha256, spkiSha256, clientDeviceId, deviceSecret }` bằng **Android Keystore AES-256-GCM**.

### 3.2. WSS Authentication (`device.hello` → `device.challenge` → `device.auth` → `device.ready`)

1. **`device.hello` (Android → Windows):**
   ```json
   {
     "protocolVersion": 1,
     "type": "device.hello",
     "messageId": "msg-uuid",
     "seq": 1,
     "deviceId": "client-uuid",
     "deviceName": "Samsung SM-A505F",
     "minSupportedVersion": 1,
     "maxSupportedVersion": 1,
     "clientNonce": "<base64url-16bytes>"
   }
   ```
2. **`device.challenge` (Windows → Android):**
   - Windows kiểm tra `deviceId` nằm trong danh sách Trusted Devices chưa bị revoke và kiểm tra `protocolVersion` giao nhau (`1`). Nếu sai phiên bản trả `ERR_UNSUPPORTED_VERSION`; nếu chưa pair / đã revoke trả `ERR_UNAUTHORIZED` rồi đóng socket.
   ```json
   {
     "protocolVersion": 1,
     "type": "device.challenge",
     "messageId": "msg-uuid",
     "seq": 1,
     "sessionId": "session-uuid",
     "serverId": "server-uuid",
     "serverNonce": "<base64url-24bytes>",
     "negotiatedVersion": 1
   }
   ```
3. **`device.auth` (Android → Windows):**
   - Chuỗi chuẩn (ASCII/UTF-8, phân tách bằng `|`):
     `transcript = "clipqs-v1-auth|" + sessionId + "|" + serverNonce + "|" + clientNonce + "|" + deviceId + "|" + serverId`
   - `authProof = Base64Url(HMAC-SHA256(key = rawBytes(deviceSecret), data = utf8(transcript)))`
   - Lưu ý: Windows lưu `deviceSecret` được bảo vệ bằng DPAPI để tính lại HMAC phía server (không lưu plaintext trên đĩa, chỉ giải mã vào bộ nhớ phiên bảo vệ khi verify).
   ```json
   {
     "protocolVersion": 1,
     "type": "device.auth",
     "messageId": "msg-uuid",
     "seq": 2,
     "sessionId": "session-uuid",
     "authProof": "<base64url-32bytes>"
   }
   ```
4. **`device.ready` (Windows → Android):**
   ```json
   {
     "protocolVersion": 1,
     "type": "device.ready",
     "messageId": "msg-uuid",
     "seq": 2,
     "sessionId": "session-uuid",
     "serverId": "server-uuid",
     "serverName": "DESKTOP-WORK",
     "limits": {
       "maxControlMessageBytes": 65536,
       "inlineTextThresholdBytes": 32768,
       "maxTextUtf8Bytes": 8388608,
       "maxImageEncodedBytes": 52428800,
       "maxImageWidth": 16384,
       "maxImageHeight": 16384,
       "maxImagePixels": 64000000,
       "maxItemsPerTransfer": 8,
       "maxAggregatePayloadBytes": 104857600,
       "maxConcurrentTransfers": 1
     }
   }
   ```

---

## 4. Resource Limits & Validation Rules

| Tham số | Giá trị khóa | Áp dụng |
|---|---|---|
| `maxControlMessageBytes` | `65536` (`64 KiB`) | Giới hạn tối đa mỗi WSS control JSON frame |
| `inlineTextThresholdBytes` | `32768` (`32 KiB`) | Text `<= 32 KiB` (chỉ khi `items.size == 1`) gửi qua WSS `transfer.text`; lớn hơn đi qua HTTPS binary stream |
| `maxTextUtf8Bytes` | `8388608` (`8 MiB`) | Giới hạn tối đa mỗi text item |
| `maxImageEncodedBytes` | `52428800` (`50 MiB`) | Giới hạn tối đa mỗi image item trên wire |
| `maxImageWidth` / `Height` | `16384` px | Kiểm tra header trước khi cấp phát pixel buffer |
| `maxImagePixels` | `64000000` (`64 MP`) | Chống decompression bomb |
| `maxItemsPerTransfer` | `8` | Số item tối đa trong một `transfer.offer` |
| `maxAggregatePayloadBytes` | `104857600` (`100 MiB`) | Tổng kích thước tất cả items trong 1 transfer |
| `maxConcurrentTransfers` | `1` | Chỉ cho phép 1 transfer đang chạy tại một thời điểm |
| `streamingChunkBytes` | `131072` (`128 KiB`) | Buffer streaming cố định cho HTTPS/file I/O |
| `transferExpirySeconds` | `120` s | Thời hạn tối đa của một transfer token / phiên transfer |

- **MIME được phép:**
  - `TEXT`: `text/plain` (`textEncoding = "utf-8"`).
  - `IMAGE`: `image/png`, `image/jpeg`, `image/webp` (ảnh tĩnh; không hỗ trợ SVG, animated GIF/WebP động chỉ lấy frame đầu hoặc báo rõ, không Base64).

---

## 5. Transfer Envelope, State Machine & HTTPS Authorization

### 5.1. Common WSS Message Envelope
Mọi control message qua WSS đều phải hợp lệ theo envelope:
- `protocolVersion` (int `1`)
- `type` (string)
- `messageId` (string UUID, chống duplicate trong session)
- `seq` (int64 đơn điệu tăng `> lastPeerSeq` theo từng hướng gửi để chống replay trong phiên)

### 5.2. Transfer Lifecycle States
```text
IDLE → OFFERED → ACCEPTED → TRANSFERRING → VERIFYING → RECEIVED
  ├── (1 item, auto-apply) ──────────────────────────→ APPLYING → COMPLETED
  └── (>1 item hoặc confirm setting) → AWAITING_SELECTION → APPLYING → COMPLETED

Nhánh kết thúc lỗi / hủy: REJECTED | CANCELLED | EXPIRED | FAILED | INTEGRITY_FAILED
```
- **Quy tắc bất biến (`C5`, Role-Aware FSM):**
  - Receiver tuyệt đối không gửi `state: "COMPLETED"` khi chưa verify `sizeBytes` + `sha256` + `imageBounds` và gọi `SetClipboardData` / `setPrimaryClip` thành công.
  - Peer đóng vai trò **Sender** không bao giờ được phát các trạng thái thuộc quyền **Receiver** (`RECEIVED`, `AWAITING_SELECTION`, `APPLYING`, `COMPLETED`); nếu sender gửi `COMPLETED` (hoặc trạng thái receiver khác) trong lúc transfer chiều nhận đang chạy hoặc đang chờ `AWAITING_SELECTION`, receiver phải từ chối (`ERR_MALFORMED_MESSAGE`), hủy cleanup temp/pending state và không đánh dấu `COMPLETED` hay ghi clipboard.
  - **Đồng bộ delivery với asynchronous WSS writer (`C5`/`C22`):** Payload inline text qua WSS chỉ được xem là đã gửi (`allBytesSent` / `allItemsDelivered`) sau khi worker socket thực sự hoàn tất `write` + `flush`, không phải khi vừa đẩy vào outbound queue.
- **Phân biệt `RECEIVED` vs `COMPLETED`:** Khi Windows nhận đủ nhiều item (`> 1`) hoặc bật xác nhận thủ công, Windows gửi `transfer.status(state="AWAITING_SELECTION")` trước để Android biết dữ liệu đã tới máy tính nhưng chưa đưa vào Windows clipboard cho đến khi user chọn xong.
- **Android `ContentResolver` Snapshot Contract (`C12`/`C31`):**
  - Tại thời điểm user bấm Send (Main thread, non-blocking, **không gọi `ContentResolver` I/O trên Main thread**), app chỉ đọc `ClipData.Item` để cố định bản sao bất biến trong bộ nhớ đối với **text** (`String` UTF-8) và nắm giữ **`Uri` + MIME hints** cho ảnh.
  - Việc resolve `getType`/`getStreamTypes`, mở `AssetFileDescriptor`/`InputStream` (gắn `Closeable` vào `TransferContext` để hủy ngay nếu Cancel/Disconnect/Timeout) và stream-copy + SHA-256 + kiểm tra header/bounds vào tệp staging nội bộ chạy trong worker I/O giới hạn thời gian (`30s`) trước khi phát `transfer.offer`.
  - **Giới hạn bất biến đối với `ContentProvider` ngoài:** Vì Android `ContentProvider` bên thứ ba có thể thay đổi dữ liệu trong cửa sổ giữa `Send tap -> EOF của staging read`, một open file descriptor không tự bảo đảm immutability trước *same-length in-place overwrite* hoặc *unknown-length (`-1`) stream*. Contract của hệ thống là **pre-offer immutable byte/SHA-256 freeze**: ngay sau khi giai đoạn off-main staging kết thúc trước `transfer.offer`, mọi byte, kích thước và SHA-256 dùng để phát offer/upload/verify là bất biến hoàn toàn; mọi stream sai lệch kích thước khai báo (`declaredLength >= 0`), hỏng cấu trúc ảnh, hoặc vượt ngưỡng `50 MiB`/`100 MiB` sẽ bị từ chối sạch trước khi phát offer.

### 5.3. `transfer.offer` & `transfer.accept`
`transfer.offer`:
```json
{
  "protocolVersion": 1,
  "type": "transfer.offer",
  "messageId": "msg-uuid",
  "seq": 3,
  "transferId": "tr-uuid",
  "senderDeviceId": "device-uuid",
  "direction": "android_to_windows",
  "createdAtMs": 1766078400000,
  "items": [
    {
      "itemId": "item-1",
      "order": 0,
      "kind": "image",
      "mimeType": "image/png",
      "sizeBytes": 2457600,
      "sha256": "<64-hex-lowercase>",
      "payloadTransport": "https"
    }
  ]
}
```
*(Nếu `direction == "windows_to_android"` và có ít nhất 1 item dùng `"https"`, Windows bắt buộc đính kèm `"transferToken"` + `"expiresAtMs"` vào `transfer.offer` — và có thể đính kèm cho mọi `windows_to_android` offer; với `"android_to_windows"`, Windows gửi `"transferToken"` + `"expiresAtMs"` trong `transfer.accept`.)*

`transfer.accept` (Receiver → Sender):
```json
{
  "protocolVersion": 1,
  "type": "transfer.accept",
  "messageId": "msg-uuid",
  "seq": 3,
  "transferId": "tr-uuid",
  "transferToken": "<base64url-32bytes>",
  "expiresAtMs": 1766078520000
}
```
- **HTTPS Route Authorization (`C20`):**
  Mọi `PUT` / `GET` `/v1/transfers/{transferId}/items/{itemId}` bắt buộc gửi header:
  - `Authorization: Bearer <transferToken>`
  - `X-ClipQS-Device-Id: <clientDeviceId>`
  Server kiểm tra trên từng request:
  1. `clientDeviceId` khớp với `authenticatedDeviceId` của phiên WSS đang sở hữu transfer và chưa bị revoke.
  2. `transferToken` khớp constant-time, chưa hết hạn (`now <= expiresAtMs`), chưa bị hủy (`CANCELLED`).
  3. `transferId` và `itemId` thuộc đúng transfer đó và chưa hoàn tất/consume trước đó.
  4. HTTP Method khớp đúng `direction` (`PUT` chỉ cho `android_to_windows`, `GET` chỉ cho `windows_to_android`).
  5. Với `PUT`, kiểm tra `Content-Length` == `item.sizeBytes` (từ chối streaming chunk không khớp hoặc vượt `sizeBytes`), kiểm tra header ảnh (`PNG`/`JPEG`/`WebP`) + pixel bounds + `SHA-256` trước khi trả `200 OK`.

### 5.4. `transfer.text`, `transfer.progress`, `transfer.status`, `transfer.cancel`, `error`, `ping` / `pong`
- `transfer.text`: `{ protocolVersion, type: "transfer.text", messageId, seq, transferId, itemId, text }`
- `transfer.progress`: `{ protocolVersion, type: "transfer.progress", messageId, seq, transferId, completedItems, totalItems, bytesTransferred, totalBytes }` (`0 <= completedItems <= totalItems <= 8`, `totalItems >= 1`, `0 <= bytesTransferred <= totalBytes <= 104857600`, `totalBytes >= 1`)
- `transfer.status`: `{ protocolVersion, type: "transfer.status", messageId, seq, transferId, state, appliedItemId?, errorCode?, errorMessage? }`
- `transfer.cancel`: `{ protocolVersion, type: "transfer.cancel", messageId, seq, transferId, reason? }`
- `error`: `{ protocolVersion, type: "error", messageId, seq, errorCode, errorMessage, transferId? }`
- `ping` / `pong`: `{ protocolVersion, type: "ping"|"pong", messageId, seq, timestampMs }`

- **Quy tắc chung về định danh, đơn hàng, phạm vi số nguyên & ranh giới schema vs codec:**
  - Mọi wire identifier (`messageId`, `deviceId`, `sessionId`, `serverId`, `transferId`, `itemId`) bắt buộc khớp regex `^[A-Za-z0-9_-]{1,128}$` (`itemId` tối đa `64` ký tự); tuyệt đối không chứa `.` (`..`), `/`, `\`, `:` hoặc ký tự đặc biệt khác.
  - **Phạm vi số nguyên & cú pháp JSON nghiêm ngặt:** Mọi trường số nguyên 32-bit (`protocolVersion`, `minSupportedVersion`, `maxSupportedVersion`, `negotiatedVersion`, `order`, `completedItems`, `totalItems`) phải nằm trong `[0..2147483647]` (từng trường theo min riêng `>= 0` hoặc `>= 1`); các trường số nguyên 64-bit (`seq`, `createdAtMs`, `expiresAtMs`, `timestampMs`, `sizeBytes`, `bytesTransferred`, `totalBytes`) phải nằm trong `[min..9223372036854775807]`. Codec cả hai đầu bắt buộc từ chối duplicate JSON keys (lớp lexical/parsing trước khi đưa vào DOM) và numeric conversion overflow trước khi ép kiểu `int32`/`int64`.
  - **Schema validation vs Semantic codec validation:** `envelope.schema.json` kiểm tra cấu trúc JSON, enum, regex, phạm vi từng trường và bắt buộc theo message/direction (`windows_to_android` + `"https"` bắt buộc `transferToken` + `expiresAtMs`; `transfer.progress` bắt buộc `transferId`, `completedItems`, `totalItems`, `bytesTransferred`, `totalBytes`); codec bổ sung semantic checks cross-field (`totalItems <= maxItemsPerTransfer`, `completedItems <= totalItems`, `bytesTransferred <= totalBytes`, `order` duy nhất liên tục `0..items.length-1`, tổng `sizeBytes <= 100 MiB`, `wss_inline` chỉ cho 1 text item `<= 32 KiB` & frame JSON `<= 64 KiB`, `seq` tăng đơn điệu, chống trùng `messageId` & duplicate JSON keys).
  - `items[]` phải có từ `1..8` phần tử, `order` duy nhất và liên tục `0..items.length-1`, `sizeBytes >= 1` (`text` có `textEncoding: "utf-8"` bắt buộc khi khai báo), và ngưỡng `wss_inline` chỉ áp dụng khi `items.length == 1`, `kind == "text"`, `sizeBytes <= 32768`, và kích thước envelope JSON sau escape không vượt `64 KiB` (`65536` bytes).
  - Manual pairing (`C17`): Bắt buộc xác thực đầy đủ **64 ký tự hex `certSha256`** + `serverHost` SAN trước khi gửi `pairingToken`; không chấp nhận prefix rút gọn 16 hex để tạo initial trust.

---

## 6. Error Codes

| Code | Mô tả |
|---|---|
| `ERR_UNSUPPORTED_VERSION` | Không tương thích `protocolVersion` |
| `ERR_UNAUTHORIZED` | Thiết bị chưa ghép nối, đã bị revoke, hoặc HMAC auth sai |
| `ERR_PAIRING_INVALID` | `pairingToken` sai hoặc không có phiên pairing đang mở |
| `ERR_PAIRING_EXPIRED` | `pairingToken` quá 300s (5 phút) hoặc đã dùng |
| `ERR_TOKEN_INVALID` | `transferToken` sai, hết hạn, sai device/transfer/item/method |
| `ERR_CONCURRENT_TRANSFER` | Đang có 1 transfer khác chạy (`maxConcurrentTransfers = 1`) |
| `ERR_PAYLOAD_TOO_LARGE` | Vượt giới hạn byte/items/control frame |
| `ERR_UNSUPPORTED_MIME` | MIME không thuộc `text/plain`, `image/png`, `image/jpeg`, `image/webp` |
| `ERR_IMAGE_BOUNDS_EXCEEDED` | Width/height > `16384` hoặc pixels > `64,000,000` |
| `ERR_HASH_MISMATCH` | SHA-256 thực nhận không khớp `item.sha256` |
| `ERR_SIZE_MISMATCH` | Số byte thực nhận không khớp `item.sizeBytes` |
| `ERR_MALFORMED_MESSAGE` | JSON lỗi, thiếu trường bắt buộc, hoặc UTF-8 không hợp lệ |
| `ERR_REPLAY_DETECTED` | Trùng `messageId` hoặc `seq` không tăng đơn điệu |
| `ERR_CLIPBOARD_EMPTY` | Clipboard nguồn trống |
| `ERR_CLIPBOARD_LOCKED` | Clipboard đích bị process khác khóa quá thời gian retry |
| `ERR_CLIPBOARD_WRITE_FAILED` | Ghi clipboard đích thất bại |
| `ERR_CANCELLED` | Người dùng hoặc lifecycle app đã hủy transfer |
| `ERR_EXPIRED` | Quá hạn transfer (`120s`) |
| `ERR_INTERNAL` | Lỗi nội bộ không mong muốn |
