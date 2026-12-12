#include "privacy_screen.h"
#include "privacy_screen_layout.h"
#include "privacy_screen_input.h"

#include <windows.h>
#include <dwmapi.h>

#ifndef WDA_EXCLUDEFROMCAPTURE
  #define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include "display_device/windows_utils.h"
#include "misc.h"
#include "src/config.h"
#include "src/globals.h"
#include "src/logging.h"
#include "src/sparxie/platform.h"
#include "src/tray/system_tray.h"
#include "src/tray/tray_state.h"
#include "src/utility.h"

namespace platf::privacy_screen {
  namespace {
    constexpr wchar_t window_class[] = L"SunshinePrivacyScreen";
    std::atomic_bool filtering { false };

    using detail::bounds_t;
    using detail::layout_t;

    struct monitor_layout_t {
      bounds_t capture;
      layout_t covered;
      bool operator==(const monitor_layout_t &) const = default;
    };

    // Every active output is covered, including the captured one: the covers are excluded from capture.
    std::optional<monitor_layout_t>
    query_layout(const std::string &capture_device_id, std::string &capture_path) {
      namespace wu = display_device::w_utils;
      const auto config = wu::query_display_config(wu::ACTIVE_ONLY_DEVICES);
      if (!config) return {};

      layout_t covered;
      std::optional<bounds_t> capture;
      const bool first_query = capture_path.empty();
      for (const auto &path : config->paths) {
        const auto *mode = wu::get_source_mode(wu::get_source_index(path, config->modes), config->modes);
        if (!mode || !mode->width || !mode->height) return {};
        bounds_t bounds { mode->position.x, mode->position.y,
          mode->position.x + static_cast<LONG>(mode->width), mode->position.y + static_cast<LONG>(mode->height) };
        const auto device_path = wu::get_monitor_device_path(path);
        if (device_path.empty()) return {};
        const bool captured = first_query ? wu::get_device_id(path) == capture_device_id : device_path == capture_path;
        if (captured) {
          if (capture || !wu::is_physical_artwork_output(path, wu::get_friendly_name(path))) return {};
          capture = bounds;
          if (first_query) capture_path = device_path;
        }
        covered.insert(bounds);
      }
      if (!capture) return {};
      return monitor_layout_t { *capture, std::move(covered) };
    }

    bool
    on_user_desktop() {
      DWORD session {};
      if (!ProcessIdToSessionId(GetCurrentProcessId(), &session) || session != WTSGetActiveConsoleSessionId()) return false;
      auto is_default = [](HDESK desktop) {
        wchar_t name[64] {};
        DWORD needed {};
        return desktop && GetUserObjectInformationW(desktop, UOI_NAME, name, sizeof(name), &needed) &&
               _wcsicmp(name, L"Default") == 0;
      };
      auto input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
      const bool ordinary = is_default(input) && is_default(GetThreadDesktop(GetCurrentThreadId()));
      if (input) CloseDesktop(input);
      return ordinary;
    }

