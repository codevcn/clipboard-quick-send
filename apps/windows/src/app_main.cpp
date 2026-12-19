#include "ui/app_controller.hpp"
#include "ui/main_window.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <commctrl.h>
#include <objbase.h>

#include <cstring>

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR pCmdLine, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    const UINT show_msg = RegisterWindowMessageW(clipqs::ui::kShowMainBroadcastName);
    HANDLE single_mutex = CreateMutexW(nullptr, FALSE, L"Local\\ClipboardQuickSend_SingleInstance_v1");
    if (single_mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND existing = FindWindowW(clipqs::ui::kMainWindowClass, nullptr)) {
            PostMessageW(existing, show_msg, 0, 0);
        } else {
            PostMessageW(HWND_BROADCAST, show_msg, 0, 0);
        }
        CloseHandle(single_mutex);
        return 0;
    }

    INITCOMMONCONTROLSEX icc = {};
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES;
    InitCommonControlsEx(&icc);

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    const bool start_minimized =
        (pCmdLine != nullptr && wcsstr(pCmdLine, L"--minimized") != nullptr);

    clipqs::ui::AppController controller;
    clipqs::ui::MainWindow window(hInstance, controller, show_msg);
    if (!window.create(start_minimized)) {
        CoUninitialize();
        if (single_mutex) CloseHandle(single_mutex);
        return 1;
    }

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(window.hwnd(), &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    CoUninitialize();
    if (single_mutex) {
        CloseHandle(single_mutex);
    }
    return static_cast<int>(msg.wParam);
}
