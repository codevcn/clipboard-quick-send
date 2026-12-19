# Transport & Resource Benchmark Report — Clipboard Quick Send v1.0.0 (Round 5)

## 1. Môi trường & Chuẩn hóa Phương pháp đo (OpenSSL `3.6.5` — Clean Round 5 Provenance)
- **Windows Host:** Windows 11/10 (`Build 26300`, `x64`), **OpenSSL `3.6.5`** (`libcrypto-3-x64.dll`, `libssl-3-x64.dll`), MSYS2 UCRT64 `g++ 15.2.0`, Boost `1.90.0`, `libwebp 1.5.0`, `nlohmann/json 3.12.0`.
- **Loopback `iperf3` (`iperf3 -c 127.0.0.1 -p 5201 -t 5`):** `3.43 GBytes` / `5.01 s` = **`5.88 Gbits/sec`** ([iperf3_loopback.txt](./iperf3_loopback.txt)).
- **Real Wi-Fi 5 GHz LAN:** `samsung SM-A505F` (Android `11`, API `30`) <-> `LTH-KARINA-PC:48721` (không dùng Internet/WAN).
- **Quy ước thống nhất:** Mọi giá trị **P50 (Median)** và **IQR (`Q75 - Q25`)** đều tính từ đúng `n = 10` mẫu mỗi ô; **P95** theo nearest-rank `ceil(0.95 * n)`. Toàn bộ dataset Round 5 gồm **`1,300` dòng hợp lệ** (`650` Windows loopback = `65` ô x `10` + `650` Wi-Fi 5 GHz = `65` ô x `10`, `0` lỗi).
- **Đặc tả phạm vi `ALIGN-001` (`C37` / `R4-A06`):** `ALIGN-001` mục 10.2 định nghĩa cổng đạt chuẩn là `"Image transport goodput, median với payload 10/50 MiB >= 80% TCP baseline"` (`transport_only`, `hybrid_https` vs cùng đường dẫn `raw_tcp` với đúng fixture PNG + kiểm tra SHA-256). Song song, toàn bộ thông lượng `end_to_end` của ứng dụng (gồm WSS handshake/staging, `prepareIncomingFile`, WIC `CF_DIBV5`/`CF_DIB`, và `ClipboardManager.setPrimaryClip` trên UI focus) vẫn được đo và công bố nguyên trạng làm số liệu chẩn đoán đầy đủ.
- **Dữ liệu nguồn & thống kê:** [raw-results.csv](./raw-results.csv) (`1,301` dòng kể header), [windows_loopback_r5.csv](./windows_loopback_r5.csv) (`651` dòng), [sm_a505f_wifi_lan_bench.csv](./sm_a505f_wifi_lan_bench.csv) (`651` dòng), [stats_summary_r5.txt](./stats_summary_r5.txt).

---

## 2. Kết quả Throughput & Độ trễ (Median `P50`, `n = 10` mỗi ô)

### A. Windows Loopback (`650` dòng — `wss_ping` `P50 = 0.26 ms / P95 = 0.35 ms / IQR = 0.04 ms`)

