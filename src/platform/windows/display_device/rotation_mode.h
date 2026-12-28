#pragma once

#include <utility>
#include <windows.h>

namespace display_device::w_utils {
  template<class ChangeSettings>
  LONG
  apply_temporary_rotation(const wchar_t *name, DEVMODEW mode, int degrees, ChangeSettings change) {
    if (degrees < 0 || degrees > 270 || degrees % 90 != 0) return DISP_CHANGE_BADPARAM;

    const DWORD orientation = degrees / 90;
    if (mode.dmDisplayOrientation % 2 != orientation % 2) {
      std::swap(mode.dmPelsWidth, mode.dmPelsHeight);
    }
    mode.dmDisplayOrientation = orientation;
    mode.dmDriverExtra = 0;
    mode.dmFields = DM_DISPLAYORIENTATION | DM_PELSWIDTH | DM_PELSHEIGHT;

    const LONG test = change(name, &mode, nullptr, CDS_TEST, nullptr);
    if (test != DISP_CHANGE_SUCCESSFUL) return test;
    // No CDS_UPDATEREGISTRY: a phone must not rewrite the saved Windows mode.
    return change(name, &mode, nullptr, 0, nullptr);
  }
}  // namespace display_device::w_utils
