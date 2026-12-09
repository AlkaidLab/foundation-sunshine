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
#include "src/globals.h"
#include "src/logging.h"
#include "src/sparxie/platform.h"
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

    bool
    pointer_devices_covered(detail::pointer_redirections_t redirected) {
      if (redirected.touch && redirected.pen) return true;
      UINT32 count {};
      if (!GetPointerDevices(&count, nullptr)) return false;
      if (!count) return true;
      std::vector<POINTER_DEVICE_INFO> devices(count);
      if (!GetPointerDevices(&count, devices.data())) return false;
      return std::all_of(devices.begin(), devices.begin() + count, [&](const auto &device) {
        return redirected.covers(device.pointerDeviceType);
      });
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
    void
    present(HANDLE leave, const std::string &capture_id, const std::filesystem::path &path, std::function<void()> &on_failure,
            const std::function<void()> &acknowledge) {
      if (!on_user_desktop() || !SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) return;
      std::string capture_path;
      const auto layout = query_layout(capture_id, capture_path);
      if (!layout) return;
      screen_t screen;
      screen.image = load_picture(path);
      if (screen.image.px.empty()) {
        BOOST_LOG(warning) << "Failed to load the privacy screen artwork";
        return;
      }

      WNDCLASSW wc {};
      wc.lpfnWndProc = window_proc;
      wc.hInstance = GetModuleHandleW(nullptr);
      wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
      wc.lpszClassName = window_class;
      if (!RegisterClassW(&wc)) return;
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
        if (!window) return;
        windows.push_back(window);
        if (!SetLayeredWindowAttributes(window, 0, 255, LWA_ALPHA)) return;
        if (!SetWindowDisplayAffinity(window, WDA_EXCLUDEFROMCAPTURE)) {
          BOOST_LOG(warning) << "Windows cannot exclude the privacy artwork from capture; Windows 10 2004 or later is required";
          return;
        }
        if (!SetWindowPos(window, HWND_TOPMOST, left, top, right - left, bottom - top, SWP_SHOWWINDOW | SWP_NOACTIVATE) ||
            !UpdateWindow(window)) return;
      }

      // Sunshine's own injected pointers bypass its redirection target.
      // Windows releases both redirections when the owning window is destroyed.
      // Register for hardware changes before checking for unprotected devices.
      HWND input_sink = windows.front();
      const detail::pointer_redirections_t pointers {
        RegisterPointerInputTarget(input_sink, PT_TOUCH) != FALSE,
        RegisterPointerInputTarget(input_sink, PT_PEN) != FALSE
      };
      if ((!pointers.touch || !pointers.pen) && !RegisterPointerDeviceNotifications(input_sink, FALSE)) return;
      if (!pointer_devices_covered(pointers)) {
        BOOST_LOG(warning) << "Cannot isolate local touch or pen input for the privacy screen";
        return;
      }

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
      if (screen.paint_failed || !visible() || !on_user_desktop() || query_layout(capture_id, capture_path) != layout) return;
      std::promise<bool> input_ready;
      auto installed = input_ready.get_future();
      std::thread input_thread(filter_input, leave, std::move(input_ready));
      auto join_input = util::fail_guard([&] {
        SetEvent(leave);
        input_thread.join();
      });
      if (!installed.get()) return;
      if (!SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED)) return;
      auto allow_sleep = util::fail_guard([] { SetThreadExecutionState(ES_CONTINUOUS); });
      cursor_guard_t cursor { layout->capture };
      cursor.update();
      acknowledge();

      // The periodic check also notices secure-desktop transitions (e.g. Ctrl+Alt+Del).
      // A user-mode window and its input hooks belong only to the ordinary desktop.
      auto next_check = std::chrono::steady_clock::now();
      auto next_topology_check = next_check;
      for (;;) {
        auto wait = MsgWaitForMultipleObjects(1, &leave, FALSE, 250, QS_ALLINPUT);
        if (wait == WAIT_OBJECT_0) return;
        MSG msg {};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        if (!on_failure) continue;
        const bool changed = std::exchange(screen.geometry_changed, false);
        const auto now = std::chrono::steady_clock::now();
        if (!changed && now < next_check && !screen.paint_failed && wait != WAIT_FAILED) continue;
        next_check = now + std::chrono::milliseconds(250);
        // Windows need not broadcast a resolution change when adding a clone.
        const bool verify_paths = changed || now >= next_topology_check;
        if (verify_paths) next_topology_check = now + std::chrono::seconds(1);
        if (wait == WAIT_FAILED || !filtering.load() || screen.paint_failed || !on_user_desktop() ||
            !visible() || (verify_paths && (!pointer_devices_covered(pointers) || query_layout(capture_id, capture_path) != layout))) {
          BOOST_LOG(warning) << "Ending the stream after loss of privacy screen coverage";
          auto notify = std::exchange(on_failure, {});
          notify();
        }
        else {
          cursor.update();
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

  bool
  start(const std::string &capture_device_id, const std::filesystem::path &image_path, std::function<void()> on_failure) {
    std::lock_guard lock(worker_mutex);
    if (worker || capture_device_id.empty() || !on_failure) return false;
    auto next = std::make_unique<worker_t>();
    if (!next->leave) return false;
    std::promise<bool> ready;
    auto result = ready.get_future();
    try {
      next->thread = std::thread([leave = next->leave, on_failure = std::move(on_failure), started = std::move(ready),
                                   capture = capture_device_id, path = image_path]() mutable {
        bool acknowledged = false;
        try {
          present(leave, capture, path, on_failure, [&] {
            started.set_value(true);
            acknowledged = true;
          });
        }
        catch (const std::exception &ex) {
          BOOST_LOG(error) << "Privacy screen worker failed: " << ex.what();
          if (acknowledged && on_failure) on_failure();
        }
        if (!acknowledged) started.set_value(false);
      });
      if (!result.get()) return false;
    }
    catch (const std::exception &) {
      return false;
    }
    worker = std::move(next);
    return true;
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
