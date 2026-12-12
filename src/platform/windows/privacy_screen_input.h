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

  inline const char *
  virtual_touch_error(std::string_view locale, bool uu_running) {
    if (locale == "zh") {
      return uu_running ?
               "隐私屏无法隔离虚拟触控，可能与正在运行的 UU 远程冲突。可关闭隐私屏后重试，或在确认可以断开 UU 连接后，暂时停止主机上的 GameViewerService 再试。" :
               "隐私屏无法隔离虚拟触控。请检查主机上的远程软件（如 UU 远程），或关闭隐私屏后重试。";
    }
    if (locale == "zh_TW") {
      return uu_running ?
               "隱私屏無法隔離虛擬觸控，可能與正在執行的 UU 遠端衝突。可關閉隱私屏後重試，或在確認可以中斷 UU 連線後，暫時停止主機上的 GameViewerService 再試。" :
               "隱私屏無法隔離虛擬觸控。請檢查主機上的遠端軟體（如 UU 遠端），或關閉隱私屏後重試。";
    }
    return uu_running ?
             "Privacy screen cannot block virtual touch input. NetEase UU Remote may be interfering. Turn off privacy screen or, "
             "if you can disconnect UU, temporarily stop GameViewerService on the host and retry." :
             "Privacy screen cannot block virtual touch input. Check remote access apps such as NetEase UU Remote on the host or turn off privacy screen and retry.";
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