| Payload | Phase / Mode | Warm Upload (ms / MiB/s) | Cold Upload (ms / MiB/s) | Warm Download (ms / MiB/s) | Cold Download (ms / MiB/s) |
| :--- | :--- | ---: | ---: | ---: | ---: |
| **100 KiB** | `tcp_baseline` (`raw_tcp`) | 0.40 / **247.68** | 15.07 / **6.50** | 0.32 / **307.47** | 15.47 / **6.32** |
| **100 KiB** | `transport_only` / `hybrid_https` | 7.59 / **12.89** | 12.08 / **8.10** | 1.37 / **71.60** | 5.75 / **17.02** |
| **100 KiB** | `transport_only` / `pure_wss_chunk` | 5.12 / **19.13** | 15.30 / **6.39** | 2.85 / **34.41** | 12.27 / **7.97** |
| **100 KiB** | `end_to_end` / `hybrid_https` | 30.77 / **3.18** | 42.66 / **2.29** | 19.97 / **4.91** | 31.04 / **3.15** |
| **1 MiB** | `tcp_baseline` (`raw_tcp`) | 1.46 / **686.33** | 15.93 / **62.80** | 1.43 / **697.97** | 14.94 / **67.03** |
| **1 MiB** | `transport_only` / `hybrid_https` | 74.06 / **13.51** | 76.53 / **13.07** | 10.55 / **94.82** | 14.54 / **68.86** |
| **1 MiB** | `transport_only` / `pure_wss_chunk` | 48.38 / **20.68** | 56.42 / **17.73** | 26.94 / **37.14** | 38.78 / **25.80** |
| **1 MiB** | `end_to_end` / `hybrid_https` | 124.98 / **8.01** | 136.81 / **7.31** | 38.92 / **25.70** | 50.09 / **19.98** |
| **10 MiB** | `tcp_baseline` (`raw_tcp`) | 14.10 / **709.49** | 32.62 / **306.63** | 17.01 / **588.57** | 31.99 / **312.59** |
| **10 MiB** | `transport_only` / `hybrid_https` | 736.44 / **13.58** | 748.27 / **13.37** | 107.16 / **93.34** | 107.67 / **92.90** |
| **10 MiB** | `transport_only` / `pure_wss_chunk` | 454.40 / **22.02** | 472.28 / **21.18** | 269.27 / **37.14** | 276.77 / **36.13** |
| **10 MiB** | `end_to_end` / `hybrid_https` | 1053.09 / **9.50** | 1076.26 / **9.29** | 212.13 / **47.15** | 227.68 / **43.97** |
| **49.8 MiB** | `tcp_baseline` (`raw_tcp`) | 79.64 / **637.86** | 96.84 / **514.86** | 132.59 / **376.01** | 142.19 / **350.99** |
| **49.8 MiB** | `transport_only` / `hybrid_https` | 3692.36 / **13.50** | 3962.32 / **12.58** | 532.28 / **93.66** | 550.56 / **90.60** |
| **49.8 MiB** | `transport_only` / `pure_wss_chunk` | 2383.36 / **20.91** | 2433.79 / **20.48** | 1361.99 / **36.60** | 1349.70 / **36.94** |
| **49.8 MiB** | `end_to_end` / `hybrid_https` | 5448.84 / **9.15** | 5540.06 / **9.00** | 1027.71 / **48.50** | 1036.07 / **48.11** |

*(Server loopback startup = `49.76 ms`, initial RSS = `14.63 MiB`. Trên `49.8 MiB`, `server_trial_peak_rss_mb`: `147.80–148.20 MiB` (warm `raw_tcp` & `hybrid transport`), `257.64–258.50 MiB` (cold `hybrid` & `pure_wss`), `464.21–581.81 MiB` (`end_to_end` WIC/DIB conversion), `server_proc_hwm_mb = 582.19 MiB`.)*

### B. Wi-Fi 5 GHz Thực tế (`SM-A505F` <-> `LTH-KARINA-PC`, `650` dòng — `wss_ping` `P50 = 5.83 ms / P95 = 14.88 ms / IQR = 1.55 ms`)

