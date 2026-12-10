/**
 * @file src/platform/windows/mouse_mode.cpp
 * @brief Windows desktop sampler for host mouse input mode hints.
 */
#ifndef WINVER
  #define WINVER 0x0A00
#endif
#ifndef _WIN32_WINNT
  #define _WIN32_WINNT 0x0A00
#endif
#ifndef NOMINMAX
  #define NOMINMAX
#endif

// clang-format off
#include <windows.h>
#include <shellapi.h>
// clang-format on

#include <algorithm>
#include <array>
#include <chrono>
#include <cwchar>
#include <exception>
#include <iterator>
#include <mutex>
#include <optional>
#include <thread>

#include "src/mouse_mode_channel.h"
#include "src/platform/mouse_mode.h"

namespace platf {
  namespace {
    using namespace std::chrono_literals;
    using clock_t = std::chrono::steady_clock;

    constexpr auto poll_interval = 100ms;
    constexpr auto event_probe_interval = 50ms;

    mouse_mode::rect_t
    to_rect(const RECT &r) {
      return { r.left, r.top, r.right, r.bottom };
    }

    bool
    is_default_input_desktop() {
      const auto desktop = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
      if (!desktop) {
        return false;
      }
      wchar_t name[64] {};
      DWORD needed = 0;
      const bool is_default = GetUserObjectInformationW(desktop, UOI_NAME, name, sizeof(name), &needed) &&
                              _wcsicmp(name, L"Default") == 0;
      CloseDesktop(desktop);
      return is_default;
    }

    bool
    is_shell(HWND window) {
      wchar_t cls[64] {};
      if (GetClassNameW(window, cls, static_cast<int>(std::size(cls))) &&
          (wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0 ||
            wcscmp(cls, L"Shell_TrayWnd") == 0 || wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0)) {
        return true;
      }

      DWORD pid = 0;
      GetWindowThreadProcessId(window, &pid);
      const auto process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
      if (!process) {
        return false;
      }
      wchar_t path[1024] {};
      DWORD length = static_cast<DWORD>(std::size(path));
      const bool queried = QueryFullProcessImageNameW(process, 0, path, &length) != FALSE;
      CloseHandle(process);
      if (!queried) {
        return false;
      }
      const auto slash = wcsrchr(path, L'\\');
      const auto exe = slash ? slash + 1 : path;
      return _wcsicmp(exe, L"explorer.exe") == 0 || _wcsicmp(exe, L"ShellExperienceHost.exe") == 0 ||
             _wcsicmp(exe, L"StartMenuExperienceHost.exe") == 0 || _wcsicmp(exe, L"SearchHost.exe") == 0;
    }

    bool
    foreground_holds_capture(HWND fg) {
      GUITHREADINFO gui {};
      gui.cbSize = sizeof(gui);
      const DWORD tid = GetWindowThreadProcessId(fg, nullptr);
      constexpr DWORD modal = GUI_INMOVESIZE | GUI_INMENUMODE | GUI_POPUPMENUMODE | GUI_SYSTEMMENUMODE;
      if (!tid || !GetGUIThreadInfo(tid, &gui) || !gui.hwndCapture || (gui.flags & modal)) {
        return false;
      }
      return gui.hwndCapture == fg || IsChild(fg, gui.hwndCapture) || GetAncestor(gui.hwndCapture, GA_ROOTOWNER) == fg;
    }

    mouse_mode::signals_t
    sample(HWND fg, bool desktop_active, bool physical_coordinates) {
      mouse_mode::signals_t s;
      s.desktop_active = desktop_active;
      if (!desktop_active) {
        return s;
      }

      CURSORINFO cursor {};
      cursor.cbSize = sizeof(cursor);
      s.cursor_state_known = GetCursorInfo(&cursor) != FALSE;
      s.cursor_hidden = s.cursor_state_known && !(cursor.flags & CURSOR_SHOWING);
      if (s.cursor_hidden || !s.cursor_state_known) {
        QUERY_USER_NOTIFICATION_STATE state = QUNS_ACCEPTS_NOTIFICATIONS;
        s.fullscreen_app = SUCCEEDED(SHQueryUserNotificationState(&state)) &&
                           (state == QUNS_BUSY || state == QUNS_RUNNING_D3D_FULL_SCREEN);
      }
      if (!s.cursor_state_known || s.fullscreen_app) {
        return s;
      }

      RECT clip {};
      MONITORINFO monitor {};
      monitor.cbSize = sizeof(monitor);
      if (physical_coordinates && GetClipCursor(&clip) && GetMonitorInfoW(MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST), &monitor)) {
        const auto bounds = to_rect(monitor.rcMonitor);
        s.cursor_clipped = mouse_mode::is_clip_significantly_smaller(to_rect(clip), bounds);
        if (s.cursor_hidden && !s.cursor_clipped && !IsIconic(fg)) {
          // Both rectangles are in screen space as seen by this PMv2 thread, not the game's client coordinates.
          WINDOWINFO window {};
          window.cbSize = sizeof(window);
          s.clip_matches_window = GetWindowInfo(fg, &window) &&
                                  mouse_mode::is_window_clip(to_rect(clip), to_rect(window.rcClient), to_rect(window.rcWindow), bounds);
        }
      }
      if (s.cursor_hidden && !s.cursor_clipped && !s.clip_matches_window && !IsIconic(fg)) {
        s.window_mouse_capture = foreground_holds_capture(fg);
      }
      return s;
    }

