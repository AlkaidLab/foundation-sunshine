#pragma once

#include <windows.h>

#include <bitset>
#include <string_view>

namespace platf::privacy_screen::detail {
  struct pointer_redirections_t {
    bool touch;
    bool pen;

    bool covers(POINTER_DEVICE_TYPE type) const {
      switch (type) {
        case POINTER_DEVICE_TYPE_TOUCH:
          return touch;
        case POINTER_DEVICE_TYPE_INTEGRATED_PEN:
        case POINTER_DEVICE_TYPE_EXTERNAL_PEN:
          return pen;
        case POINTER_DEVICE_TYPE_TOUCH_PAD:
          return true;  // Precision touchpad mouse events go through the mouse hook.
        default:
          return false;
      }
    }
  };

  inline bool
  is_virtual_touch(POINTER_DEVICE_TYPE type, std::wstring_view product) {
    return type == POINTER_DEVICE_TYPE_TOUCH && product == L"\\??\\VIRTUAL_DIGITIZER";
  }

  class held_inputs_t {
  public:
    template<class IsDown>
    void snapshot(IsDown is_down) {
      for (unsigned vk = 0; vk < held.size(); ++vk) held[vk] = is_down(vk);
    }

    bool allow(unsigned vk, bool released, bool injected) {
      bool was_held = released && vk < held.size() && held.test(vk);
      if (was_held) held.reset(vk);
      return injected || was_held;
    }

    bool allow_mouse(WPARAM message, DWORD data, bool injected) {
      unsigned vk;
      switch (message) {
        case WM_LBUTTONUP: vk = VK_LBUTTON; break;
        case WM_RBUTTONUP: vk = VK_RBUTTON; break;
        case WM_MBUTTONUP: vk = VK_MBUTTON; break;
        case WM_XBUTTONUP: vk = HIWORD(data) == XBUTTON1 ? VK_XBUTTON1 : VK_XBUTTON2; break;
        default: return injected;
      }
      return allow(vk, true, injected);
    }

  private:
    std::bitset<256> held;
  };
}  // namespace platf::privacy_screen::detail