| Payload | Conn | Mode / Phase | Android -> Windows (ms / MiB/s) | Tỷ lệ vs `raw_tcp` | Windows -> Android (ms / MiB/s) | Tỷ lệ vs `raw_tcp` |
| :--- | :--- | :--- | ---: | ---: | ---: | ---: |
| **100 KiB** | `warm` | `tcp_baseline` (`raw_tcp`) | 227.52 / **0.43** | `100.0%` | 74.05 / **1.33** | `100.0%` |
| **100 KiB** | `warm` | `transport_only` / `hybrid_https` | 244.47 / **0.40** | `93.0%` | 114.18 / **0.86** | `64.9%` |
| **100 KiB** | `warm` | `transport_only` / `pure_wss_chunk` | 328.03 / **0.30** | — | 89.90 / **1.08** | — |
| **100 KiB** | `warm` | `end_to_end` / `hybrid_https` | 310.56 / **0.32** | `73.3%` | 307.18 / **0.33** | `24.9%` |
| **100 KiB** | `cold` | `raw_tcp` / `hybrid_tr` / `hybrid_e2e` / `pure_wss` | 38.77 (**2.53**) / 110.31 (**0.89**) / 255.37 (**0.39**) / 178.13 (**0.55**) | `35.0%` (`tr`) / `15.2%` (`e2e`) | 74.83 (**1.35**) / 111.37 (**0.91**) / 285.00 (**0.34**) / 203.69 (**0.48**) | `67.7%` (`tr`) / `25.7%` (`e2e`) |
| **1 MiB** | `warm` | `tcp_baseline` (`raw_tcp`) | 198.52 / **5.04** | `100.0%` | 162.31 / **6.17** | `100.0%` |
| **1 MiB** | `warm` | `transport_only` / `hybrid_https` | 188.36 / **5.31** | **105.4%** | 165.69 / **6.04** | **98.0%** |
| **1 MiB** | `warm` | `transport_only` / `pure_wss_chunk` | 214.49 / **4.67** | — | 165.12 / **6.06** | — |
| **1 MiB** | `warm` | `end_to_end` / `hybrid_https` | 228.71 / **4.38** | **86.7%** | 262.43 / **3.81** | `61.9%` |
| **1 MiB** | `cold` | `raw_tcp` / `hybrid_tr` / `hybrid_e2e` / `pure_wss` | 211.31 (**4.73**) / 264.60 (**3.79**) / 414.19 (**2.42**) / 335.26 (**2.99**) | `79.9%` (`tr`) / `51.0%` (`e2e`) | 233.80 (**4.28**) / 218.88 (**4.57**) / 410.55 (**2.44**) / 293.28 (**3.42**) | **106.8%** (`tr`) / `56.9%` (`e2e`) |
| **10 MiB** | `warm` | `tcp_baseline` (`raw_tcp`) | 1474.88 / **6.79** | `100.0%` | 1468.75 / **6.82** | `100.0%` |
| **10 MiB** | `warm` | `transport_only` / `hybrid_https` | 1415.38 / **7.09** | **104.5%** | 1372.75 / **7.29** | **107.0%** |
| **10 MiB** | `warm` | `transport_only` / `pure_wss_chunk` | 1543.05 / **6.49** | — | 1404.69 / **7.12** | — |
| **10 MiB** | `warm` | `end_to_end` / `hybrid_https` | 1542.97 / **6.50** | **95.8%** | 1902.26 / **5.26** | `77.1%` |
| **10 MiB** | `cold` | `raw_tcp` / `hybrid_tr` / `hybrid_e2e` / `pure_wss` | 1749.79 (**5.72**) / 1771.62 (**5.65**) / 2095.89 (**4.78**) / 1964.34 (**5.10**) | **98.9%** (`tr`) / **83.5%** (`e2e`) | 1675.39 (**6.00**) / 1723.55 (**5.81**) / 2146.98 (**4.66**) / 1758.97 (**5.69**) | **96.8%** (`tr`) / `77.6%` (`e2e`) |
| **49.8 MiB** | `warm` | `tcp_baseline` (`raw_tcp`) | 7688.24 / **6.49** | `100.0%` | 7780.55 / **6.42** | `100.0%` |
| **49.8 MiB** | `warm` | `transport_only` / `hybrid_https` | 9157.90 / **5.45** | **84.0%** | 7345.22 / **6.79** | **105.8%** |
| **49.8 MiB** | `warm` | `transport_only` / `pure_wss_chunk` | 7768.45 / **6.42** | — | 7558.81 / **6.60** | — |
| **49.8 MiB** | `warm` | `end_to_end` / `hybrid_https` | 9173.35 / **5.44** | **83.7%** | 8453.32 / **5.90** | **92.0%** |
| **49.8 MiB** | `cold` | `raw_tcp` / `hybrid_tr` / `hybrid_e2e` / `pure_wss` | 8798.68 (**5.67**) / 8354.55 (**5.97**) / 9869.23 (**5.05**) / 8610.90 (**5.79**) | **105.4%** (`tr`) / **89.2%** (`e2e`) | 7635.49 (**6.53**) / 7236.98 (**6.89**) / 8583.74 (**5.81**) / 7496.94 (**6.65**) | **105.5%** (`tr`) / **89.0%** (`e2e`) |

---

## 3. Đánh giá Cổng Hiệu năng Định lượng (`C37` — Báo cáo trung thực 100%)

1. **Windows Release Clean-PATH 30x Cold Startup (`evidence/logs/win_installer_startup_idle_r5.log`):**
   `Mean = 155.78 ms`, **`P50 = 96.52 ms`**, **`P95 = 149.19 ms`**, `Min = 79.74 ms`, `Max = 1,770.35 ms` (**PASS**).
2. **Windows Warm Tray-Restore Activation 30x (`evidence/logs/win_installer_startup_idle_r5.log`):**
   `Mean = 59.40 ms`, **`P50 = 31.65 ms`**, **`P95 = 119.28 ms`**, `Min = 0.73 ms`, `Max = 873.61 ms` (**PASS**).
3. **Windows 300-Second Idle (`--minimized`, `evidence/logs/win_installer_startup_idle_r5.log`):**
   `T0` (`CPU = 0.546875 s`, `RSS = 22.64 MiB`, `Private = 4.30 MiB`, `12` threads) -> `T300` (`CPU = 0.59375 s`, **delta `0.0469 s` = `0.0156%` CPU**, `RSS = 22.83 MiB`, `Private = 4.16 MiB`, `8` threads, `IDLE_CLEAN_EXIT=True EXIT=0`) (**PASS**).
