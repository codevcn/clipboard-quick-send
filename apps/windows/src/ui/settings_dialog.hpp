#pragma once

#include "ui/app_controller.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace clipqs::ui {

bool show_settings_dialog(
    HWND parent,
    HINSTANCE hinst,
    AppController& controller,
    bool hotkey_conflict = false);

}  // namespace clipqs::ui
