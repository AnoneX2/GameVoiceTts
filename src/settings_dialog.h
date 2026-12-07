#pragma once

#include "config.h"
#include <windows.h>
#include <functional>

namespace gvt {

// Shows the modal-like Settings window on top of parentHwnd.
// Returns true if the user clicked Save and updated cfgOut.
bool ShowSettingsDialog(
    HWND parentHwnd,
    HINSTANCE hInst,
    const AppConfig& currentCfg,
    AppConfig& updatedCfgOut);

}  // namespace gvt
