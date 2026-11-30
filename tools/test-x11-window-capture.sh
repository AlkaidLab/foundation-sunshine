#!/usr/bin/env bash
# Integration check for the X11 window lookup used by capture_target=window.
#
# Starts a headless Xvfb, maps a titled window, and asserts that
# linux_x11::find_window_by_title() returns its rectangle. Needs Xvfb, xmessage
# and (unless a prebuilt probe is passed) libX11 headers. It does not touch a
# running desktop, so it is safe on machines without one.
#
#   ./tools/test-x11-window-capture.sh [prebuilt-probe]
#
# ctest passes the binary it built; standalone runs compile it here.
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
work="$(mktemp -d)"
probe="${1:-}"

cleanup() {
  kill "${xvfb_pid:-}" "${msg_pid:-}" 2>/dev/null || true
  wait 2>/dev/null || true
  rm -rf "$work"
}
trap cleanup EXIT

if [[ -z "$probe" ]]; then
  probe="$work/x11_probe"
  g++ -std=c++23 -O2 -I "$root/src/platform/linux" \
    "$root/tools/x11_lookup_probe.cpp" "$root/src/platform/linux/x11_window_lookup.cpp" \
    "$root/src/platform/linux/x11_output_lookup.cpp" \
    -o "$probe" -lX11 -ldl
fi

# Pick a display number whose lock file is free.
display_num="${DISPLAY_NUM:-}"
if [[ -z "$display_num" ]]; then
  for n in $(seq 90 120); do
    [[ -e "/tmp/.X${n}-lock" ]] || { display_num="$n"; break; }
  done
fi
display=":${display_num}"

Xvfb "$display" -screen 0 1280x800x24 >"$work/xvfb.log" 2>&1 &
xvfb_pid=$!
for _ in $(seq 100); do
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

# Whole-desktop capture resolves the RandR output at the root origin for HDR.
out="$(DISPLAY="$display" "$probe" --output)"
echo "$out"
grep -Eq '^output=screen$' <<<"$out"

if DISPLAY="$display" "$probe" "No Such Window" >/dev/null; then
  echo "unexpected match for a nonexistent title" >&2
  exit 1
fi

echo "x11 window lookup: ok"