    sparxie::Rgba
    load_picture(const std::filesystem::path &path) {
      // A service must never open a UNC path, DOS device, pipe, or network
      // redirect through a junction while preparing a stream under its display lock.
      std::error_code ec;
      const auto local = std::filesystem::absolute(path, ec).lexically_normal();
      if (ec || !local.is_absolute() || local.root_name().native().size() != 2) return {};
      const auto drive = GetDriveTypeW(local.root_path().c_str());
      if (drive != DRIVE_FIXED && drive != DRIVE_REMOVABLE && drive != DRIVE_RAMDISK && drive != DRIVE_CDROM) return {};
      // Extended drive syntax treats DOS device aliases such as CON as literal
      // filenames. Reject streams and reparse points on the way to the file.
      std::filesystem::path checked(L"\\\\?\\" + local.root_path().wstring());
      for (const auto &component : local.relative_path()) {
        if (component.native().find(L':') != std::wstring::npos) return {};
        checked /= component;
        auto attributes = GetFileAttributesW(checked.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE))) return {};
      }
      HANDLE file = CreateFileW(checked.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
      if (file == INVALID_HANDLE_VALUE) return {};
      auto close = util::fail_guard([&] { CloseHandle(file); });
      BY_HANDLE_FILE_INFORMATION info {};
      if (GetFileType(file) != FILE_TYPE_DISK || !GetFileInformationByHandle(file, &info) ||
          (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE)) ||
          info.nFileSizeHigh || !info.nFileSizeLow || info.nFileSizeLow > 64 * 1024 * 1024) return {};
      std::string bytes(info.nFileSizeLow, '\0');
      DWORD read {};
      if (!ReadFile(file, bytes.data(), info.nFileSizeLow, &read, nullptr) || read != info.nFileSizeLow) return {};
      auto image = sparxie::host_decode_image(bytes);
      // A top-down GDI DIB uses BGRX. Composite transparent pixels on the same
      // black used for letterboxing so transparent custom artwork stays opaque.
      for (std::size_t i = 0; i < image.px.size(); i += 4) {
        auto *pixel = image.px.data() + i;
        std::swap(pixel[0], pixel[2]);
        if (pixel[3] != 255) {
          for (int channel = 0; channel < 3; ++channel) pixel[channel] = pixel[channel] * pixel[3] / 255;
        }
      }
      return image;
    }

    struct pointer_check_t {
      std::string error;
      bool virtual_touch = false;
    };

    pointer_check_t
    check_pointer_isolation(detail::pointer_redirections_t redirected, DWORD touch_error, DWORD pen_error) {
      if (redirected.touch && redirected.pen) return {};
      UINT32 count {};
      auto enumerate_error = [](DWORD error) {
        return "Could not enumerate Windows pointer devices (GetPointerDevices error " + std::to_string(error) + ").";
      };
      if (!GetPointerDevices(&count, nullptr)) return { enumerate_error(GetLastError()) };
      if (!count) return {};
      std::vector<POINTER_DEVICE_INFO> devices(count);
      if (!GetPointerDevices(&count, devices.data())) return { enumerate_error(GetLastError()) };

      pointer_check_t result;
      auto &message = result.error;
      for (UINT32 i = 0; i < count; ++i) {
        const auto &device = devices[i];
        const auto &product = device.productString;
        const std::wstring_view name(product, wcsnlen(product, std::size(product)));
        const auto action = redirected.classify(device.pointerDeviceType, name);
        if (action == detail::pointer_action_e::covered) continue;
        if (action == detail::pointer_action_e::warn_virtual_touch) {
          result.virtual_touch = true;
          continue;  // Still reject any other unprotected device in this scan.
        }
        auto label = platf::to_utf8(std::wstring(name));
        std::replace_if(label.begin(), label.end(), [](unsigned char c) { return c < 0x20; }, ' ');
        if (!message.empty()) message += " ";
        message += "Cannot isolate pointer device '" + (label.empty() ? std::string("unnamed") : label) + "': ";
        switch (device.pointerDeviceType) {
          case POINTER_DEVICE_TYPE_TOUCH:
            message += "touch redirection failed (RegisterPointerInputTarget error " + std::to_string(touch_error) + ").";
            break;
          case POINTER_DEVICE_TYPE_INTEGRATED_PEN:
          case POINTER_DEVICE_TYPE_EXTERNAL_PEN:
            message += "pen redirection failed (RegisterPointerInputTarget error " + std::to_string(pen_error) + ").";
            break;
          default:
            message += "unrecognized Windows pointer device type " + std::to_string(device.pointerDeviceType) + ".";
            break;
        }
      }
      if (!message.empty()) {
        DWORD ui_access {}, size {};
        if (GetTokenInformation(GetCurrentProcessToken(), TokenUIAccess, &ui_access, sizeof(ui_access), &size)) {
          message += " Sunshine UIAccess=" + std::to_string(ui_access) + ".";
        }
      }
      return result;
    }

    bool
    try_notify_virtual_touch() {
      const auto &locale = config::sunshine.locale;
      const char *title = "Privacy screen allows virtual touch";
      const char *message = "Streaming will continue. Other remote access apps may still control the host through virtual touch.";
      if (locale == "zh") {
        title = "隐私屏未屏蔽虚拟触控";
        message = "串流将继续。其他远程软件仍可能通过虚拟触控操作主机。";
      }
      else if (locale == "zh_TW") {
        title = "隱私屏未封鎖虛擬觸控";
        message = "串流將繼續。其他遠端軟體仍可能透過虛擬觸控操作主機。";
      }
      const auto id = tray_state::try_set_stream_notification(title, message);
      if (!id) return false;
      task_pool.pushDelayed([id] { tray_state::clear_notification_if(id); }, std::chrono::seconds(10));
#if defined SUNSHINE_TRAY && SUNSHINE_TRAY >= 1
      system_tray::show_notification(title, message);
#endif
      return true;
    }

    struct screen_t {
      sparxie::Rgba image;
      bool geometry_changed = false;
      bool paint_failed = false;
    };

    // Constrain relative remote mouse input to the captured output while the
    // desktop spans other covered outputs. Only take ownership of an unrestricted cursor.
    struct cursor_guard_t {
      bounds_t capture;
      bool owned = false;

      void
      update() {
        RECT clip {};
        if (!GetClipCursor(&clip)) return;
        const auto x = GetSystemMetrics(SM_XVIRTUALSCREEN), y = GetSystemMetrics(SM_YVIRTUALSCREEN);
        const bounds_t desktop { x, y, x + GetSystemMetrics(SM_CXVIRTUALSCREEN), y + GetSystemMetrics(SM_CYVIRTUALSCREEN) };
        const auto action = detail::cursor_clip_action({ clip.left, clip.top, clip.right, clip.bottom }, desktop, capture, owned);
        if (action == detail::cursor_clip_e::session_limit) return;
        const RECT target { capture.left, capture.top, capture.right, capture.bottom };
        owned = action == detail::cursor_clip_e::confine_to_capture && ClipCursor(&target);

        // An explicit game limit always wins. Rehome a cursor left on another output
        // only if the requested point is also within the game's allowed area.
        RECT usable {};
        POINT p {};
        if (IntersectRect(&usable, &clip, &target) && GetCursorPos(&p) && !PtInRect(&usable, p)) {
          SetCursorPos(std::clamp(p.x, usable.left, usable.right - 1), std::clamp(p.y, usable.top, usable.bottom - 1));
        }
      }

      ~cursor_guard_t() {
        RECT current {};
        if (owned && GetClipCursor(&current) && bounds_t { current.left, current.top, current.right, current.bottom } == capture) {
          ClipCursor(nullptr);
        }
      }
    };

    LRESULT CALLBACK
    window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
      auto *screen = reinterpret_cast<screen_t *>(GetWindowLongPtrW(window, GWLP_USERDATA));
      switch (message) {
        case WM_NCCREATE:
          SetWindowLongPtrW(window, GWLP_USERDATA,
            reinterpret_cast<LONG_PTR>(reinterpret_cast<const CREATESTRUCTW *>(lparam)->lpCreateParams));
          break;
        case WM_POINTERDEVICECHANGE:
        case WM_DISPLAYCHANGE:
        case WM_DPICHANGED:
          if (screen) screen->geometry_changed = true;
          return 0;
        case WM_MOUSEACTIVATE:
          return MA_NOACTIVATEANDEAT;
        case WM_POINTERACTIVATE:
          return PA_NOACTIVATE;
        case WM_POINTERDOWN:
        case WM_POINTERUPDATE:
        case WM_POINTERUP:
        case WM_POINTERWHEEL:
        case WM_POINTERHWHEEL:
          return 0;
        case WM_TOUCH:
          CloseTouchInputHandle(reinterpret_cast<HTOUCHINPUT>(lparam));
          return 0;
        case WM_GESTURE:
          CloseGestureInfoHandle(reinterpret_cast<HGESTUREINFO>(lparam));
          return 0;
        case WM_SETCURSOR:
          SetCursor(nullptr);
          return TRUE;
        case WM_CLOSE:
        case WM_CONTEXTMENU:
        case WM_ERASEBKGND:
          return TRUE;
        case WM_PAINT: {
          PAINTSTRUCT paint {};
          HDC dc = BeginPaint(window, &paint);
          RECT r {};
          GetClientRect(window, &r);
          FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
          if (screen && r.right > 0 && r.bottom > 0) {
            const auto &image = screen->image;
            const auto fit = detail::fit_picture(image.w, image.h, r.right, r.bottom);
            BITMAPINFO bitmap {};
            bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bitmap.bmiHeader.biWidth = image.w;
            bitmap.bmiHeader.biHeight = -image.h;
            bitmap.bmiHeader.biPlanes = 1;
            bitmap.bmiHeader.biBitCount = 32;
            SetStretchBltMode(dc, HALFTONE);
            SetBrushOrgEx(dc, 0, 0, nullptr);
            if (StretchDIBits(dc, fit.left, fit.top, fit.right - fit.left, fit.bottom - fit.top, 0, 0, image.w, image.h,
                  image.px.data(), &bitmap, DIB_RGB_COLORS, SRCCOPY) <= 0) screen->paint_failed = true;
          }
          EndPaint(window, &paint);
          return 0;
        }
      }
      return DefWindowProcW(window, message, wparam, lparam);
    }

    thread_local detail::held_inputs_t held_inputs;

    LRESULT CALLBACK
    local_keyboard(int code, WPARAM wparam, LPARAM lparam) {
      if (code == HC_ACTION) {
        const auto &key = *reinterpret_cast<const KBDLLHOOKSTRUCT *>(lparam);
        if (!held_inputs.allow(key.vkCode, key.flags & LLKHF_UP, key.flags & LLKHF_INJECTED)) return 1;
      }
      return CallNextHookEx(nullptr, code, wparam, lparam);
    }

    LRESULT CALLBACK
    local_mouse(int code, WPARAM wparam, LPARAM lparam) {
      if (code == HC_ACTION) {
        const auto &mouse = *reinterpret_cast<const MSLLHOOKSTRUCT *>(lparam);
        if (!held_inputs.allow_mouse(wparam, mouse.mouseData, mouse.flags & LLMHF_INJECTED)) return 1;
      }
      return CallNextHookEx(nullptr, code, wparam, lparam);
    }

    // Windows can silently remove a delayed low-level hook. This thread never
    // paints, loads an image, enumerates monitors or waits for the host mutex.
    void
    filter_input(HANDLE leave, std::promise<bool> ready) {
      auto module = GetModuleHandleW(nullptr);
      const HHOOK keyboard = SetWindowsHookExW(WH_KEYBOARD_LL, local_keyboard, module, 0);
      const HHOOK mouse = SetWindowsHookExW(WH_MOUSE_LL, local_mouse, module, 0);
      const bool installed = keyboard && mouse;
      if (!installed) BOOST_LOG(warning) << "Could not install the privacy screen keyboard and mouse hooks";
      // Windows already delivered these presses. Let their matching releases
      // through once, so the stream does not inherit a stuck modifier or drag.
      if (installed) held_inputs.snapshot([](unsigned vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; });
      filtering.store(installed);
      ready.set_value(installed);
      if (installed) {
        while (MsgWaitForMultipleObjects(1, &leave, FALSE, INFINITE, QS_ALLINPUT) == WAIT_OBJECT_0 + 1) {
          MSG msg {};
          while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        }
      }
      if (mouse) UnhookWindowsHookEx(mouse);
      if (keyboard) UnhookWindowsHookEx(keyboard);
      filtering.store(false);
    }

    // Failure during setup leaves nothing running. After the handshake, keep
    // existing windows and hooks alive until session teardown acknowledges loss.
    std::string
    present(HANDLE leave, const std::string &capture_id, const std::filesystem::path &path, std::function<void()> &on_failure,
            const std::function<void()> &acknowledge) {
      if (!on_user_desktop()) return "Privacy artwork requires the active console desktop.";
      if (!SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) return "Could not set per-monitor DPI awareness for privacy artwork.";
      std::string capture_path;
      const auto layout = query_layout(capture_id, capture_path);
      if (!layout) return "Could not resolve the physical capture display and active monitor layout.";
      screen_t screen;
      screen.image = load_picture(path);
      if (screen.image.px.empty()) {
        return "Could not load the configured privacy artwork image.";
      }

      WNDCLASSW wc {};
      wc.lpfnWndProc = window_proc;
      wc.hInstance = GetModuleHandleW(nullptr);
      wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
      wc.lpszClassName = window_class;
      if (!RegisterClassW(&wc)) return "Could not register the privacy artwork window class.";
      auto unregister = util::fail_guard([&] { UnregisterClassW(window_class, wc.hInstance); });
      std::vector<HWND> windows;
      auto destroy = util::fail_guard([&] {
        for (auto window : windows) DestroyWindow(window);
      });
      windows.reserve(layout->covered.size());
      for (const auto &[left, top, right, bottom] : layout->covered) {
        // Layered and transparent: remote input injected at the covered point reaches the
        // window underneath. The cover stays visible on the monitors only, never in capture.
        HWND window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TRANSPARENT,
          window_class, L"", WS_POPUP, left, top, right - left, bottom - top, nullptr, nullptr, wc.hInstance, &screen);
        if (!window) return "Could not create the privacy artwork window.";
        windows.push_back(window);
        if (!SetLayeredWindowAttributes(window, 0, 255, LWA_ALPHA)) return "Could not make the privacy artwork window opaque.";
        if (!SetWindowDisplayAffinity(window, WDA_EXCLUDEFROMCAPTURE)) {
          return "Windows could not exclude the privacy artwork window from capture (SetWindowDisplayAffinity error " + std::to_string(GetLastError()) + ").";
        }
        if (!SetWindowPos(window, HWND_TOPMOST, left, top, right - left, bottom - top, SWP_SHOWWINDOW | SWP_NOACTIVATE) ||
            !UpdateWindow(window)) return "Could not show and update the privacy artwork window.";
      }

      // Sunshine's own injected pointers bypass its redirection target.
      // Windows releases both redirections when the owning window is destroyed.
      // Register for hardware changes before checking for unprotected devices.
      HWND input_sink = windows.front();
      const bool touch = RegisterPointerInputTarget(input_sink, PT_TOUCH) != FALSE;
      const DWORD touch_error = touch ? ERROR_SUCCESS : GetLastError();
      const bool pen = RegisterPointerInputTarget(input_sink, PT_PEN) != FALSE;
      const DWORD pen_error = pen ? ERROR_SUCCESS : GetLastError();
      const detail::pointer_redirections_t pointers { touch, pen };
      if ((!touch || !pen) && !RegisterPointerDeviceNotifications(input_sink, FALSE)) {
        return "Could not monitor changes to pointer devices (RegisterPointerDeviceNotifications error " + std::to_string(GetLastError()) + ").";
      }
      auto pointer_check = check_pointer_isolation(pointers, touch_error, pen_error);
      if (!pointer_check.error.empty()) return pointer_check.error;

      auto visible = [&] {
        auto bounds = layout->covered.begin();
        for (auto window : windows) {
          RECT r {};
          DWORD cloaked {}, affinity {};
          if (!IsWindowVisible(window) || IsIconic(window) || !GetWindowRect(window, &r) ||
              bounds_t { r.left, r.top, r.right, r.bottom } != *bounds++ ||
              !GetWindowDisplayAffinity(window, &affinity) || affinity != WDA_EXCLUDEFROMCAPTURE ||
              FAILED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) || cloaked) return false;
          // Keep notifications and other ordinary topmost windows behind the artwork.
          if (!SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE)) return false;
        }
        return true;
      };
      if (screen.paint_failed) return "Could not paint the privacy artwork.";
      if (!visible()) return "Could not verify capture-excluded artwork coverage on all active outputs.";
      if (!on_user_desktop()) return "The active console desktop changed while starting privacy artwork.";
      if (query_layout(capture_id, capture_path) != layout) return "The monitor layout changed while starting privacy artwork.";
      std::promise<bool> input_ready;
      auto installed = input_ready.get_future();
      std::thread input_thread(filter_input, leave, std::move(input_ready));
      auto join_input = util::fail_guard([&] {
        SetEvent(leave);
        input_thread.join();
      });
      if (!installed.get()) return "Could not install the local keyboard and mouse hooks for privacy artwork.";
      if (!SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED)) return "Could not keep the display awake for privacy artwork.";
      auto allow_sleep = util::fail_guard([] { SetThreadExecutionState(ES_CONTINUOUS); });
      cursor_guard_t cursor { layout->capture };
      cursor.update();
      acknowledge();

      // The periodic check also notices secure-desktop transitions (e.g. Ctrl+Alt+Del).
      // A user-mode window and its input hooks belong only to the ordinary desktop.
      auto next_check = std::chrono::steady_clock::now();
      auto next_topology_check = next_check;
      bool logged_virtual_touch = false;
      bool notified_virtual_touch = false;
      for (;;) {
        auto wait = MsgWaitForMultipleObjects(1, &leave, FALSE, 250, QS_ALLINPUT);
        if (wait == WAIT_OBJECT_0) return {};
        MSG msg {};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        if (!on_failure) continue;
        const bool changed = std::exchange(screen.geometry_changed, false);
        const auto now = std::chrono::steady_clock::now();
        if (!changed && now < next_check && !screen.paint_failed && wait != WAIT_FAILED) continue;
        next_check = now + std::chrono::milliseconds(250);
        // Windows need not broadcast a resolution change when adding a clone.
        const bool verify_paths = changed || now >= next_topology_check;
        if (verify_paths) {
          next_topology_check = now + std::chrono::seconds(1);
          pointer_check = check_pointer_isolation(pointers, touch_error, pen_error);
        }
        if (wait == WAIT_FAILED || !filtering.load() || screen.paint_failed || !on_user_desktop() ||
            !visible() || !pointer_check.error.empty() || (verify_paths && query_layout(capture_id, capture_path) != layout)) {
          BOOST_LOG(warning) << "Ending the stream after loss of privacy screen coverage";
          if (!pointer_check.error.empty()) BOOST_LOG(warning) << pointer_check.error;
          auto notify = std::exchange(on_failure, {});
          notify();
        }
        else {
          cursor.update();
          if (verify_paths && pointer_check.virtual_touch && !notified_virtual_touch) {
            if (!std::exchange(logged_virtual_touch, true)) {
              BOOST_LOG(warning) << "Privacy screen allowing VIRTUAL_DIGITIZER without touch isolation (RegisterPointerInputTarget error "
                                 << touch_error << "). Other applications can still inject touch input.";
            }
            // Retry on the next device check until video starts and the tray is free.
            notified_virtual_touch = try_notify_virtual_touch();
          }
        }
      }
    }

    struct worker_t {
      HANDLE leave = CreateEventW(nullptr, TRUE, FALSE, nullptr);
      std::thread thread;
      ~worker_t() {
        if (leave) SetEvent(leave);
        if (thread.joinable()) thread.join();
        if (leave) CloseHandle(leave);
      }
    };

    std::mutex worker_mutex;
    std::unique_ptr<worker_t> worker;
  }  // namespace

  std::expected<void, std::string>
  start(const std::string &capture_device_id, const std::filesystem::path &image_path, std::function<void()> on_failure) {
    std::lock_guard lock(worker_mutex);
    if (worker) return std::unexpected("A privacy artwork worker is already running.");
    if (capture_device_id.empty() || !on_failure) return std::unexpected("Missing privacy artwork capture device or failure handler.");
    auto next = std::make_unique<worker_t>();
    if (!next->leave) return std::unexpected("Could not create the privacy artwork shutdown event.");
    std::promise<std::expected<void, std::string>> ready;
    auto result = ready.get_future();
    try {
      next->thread = std::thread([leave = next->leave, on_failure = std::move(on_failure), started = std::move(ready),
                                   capture = capture_device_id, path = image_path]() mutable {
        bool acknowledged = false;
        try {
          auto error = present(leave, capture, path, on_failure, [&] {
            started.set_value({});
            acknowledged = true;
          });
          if (!acknowledged) started.set_value(std::unexpected(std::move(error)));
        }
        catch (const std::exception &ex) {
          BOOST_LOG(error) << "Privacy screen worker failed: " << ex.what();
          if (!acknowledged) started.set_value(std::unexpected("The privacy artwork worker failed during setup."));
          else if (on_failure) on_failure();
        }
      });
      if (auto started = result.get(); !started) return started;
    }
    catch (const std::exception &) {
      return std::unexpected("Could not start the privacy artwork worker.");
    }
    worker = std::move(next);
    return {};
  }

  void
  stop() {
    std::lock_guard lock(worker_mutex);
    worker.reset();
  }

  bool
  active() {
    return filtering.load(std::memory_order_relaxed);
  }
}  // namespace platf::privacy_screen
