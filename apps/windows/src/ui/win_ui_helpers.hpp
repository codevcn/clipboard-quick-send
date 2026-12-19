#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

namespace clipqs::ui {

inline std::wstring to_wide(std::string_view utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring out(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
    return out;
}

inline std::string to_utf8(std::wstring_view wide) {
    if (wide.empty()) {
        return {};
    }
    const int needed = WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return {};
    }
    std::string out(static_cast<std::size_t>(needed), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

inline int dpi_scale(HWND hwnd, int px) {
    UINT dpi = 96;
    if (hwnd) {
        dpi = GetDpiForWindow(hwnd);
        if (dpi == 0) dpi = 96;
    }
    return MulDiv(px, static_cast<int>(dpi), 96);
}

inline HFONT create_ui_font(HWND hwnd, int pt_size, int weight = FW_NORMAL) {
    UINT dpi = hwnd ? GetDpiForWindow(hwnd) : 96;
    if (dpi == 0) dpi = 96;
    const int height = -MulDiv(pt_size, static_cast<int>(dpi), 72);
    return CreateFontW(
        height, 0, 0, 0, weight, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
}

inline bool is_windows_taskbar_light_theme() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(
            HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
            0,
            KEY_READ,
            &key) != ERROR_SUCCESS) {
        return true;
    }
    DWORD val = 1;
    DWORD type = REG_DWORD;
    DWORD size = sizeof(val);
    RegQueryValueExW(
        key, L"SystemUsesLightTheme", nullptr, &type, reinterpret_cast<LPBYTE>(&val), &size);
    RegCloseKey(key);
    return val != 0;
}

inline std::string format_byte_size(std::uint64_t bytes) {
    char buf[64] = {};
    if (bytes < 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
    } else if (bytes < 1024ULL * 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%.1f KiB", static_cast<double>(bytes) / 1024.0);
    } else {
        std::snprintf(buf, sizeof(buf), "%.2f MiB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    }
    return buf;
}

inline constexpr COLORREF kColorSlateDark = RGB(0x14, 0x21, 0x2B);
inline constexpr COLORREF kColorTeal = RGB(0x0D, 0x94, 0x88);
inline constexpr COLORREF kColorBgLight = RGB(0xF6, 0xF8, 0xFA);
inline constexpr COLORREF kColorCardBg = RGB(0xFF, 0xFF, 0xFF);
inline constexpr COLORREF kColorTextMuted = RGB(0x52, 0x60, 0x6D);

inline constexpr UINT WM_APP_PEER_CHANGED = WM_APP + 101;
inline constexpr UINT WM_APP_TRANSFER_UPDATED = WM_APP + 102;
inline constexpr UINT WM_APP_SELECTION_REQUIRED = WM_APP + 103;
inline constexpr UINT WM_APP_PAIR_APPROVAL_REQ = WM_APP + 104;
inline constexpr UINT WM_APP_PAIR_COMPLETED = WM_APP + 105;
inline constexpr UINT WM_APP_TRAY_CALLBACK = WM_APP + 106;
inline constexpr UINT WM_APP_SHOW_MAIN_WINDOW = WM_APP + 107;

}  // namespace clipqs::ui
