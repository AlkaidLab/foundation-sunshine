#!/usr/bin/env bash
# Integration check for the X11 window lookup used by capture_target=window.
#
# Starts a headless Xvfb, maps a titled window, and asserts that
# linux_x11::find_window_by_title() returns its rectangle. Requires Xvfb,
# xmessage and libX11 headers; it does not need a running desktop and is
# therefore safe on CI-less machines.
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
display_num="${DISPLAY_NUM:-99}"
display=":${display_num}"
work="$(mktemp -d)"
probe="$work/x11_probe"

cleanup() {
  kill "${xvfb_pid:-}" "${msg_pid:-}" 2>/dev/null || true
  rm -rf "$work"
}
trap cleanup EXIT

g++ -std=c++23 -O2 -I "$root/src/platform/linux" \
  "$root/tools/x11_lookup_probe.cpp" "$root/src/platform/linux/x11_window_lookup.cpp" \
  -o "$probe" -lX11

Xvfb "$display" -screen 0 1280x800x24 >"$work/xvfb.log" 2>&1 &
xvfb_pid=$!
for _ in $(seq 50); do
  DISPLAY="$display" xdpyinfo >/dev/null 2>&1 && break
  sleep 0.1
done

DISPLAY="$display" xmessage -geometry 300x200+120+80 -title "Probe Target" hello >/dev/null 2>&1 &
msg_pid=$!
sleep 1

out="$(DISPLAY="$display" "$probe" "Probe Target")"
echo "$out"
grep -q 'title="Probe Target"' <<<"$out"
# xmessage adds a 1px border, so accept the nominal position plus a pixel.
grep -Eq 'geometry=300x200\+12[01]\+8[01]' <<<"$out"

# Case-insensitive substring matching, as display_wgc.cpp's scorer does.
DISPLAY="$display" "$probe" "probe" >/dev/null

if DISPLAY="$display" "$probe" "No Such Window" >/dev/null; then
  echo "unexpected match for a nonexistent title" >&2
  exit 1
fi

echo "x11 window lookup: ok"
