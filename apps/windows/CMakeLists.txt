cmake_minimum_required(VERSION 3.20)
project(clipboard_quick_send_windows LANGUAGES C CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# ---------- Phase 0 PoC Core & Verification Targets (preserved) ----------
add_library(clipboard_win_core STATIC
    src/sha256_cng.cpp
    src/image_wic.cpp
    src/clipboard_win.cpp
)

target_include_directories(clipboard_win_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_definitions(clipboard_win_core PUBLIC
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _WIN32_WINNT=0x0A00
)

if(MSVC)
    target_compile_options(clipboard_win_core PRIVATE /W4 /utf-8)
else()
    target_compile_options(clipboard_win_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

target_link_libraries(clipboard_win_core PUBLIC
    user32
    ole32
    windowscodecs
    uuid
    gdi32
    bcrypt
)

add_executable(clip_poc src/main.cpp)
target_link_libraries(clip_poc PRIVATE clipboard_win_core)
if(MSVC)
    target_compile_options(clip_poc PRIVATE /W4 /utf-8)
else()
    target_compile_options(clip_poc PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(clip_poc_tests tests/clipboard_tests.cpp)
target_link_libraries(clip_poc_tests PRIVATE clipboard_win_core)
if(MSVC)
    target_compile_options(clip_poc_tests PRIVATE /W4 /utf-8)
else()
    target_compile_options(clip_poc_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()

# ---------- Third-Party Dependencies for Production App ----------
if(NOT DEFINED CLIPQS_DEPS_ROOT)
    file(TO_CMAKE_PATH "$ENV{USERPROFILE}/.cache/clipqs" CLIPQS_DEPS_ROOT)
endif()

set(CLIPQS_BOOST_DIR "${CLIPQS_DEPS_ROOT}/boost-1.90.0")
set(CLIPQS_LIBWEBP_DIR "${CLIPQS_DEPS_ROOT}/libwebp-1.5.0")
set(CLIPQS_NLOHMANN_DIR "${CLIPQS_DEPS_ROOT}/nlohmann_include")

find_package(OpenSSL REQUIRED)

# nlohmann/json (prefer cached 3.12.0 header, fallback to find_package)
if(EXISTS "${CLIPQS_NLOHMANN_DIR}/nlohmann/json.hpp")
    add_library(clipqs_nlohmann INTERFACE)
    target_include_directories(clipqs_nlohmann INTERFACE "${CLIPQS_NLOHMANN_DIR}")
else()
    find_package(nlohmann_json REQUIRED)
    add_library(clipqs_nlohmann INTERFACE)
    target_link_libraries(clipqs_nlohmann INTERFACE nlohmann_json::nlohmann_json)
endif()

# Boost 1.90 (Asio + Beast only)
if(NOT EXISTS "${CLIPQS_BOOST_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "Boost source not found at ${CLIPQS_BOOST_DIR}. Run scripts/fetch-windows-deps.ps1.")
endif()
set(BOOST_INCLUDE_LIBRARIES "beast;asio" CACHE STRING "Boost libs" FORCE)
set(BOOST_ENABLE_MPI OFF CACHE BOOL "" FORCE)
set(BOOST_ENABLE_PYTHON OFF CACHE BOOL "" FORCE)
set(BUILD_TESTING_SAVED "${BUILD_TESTING}")
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
add_subdirectory("${CLIPQS_BOOST_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/deps/boost" EXCLUDE_FROM_ALL)
set(BUILD_TESTING "${BUILD_TESTING_SAVED}" CACHE BOOL "" FORCE)

# libwebp 1.5.0 static library (decode WebP reliably across clean Windows hosts)
if(NOT EXISTS "${CLIPQS_LIBWEBP_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "libwebp source not found at ${CLIPQS_LIBWEBP_DIR}. Run scripts/fetch-windows-deps.ps1.")
endif()
set(WEBP_LINK_STATIC ON CACHE BOOL "" FORCE)
set(WEBP_BUILD_ANIM_UTILS OFF CACHE BOOL "" FORCE)
set(WEBP_BUILD_CWEBP OFF CACHE BOOL "" FORCE)
set(WEBP_BUILD_DWEBP OFF CACHE BOOL "" FORCE)
set(WEBP_BUILD_GIF2WEBP OFF CACHE BOOL "" FORCE)
set(WEBP_BUILD_IMG2WEBP OFF CACHE BOOL "" FORCE)
set(WEBP_BUILD_VWEBP OFF CACHE BOOL "" FORCE)
set(WEBP_BUILD_WEBPINFO OFF CACHE BOOL "" FORCE)
set(WEBP_BUILD_LIBWEBPMUX OFF CACHE BOOL "" FORCE)
set(WEBP_BUILD_WEBPMUX OFF CACHE BOOL "" FORCE)
set(WEBP_BUILD_EXTRAS OFF CACHE BOOL "" FORCE)
add_subdirectory("${CLIPQS_LIBWEBP_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/deps/libwebp" EXCLUDE_FROM_ALL)

# Nayuki QR Code generator (MIT license)
add_library(qrcodegen STATIC
    third_party/qrcodegen/qrcodegen.cpp
)
target_include_directories(qrcodegen PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/qrcodegen
)

# ---------- Production Core Library ----------
add_library(clipqs_core STATIC
    src/protocol/protocol_codec.cpp
    src/security/crypto_win.cpp
    src/security/trust_store.cpp
    src/discovery/network_utils.cpp
    src/discovery/mdns_win.cpp
    src/clipboard/temp_transfer_storage.cpp
    src/clipboard/webp_codec.cpp
    src/clipboard/clipboard_bridge.cpp
    src/transfer/transfer_coordinator.cpp
    src/transport/tls_server.cpp
    src/update/update_manager.cpp
)

target_include_directories(clipqs_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/assets
    "${CLIPQS_LIBWEBP_DIR}/src"
)

target_compile_definitions(clipqs_core PUBLIC
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _WIN32_WINNT=0x0A00
    BOOST_BEAST_USE_STD_STRING_VIEW
)

if(MSVC)
    target_compile_options(clipqs_core PRIVATE /W4 /utf-8)
else()
    target_compile_options(clipqs_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

target_link_libraries(clipqs_core PUBLIC
    clipboard_win_core
    clipqs_nlohmann
    Boost::beast
    Boost::asio
    OpenSSL::SSL
    OpenSSL::Crypto
    webpdecoder
    qrcodegen
    crypt32
    dnsapi
    iphlpapi
    ws2_32
    mswsock
    shell32
    winhttp
)

# ---------- Automated Core, Security & Integration Test Suite ----------
add_executable(clipqs_tests
    tests/clipqs_tests.cpp
)
target_link_libraries(clipqs_tests PRIVATE clipqs_core)
if(MSVC)
    target_compile_options(clipqs_tests PRIVATE /W4 /utf-8)
else()
    target_compile_options(clipqs_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()

# ---------- Phase 5 Controlled Benchmark Tool (Hybrid HTTPS vs Pure WSS) ----------
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/clipqs_benchmark.cpp")
    add_executable(clipqs_benchmark
        tests/clipqs_benchmark.cpp
    )
    target_link_libraries(clipqs_benchmark PRIVATE clipqs_core psapi)
    if(MSVC)
        target_compile_options(clipqs_benchmark PRIVATE /W4 /utf-8)
    else()
        target_compile_options(clipqs_benchmark PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/clipqs_lan_harness.cpp")
    add_executable(clipqs_lan_harness
        tests/clipqs_lan_harness.cpp
    )
    target_link_libraries(clipqs_lan_harness PRIVATE clipqs_core psapi)
    if(MSVC)
        target_compile_options(clipqs_lan_harness PRIVATE /W4 /utf-8)
    else()
        target_compile_options(clipqs_lan_harness PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endif()

# ---------- Production Windows Desktop App Target ----------
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/app_main.cpp")
    set_source_files_properties(assets/app.rc PROPERTIES
        OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/assets/app.ico;${CMAKE_CURRENT_SOURCE_DIR}/assets/tray-light.ico;${CMAKE_CURRENT_SOURCE_DIR}/assets/tray-dark.ico;${CMAKE_CURRENT_SOURCE_DIR}/assets/send-action.ico;${CMAKE_CURRENT_SOURCE_DIR}/assets/qr-action.ico;${CMAKE_CURRENT_SOURCE_DIR}/assets/settings-action.ico;${CMAKE_CURRENT_SOURCE_DIR}/assets/save-action.ico;${CMAKE_CURRENT_SOURCE_DIR}/assets/resource.h;${CMAKE_CURRENT_SOURCE_DIR}/assets/app_version.h"
    )
    add_executable(ClipboardQuickSend WIN32
        src/app_main.cpp
        src/ui/app_controller.cpp
        src/ui/main_window.cpp
        src/ui/tray_icon.cpp
        src/ui/pairing_dialog.cpp
        src/ui/chooser_dialog.cpp
        src/ui/settings_dialog.cpp
        assets/app.rc
    )
    target_link_libraries(ClipboardQuickSend PRIVATE
        clipqs_core
        comctl32
        dwmapi
        uxtheme
        imm32
    )
    if(MSVC)
        target_compile_options(ClipboardQuickSend PRIVATE /W4 /utf-8)
    else()
        target_compile_options(ClipboardQuickSend PRIVATE -Wall -Wextra -Wpedantic)
        target_link_options(ClipboardQuickSend PRIVATE -mwindows -municode)
    endif()
endif()

enable_testing()
add_test(NAME windows_clipboard_poc_tests COMMAND clip_poc_tests)
add_test(NAME windows_clipqs_core_tests COMMAND clipqs_tests)
