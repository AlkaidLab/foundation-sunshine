/**
 * @file tools/x11_lookup_probe.cpp
 * @brief Exercise linux_x11::find_window_by_title() against a real X server.
 *
 * Manual integration probe (not part of the build):
 *
 *   Xvfb :99 -screen 0 1280x800x24 &
 *   DISPLAY=:99 xmessage -geometry 300x200+120+80 -title "Probe Target" hi &
 *   g++ -std=c++23 -O2 -I src/platform/linux tools/x11_lookup_probe.cpp \
 *     src/platform/linux/x11_window_lookup.cpp -o /tmp/x11_probe -lX11
 *   DISPLAY=:99 /tmp/x11_probe "Probe Target"
 *
 * Prints the matched window id and root-relative rectangle, or "not found".
 */
#include <cstdio>
#include <cstring>

#include <X11/Xlib.h>

#include "x11_window_lookup.h"

int
main(int argc, char **argv) {
  if (argc != 2) {
    std::fprintf(stderr, "usage: %s <window-title>\n", argv[0]);
    return 2;
  }

  Display *dpy = XOpenDisplay(nullptr);
  if (!dpy) {
    std::fprintf(stderr, "cannot open display\n");
    return 2;
  }

  const auto rect = linux_x11::find_window_by_title(dpy, argv[1]);
  if (!rect) {
    std::printf("not found: %s\n", argv[1]);
    XCloseDisplay(dpy);
    return 1;
  }

  std::printf("found id=0x%lx title=\"%s\" geometry=%dx%d+%d+%d\n",
              rect->id,
              linux_x11::window_title(dpy, rect->id).c_str(),
              rect->width, rect->height, rect->x, rect->y);
  XCloseDisplay(dpy);
  return 0;
}