    // Out-of-context WinEvents run on the installing thread when it pumps its queue.
    thread_local bool event_pending = false;

    void CALLBACK
    desktop_event(HWINEVENTHOOK, DWORD event, HWND, LONG object, LONG, DWORD, DWORD) {
      if (event == EVENT_SYSTEM_FOREGROUND || event == EVENT_SYSTEM_CAPTURESTART || event == EVENT_SYSTEM_CAPTUREEND || object == OBJID_CURSOR) {
        event_pending = true;
      }
    }

    void
    monitor_loop(HANDLE stop) {
      const bool physical_coordinates = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) != nullptr;
      const auto hook = [](DWORD first, DWORD last) {
        return SetWinEventHook(first, last, nullptr, desktop_event, 0, 0, WINEVENT_OUTOFCONTEXT);
      };
      const std::array hooks {
        hook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND),
        hook(EVENT_SYSTEM_CAPTURESTART, EVENT_SYSTEM_CAPTUREEND),
        hook(EVENT_OBJECT_SHOW, EVENT_OBJECT_HIDE),
      };

      HWND foreground = nullptr;
      bool desktop_active = false;
      mouse_mode::debouncer_t debounce;
      std::optional<mouse_mode::decision_t> last;
      auto next_poll = clock_t::now();
      auto next_event = next_poll;
      while (WaitForSingleObject(stop, 0) == WAIT_TIMEOUT) {
        auto due = next_poll;
        if (event_pending) {
          due = std::min(due, next_event);
        }
        if (debounce.has_pending_transition()) {
          due = std::min(due, debounce.next_due);
        }
        const auto now = clock_t::now();
        if (now >= due) {
          event_pending = false;
          const HWND fg = is_default_input_desktop() ? GetForegroundWindow() : nullptr;
          const bool changed = fg != foreground;
          if (changed) {
            foreground = fg;
            desktop_active = fg && !is_shell(fg);
          }
          const auto hint = mouse_mode::decide(sample(fg, desktop_active, physical_coordinates));
          if (debounce.update(now, hint.mode, changed, !last) || (last && last->mode == hint.mode && *last != hint)) {
            mouse_mode_channel::publish(hint.mode, hint.reason, hint.detail);
            last = hint;
          }
          next_poll = now + poll_interval;
          next_event = now + event_probe_interval;
          continue;
        }

        const auto timeout = static_cast<DWORD>(std::chrono::ceil<std::chrono::milliseconds>(due - now).count());
        const auto result = MsgWaitForMultipleObjectsEx(1, &stop, timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (result == WAIT_OBJECT_0 + 1) {
          MSG msg;
          if (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            DispatchMessageW(&msg);
          }
        }
        else if (result != WAIT_TIMEOUT) {
          break;
        }
      }
      for (const auto h : hooks) {
        if (h) {
          UnhookWinEvent(h);
        }
      }
    }

    class sampler_t {
    public:
      ~sampler_t() {
        set_active(false);
      }

      bool
      set_active(bool active) {
        std::lock_guard lock(mutex_);
        if (worker_.joinable() == active) {
          return true;
        }
        if (!active) {
          SetEvent(stop_);
          worker_.join();
          CloseHandle(stop_);
          stop_ = nullptr;
          return true;
        }
        stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!stop_) {
          return false;
        }
        try {
          worker_ = std::thread(monitor_loop, stop_);
        }
        catch (const std::exception &) {
          CloseHandle(stop_);
          stop_ = nullptr;
          return false;
        }
        return true;
      }

    private:
      std::mutex mutex_;
      HANDLE stop_ = nullptr;
      std::thread worker_;
    };
  }  // namespace

  bool
  mouse_mode_hint_available() {
    return true;
  }

  bool
  set_mouse_mode_sampling_active(bool active) {
    static sampler_t sampler;
    return sampler.set_active(active);
  }
}  // namespace platf
