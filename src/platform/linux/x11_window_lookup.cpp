/**
 * @file src/platform/linux/x11_window_lookup.cpp
 */
#include "x11_window_lookup.h"

#include <vector>

#include "window_title_match.h"

namespace linux_x11 {
  std::string
  window_title(Display *dpy, Window window) {
    Atom net_name = XInternAtom(dpy, "_NET_WM_NAME", True);
    Atom utf8 = XInternAtom(dpy, "UTF8_STRING", False);

    Atom type {};
    int format {};
    unsigned long count {};
    unsigned long remaining {};
    unsigned char *data {};

    if (net_name != None &&
        XGetWindowProperty(dpy, window, net_name, 0, 1024, False, utf8, &type, &format, &count, &remaining, &data) == Success &&
        data != nullptr) {
      std::string title { reinterpret_cast<const char *>(data), count };
      XFree(data);
      data = nullptr;
      if (!title.empty()) {
        return title;
      }
    }

    Atom wm_name = XInternAtom(dpy, "WM_NAME", True);
    if (wm_name != None &&
        XGetWindowProperty(dpy, window, wm_name, 0, 1024, False, AnyPropertyType, &type, &format, &count, &remaining, &data) == Success &&
        data != nullptr) {
      std::string title { reinterpret_cast<const char *>(data), count };
      XFree(data);
      return title;
    }

    return {};
  }

  std::optional<window_rect_t>
  window_rect(Display *dpy, Window window) {
    XWindowAttributes attr {};
    if (!XGetWindowAttributes(dpy, window, &attr) || attr.map_state != IsViewable) {
      return std::nullopt;
    }

    int root_x = 0;
    int root_y = 0;
    Window child {};
    if (!XTranslateCoordinates(dpy, window, DefaultRootWindow(dpy), 0, 0, &root_x, &root_y, &child)) {
      return std::nullopt;
    }

    if (attr.width <= 0 || attr.height <= 0) {
      return std::nullopt;
    }

    return window_rect_t { window, root_x, root_y, attr.width, attr.height };
  }

  std::optional<window_rect_t>
  find_window_by_title(Display *dpy, const std::string &want) {
    std::vector<Window> candidates;

    Atom client_list = XInternAtom(dpy, "_NET_CLIENT_LIST", True);
    if (client_list != None) {
      Atom type {};
      int format {};
      unsigned long count {};
      unsigned long remaining {};
      unsigned char *data {};
      if (XGetWindowProperty(dpy, DefaultRootWindow(dpy), client_list, 0, 4096, False, AnyPropertyType, &type, &format, &count, &remaining, &data) == Success &&
          data != nullptr) {
        auto windows = reinterpret_cast<Window *>(data);
        candidates.assign(windows, windows + count);
        XFree(data);
      }
    }

    if (candidates.empty()) {
      Window root {};
      Window parent {};
      Window *children {};
      unsigned int count {};
      if (XQueryTree(dpy, DefaultRootWindow(dpy), &root, &parent, &children, &count) && children) {
        candidates.assign(children, children + count);
        XFree(children);
      }
    }

    std::optional<window_rect_t> best;
    int best_score = 0;
    for (const auto window : candidates) {
      if (window == DefaultRootWindow(dpy)) {
        continue;
      }
      const auto score = window_match::title_score(want, window_title(dpy, window));
      if (score <= best_score) {
        continue;
      }
      const auto rect = window_rect(dpy, window);
      if (!rect) {
        continue;
      }
      best = rect;
      best_score = score;
    }

    return best;
  }
}  // namespace linux_x11
