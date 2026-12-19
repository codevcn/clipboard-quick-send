#pragma once

#include "ui/app_controller.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace clipqs::ui {

void show_chooser_dialog(
    HWND parent,
    HINSTANCE hinst,
    AppController& controller,
    const clipqs::transfer::TransferSnapshot& snapshot);

}  // namespace clipqs::ui