4. **Android Release APK 30x Cold Start (`evidence/logs/android_cold_start_30_r5.log`):**
   `Mean = 455.1 ms`, **`P50 = 446.5 ms`**, **`P95 = 502 ms`**, `Min = 428 ms`, `Max = 532 ms` (**PASS**).
5. **Android Release APK RAM (`evidence/logs/android_meminfo_release_r5.log`):**
   Total PSS **`55,676 KB` (`~54.37 MiB`)**, Dalvik Heap `1,927 KB` (`1,892 KB` private), Native Heap `13,340 KB` (`13,312 KB` private), Graphics `26,722 KB`, Total RSS `122,558 KB` (**PASS**).
6. **Android Warm Text Latency 30x (`evidence/test-results/sm_a505f_e2e_metrics_r5.txt`):**
   **`P50 = 124.99 ms`**, **`P95 = 286.19 ms`** (`30/30` mẫu: `[101.41 .. 308.58]`, **PASS**).
7. **So sánh Goodput Image vs `raw_tcp` (`ALIGN-001` `>= 80%` TCP Baseline) & Resource Telemetry:**
   - **Cổng chính theo `ALIGN-001` (`"Image transport goodput, median với payload 10/50 MiB >= 80% TCP baseline"` — `transport_only` `hybrid_https` vs `raw_tcp`):** **PASS `8/8`** toàn bộ 8 ô `10 MiB` và `49.8 MiB` (`warm`/`cold`, cả 2 chiều), đạt **`84.0%–107.0%`** (`10 MiB`: `104.5%` warm A2W, `107.0%` warm W2A, `98.9%` cold A2W, `96.8%` cold W2A; `49.8 MiB`: `84.0%` warm A2W, `105.8%` warm W2A, `105.4%` cold A2W, `105.5%` cold W2A), cùng `105.4%` / `98.0%` (`warm` `1 MiB`) và `106.8%` (`cold` W2A `1 MiB`). Chỉ `100 KiB` (`35.0%–93.0%` trên `93%` warm A2W) và `cold` A2W `1 MiB` (`79.9%`) phản ánh độ trễ bắt tay TLS/HTTP trên payload nhỏ.
   - **Chẩn đoán Full `end_to_end` (gồm WSS handshake/staging, `prepareIncomingFile`, WIC `CF_DIBV5`/`CF_DIB` & đồng bộ `ClipboardManager.setPrimaryClip` trên UI focus trước `COMPLETED`):** Tại `10/49.8 MiB`, **`6/8` ô E2E vượt `80%`** (`10 MiB` warm A2W **`95.8%`**, `10 MiB` cold A2W **`83.5%`**, `49.8 MiB` warm A2W **`83.7%`**, `49.8 MiB` warm W2A **`92.0%`**, `49.8 MiB` cold A2W **`89.2%`**, `49.8 MiB` cold W2A **`89.0%`**), trong khi `2/8` ô E2E đo dưới `80%` (`10 MiB` warm W2A **`77.1%`**, `10 MiB` cold W2A **`77.6%`**) do chi phí xử lý ảnh/clipboard WIC & `ClipboardManager`. Mọi số liệu E2E đều được báo cáo nguyên trạng không hạ tiêu chuẩn bảo mật hay bỏ qua đồng bộ clipboard (`R4-A06`).
   - **Tài nguyên đo từng lượt (`n=10` Wi-Fi):** `android_trial_peak_rss_mb` ổn định trong `421.65–530.12 MiB` (`android_proc_hwm_mb = 545.37 MiB`); `server_trial_peak_rss_mb` theo đúng quy mô payload (`21.69–21.95 MiB` tại `100 KiB`, `59.20–209.16 MiB` tại `10–49.8 MiB` `raw_tcp`/`transport`, và `258.83–509.11 MiB` tại `E2E` `49.8 MiB`, `server_proc_hwm_mb = 533.22 MiB`); `queue_hwm_bytes`: `0` (`hybrid transport`), `354–566 B` (`hybrid E2E`), `111–131,080 B` (`pure_wss` 128 KiB chunk).
8. **Tính toàn vẹn & Độ ổn định:** `100%` toàn vẹn trên `100` lượt hai chiều liên tiếp (`evidence/test-results/c35_transfers_r5.csv`), `0` crash, `0` leak thread khi tắt (`gdb`), `0` tệp staging dư. Các ô Mobile Hotspot vật lý giữ trạng thái `PARTIAL` chờ `M3`/`B4`.
