/**
 * @file src/platform/linux/x11_output_lookup.cpp
 */
#include "x11_output_lookup.h"

#include <string>
#include <type_traits>
#include <utility>

#include <dlfcn.h>

#include <X11/extensions/Xrandr.h>

namespace linux_x11 {
  namespace rr {
    using GetScreenResources_t = XRRScreenResources *(*)(Display *, Window);
    using GetOutputInfo_t = XRROutputInfo *(*)(Display *, XRRScreenResources *, RROutput);
    using GetCrtcInfo_t = XRRCrtcInfo *(*)(Display *, XRRScreenResources *, RRCrtc);
    using FreeScreenResources_t = void (*)(XRRScreenResources *);
    using FreeOutputInfo_t = void (*)(XRROutputInfo *);
    using FreeCrtcInfo_t = void (*)(XRRCrtcInfo *);

    inline GetScreenResources_t GetScreenResources {};
    inline GetOutputInfo_t GetOutputInfo {};
    inline GetCrtcInfo_t GetCrtcInfo {};
    inline FreeScreenResources_t FreeScreenResources {};
    inline FreeOutputInfo_t FreeOutputInfo {};
    inline FreeCrtcInfo_t FreeCrtcInfo {};

    /** Load the handful of Xrandr entry points; false when unavailable. */
    inline bool
    load() {
      static bool tried = false;
      static bool ok = false;
      if (tried) {
        return ok;
      }
      tried = true;

      // dlopen rather than link: the rest of the X11 backend treats Xrandr as an
      // optional library, and this file is also built into a standalone probe.
      void *handle = dlopen("libXrandr.so.2", RTLD_NOW | RTLD_LOCAL);
      if (!handle) {
        handle = dlopen("libXrandr.so", RTLD_NOW | RTLD_LOCAL);
      }
      if (!handle) {
        return false;
      }

      auto bind = [handle](auto &slot, const char *name) {
        slot = reinterpret_cast<std::remove_reference_t<decltype(slot)>>(dlsym(handle, name));
        return slot != nullptr;
      };

      ok = bind(GetScreenResources, "XRRGetScreenResources") &&
           bind(GetOutputInfo, "XRRGetOutputInfo") &&
           bind(GetCrtcInfo, "XRRGetCrtcInfo") &&
           bind(FreeScreenResources, "XRRFreeScreenResources") &&
           bind(FreeOutputInfo, "XRRFreeOutputInfo") &&
           bind(FreeCrtcInfo, "XRRFreeCrtcInfo");
      return ok;
    }

    struct screen_res_t {
      XRRScreenResources *value {};

      screen_res_t() = default;
      explicit screen_res_t(XRRScreenResources *resources): value { resources } {}
      screen_res_t(const screen_res_t &) = delete;
      screen_res_t &operator=(const screen_res_t &) = delete;
      screen_res_t(screen_res_t &&other) noexcept: value { other.value } { other.value = nullptr; }
      screen_res_t &operator=(screen_res_t &&other) noexcept {
        std::swap(value, other.value);
        return *this;
      }
      ~screen_res_t() {
        if (value) {
          FreeScreenResources(value);
        }
      }
      explicit operator bool() const { return value != nullptr; }
      operator XRRScreenResources *() const { return value; }
      XRRScreenResources *operator->() const { return value; }
    };

    struct output_info_t {
      XRROutputInfo *value {};

      output_info_t() = default;
      explicit output_info_t(XRROutputInfo *info): value { info } {}
      output_info_t(const output_info_t &) = delete;
      output_info_t &operator=(const output_info_t &) = delete;
      output_info_t(output_info_t &&other) noexcept: value { other.value } { other.value = nullptr; }
      output_info_t &operator=(output_info_t &&other) noexcept {
        std::swap(value, other.value);
        return *this;
      }
      ~output_info_t() {
        if (value) {
          FreeOutputInfo(value);
        }
      }
      explicit operator bool() const { return value != nullptr; }
      XRROutputInfo *operator->() const { return value; }
    };

    struct crtc_info_t {
      XRRCrtcInfo *value {};

      crtc_info_t() = default;
      explicit crtc_info_t(XRRCrtcInfo *info): value { info } {}
      crtc_info_t(const crtc_info_t &) = delete;
      crtc_info_t &operator=(const crtc_info_t &) = delete;
      crtc_info_t(crtc_info_t &&other) noexcept: value { other.value } { other.value = nullptr; }
      crtc_info_t &operator=(crtc_info_t &&other) noexcept {
        std::swap(value, other.value);
        return *this;
      }
      ~crtc_info_t() {
        if (value) {
          FreeCrtcInfo(value);
        }
      }
      explicit operator bool() const { return value != nullptr; }
      XRRCrtcInfo *operator->() const { return value; }
    };
  }  // namespace rr

  std::optional<std::string>
  output_name_at(Display *dpy, int x, int y) {
    if (!rr::load()) {
      return std::nullopt;
    }

    rr::screen_res_t screen_res { rr::GetScreenResources(dpy, DefaultRootWindow(dpy)) };
    if (!screen_res) {
      return std::nullopt;
    }

    for (int i = 0; i < screen_res->ncrtc; ++i) {
      rr::crtc_info_t crtc { rr::GetCrtcInfo(dpy, screen_res, screen_res->crtcs[i]) };
      if (!crtc || !crtc->mode || crtc->noutput == 0) {
        continue;
      }
      if (x < crtc->x || x >= crtc->x + static_cast<int>(crtc->width) ||
          y < crtc->y || y >= crtc->y + static_cast<int>(crtc->height)) {
        continue;
      }

      for (int o = 0; o < crtc->noutput; ++o) {
        rr::output_info_t info { rr::GetOutputInfo(dpy, screen_res, crtc->outputs[o]) };
        if (info && info->name && info->name[0] != '\0') {
          return std::string { info->name };
        }
      }
    }

    return std::nullopt;
  }
}  // namespace linux_x11
