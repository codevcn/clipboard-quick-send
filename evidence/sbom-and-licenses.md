# Clipboard Quick Send v1.0.0 — SBOM, Licenses & Vulnerability Audit (Round 5)

## 1. Windows Native C++ Dependencies
Packaged inside `apps/windows/dist/onedir/` with verbatim notices in `installer/THIRD_PARTY_LICENSES.txt` and `apps/windows/dist/onedir/licenses/`:

| Component | Version | Linkage / Scope | License |
| :--- | :--- | :--- | :--- |
| **OpenSSL** (`libcrypto-3-x64.dll`, `libssl-3-x64.dll`) | **3.6.5** (`3.6.5-1`) | Shared DLL (TLS 1.3/1.2, AES-GCM, HMAC-SHA256, EC P-256, CSPRNG) | Apache-2.0 |
| **Boost** (`Asio`, `Beast`) | 1.90.0 | Static / Header-only (`BOOST_INCLUDE_LIBRARIES=beast;asio`) compiled into `ClipboardQuickSend.exe` | Boost Software License 1.0 |
| **libwebp** (`webpdecoder`) | 1.5.0 | Static library compiled into `ClipboardQuickSend.exe` | BSD-3-Clause |
| **nlohmann/json** | 3.12.0 | Header-only compiled into `ClipboardQuickSend.exe` | MIT |
| **Project Nayuki QR-Code-generator** | `1.8.0` vendored (`apps/windows/third_party/qrcodegen/`) | Static library (`qrcodegen-LICENSE.txt`); SHA-256: `qrcodegen.hpp`=`675b7c...`, `qrcodegen.cpp`=`8948b5...` | MIT |
| **MSYS2 UCRT64 Runtime** (`libstdc++-6.dll`, `libgcc_s_seh-1.dll`, `libwinpthread-1.dll`) | `gcc-libs 15.2.0-13` / `winpthreads 14.0.0.r1.gbd663f0e1-1` | Shared runtime DLLs bundled in `onedir` | GPL-3.0-or-later with GCC-exception-3.1; winpthreads MIT/BSD |
| **Win32 System APIs** (`ADVAPI32`, `bcrypt`, `COMCTL32`, `CRYPT32`, `DNSAPI`, `dwmapi`, `GDI32`, `IPHLPAPI`, `KERNEL32`, `MSWSOCK`, `ole32`, `SHELL32`, `USER32`, `WS2_32`, `api-ms-win-crt-*`) | Windows OS DLLs | System dynamic links (verified via `evidence/logs/objdump_dlls_r5.log` & `windows_binary_inspection_r5.log`) | Windows OS System Components |

## 2. Android Application Dependencies
Full resolved `releaseRuntimeClasspath` tree (**78** Maven coordinates) recorded in `evidence/logs/android_release_deps_r5.txt` and audited in `evidence/security/dependency_vuln_audit_r5.json`. Direct application dependencies (`apps/android/app/build.gradle.kts`):

| Coordinate | Version | Scope | License |
| :--- | :--- | :--- | :--- |
| `androidx.core:core-ktx` (`core`) | 1.18.0 | Android Jetpack core / Clipboard / NsdManager APIs | Apache-2.0 |
| `androidx.appcompat:appcompat` | 1.7.0 | UI compatibility widgets | Apache-2.0 |
| `androidx.activity:activity-ktx` | 1.13.0 | Activity Result / edge-to-edge helpers | Apache-2.0 |
| `androidx.constraintlayout:constraintlayout` | 2.2.1 | End-user XML UI layout | Apache-2.0 |
| `com.google.android.material:material` | 1.12.0 | Material Components & TextInputLayout (`X` clear button) | Apache-2.0 |
| `com.squareup.okhttp3:okhttp` (+ `com.squareup.okio:okio`) | 4.12.0 / 3.6.0 | TLS 1.3/1.2+ WSS + streaming HTTPS client with `CertificatePinner` | Apache-2.0 |
| `org.jetbrains.kotlinx:kotlinx-coroutines-android` | 1.10.2 | Non-blocking I/O coroutine dispatching | Apache-2.0 |
| `com.journeyapps:zxing-android-embedded` (+ `com.google.zxing:core`) | 4.3.0 / 3.4.1 | Offline QR barcode camera scanner | Apache-2.0 |
| `org.jetbrains.kotlin:kotlin-stdlib` | 2.3.20 | Kotlin standard runtime | Apache-2.0 |

*(Toolchain: Gradle `8.13`, Android Gradle Plugin `8.13.0`, OpenJDK `21.0.10+7-LTS`; test-only dependencies `junit:4.13.2`, `org.json:20250107`, `okhttp3:mockwebserver:4.12.0`, `okhttp3:okhttp-tls:4.12.0`, `androidx.test.*`, `espresso-core:3.6.1` are excluded from `releaseRuntimeClasspath` and sealed out of `app-release.apk`.)*

## 3. Round 5 Strict-TLS Vulnerability Audit (`evidence/security/dependency_vuln_audit_r5.json`)
Executed at `2026-12-19T12:28:52Z` with **strict certificate verification enabled** (`ssl.create_default_context(cafile=certifi.where())`, zero TLS bypasses, `HTTP 200` on every OSV, NVD v2.0, and CIRCL query, with query parameters and response SHA-256 digests recorded):

- **Android Release Runtime (`api.osv.dev/v1/querybatch`, `Maven`):** **78/78** (`100.0%` coverage) Maven coordinates returned **`osv_vuln_count = 0`** (`0` advisories).
- **Windows Native + Bundled Runtime DLLs (`7/7` = `100.0%` NVD v2.0 + OSV `OSS-Fuzz` + CIRCL):**
  - **OpenSSL `3.6.5` (`libcrypto-3-x64.dll`, `libssl-3-x64.dll`):** Upgraded MSYS2 UCRT64 package from `3.6.1-3` -> **`3.6.5-1`** (`R3-A11` remediation), eliminating all `49` 2026 CVEs (`CVE-2026-*`, including Critical `9.8`/`9.1` and TLS `7.5` advisories fixed in `<= 3.6.5`). Strict NVD v2.0 query for `cpe:2.3:a:openssl:openssl:3.6.5:*:*:*:*:*:*:*` returned `0` OpenSSL 2026 CVEs (`5` total matches: `CVE-2009-1390`, `CVE-2009-3765`, `CVE-2009-3766`, `CVE-2009-3767` in Mutt/OpenLDAP, and `CVE-2019-0190` in Apache `mod_ssl` — triaged `NOT_AFFECTED_CPE_NOISE`); OSV `OSS-Fuzz` returned `0` hits.
  - **Boost `1.90.0`:** NVD `0` hits; 2 OSV `OSS-Fuzz` entries (`OSV-2024-112` Boost.Graph, `OSV-2024-914` Boost.Regex) triaged **`NOT_AFFECTED`** (`CMakeLists.txt` builds `beast;asio` only).
  - **`libwebp 1.5.0`, `qrcodegen 1.8.0`, `gcc-libs 15.2.0-13`, `winpthreads 14.0.0.r1.gbd663f0e1-1`:** NVD `0` hits, OSV `0` hits (`CVE-2023-4863` fixed upstream).
  - **`nlohmann/json 3.12.0`:** OSV `0`, CIRCL `0`; 2 NVD keyword matches (`CVE-2024-34363` Envoy, `CVE-2026-42355` NanaZip `.asar`) triaged `NOT_AFFECTED_CPE_NOISE`.
- **Verdict (`C41`):** **0** unresolved Critical or High vulnerabilities across **100%** audited Android and Windows release components.
