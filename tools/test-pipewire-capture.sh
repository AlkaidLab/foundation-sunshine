#!/usr/bin/env bash
# Headless integration test for the portal's PipeWire frame consumer.
#
# Starts a private PipeWire daemon (plus WirePlumber as its session manager) on a throwaway runtime
# dir and session bus, then runs tests/portal/pipewire_capture_probe.cpp. No portal and no desktop
# are involved: the probe exports its own driver stream and consumes it through capture_t.
#
#   tools/test-pipewire-capture.sh <pipewire_capture_probe>

set -euo pipefail

probe=${1:?usage: test-pipewire-capture.sh <pipewire_capture_probe>}

tmp=$(mktemp -d "${TMPDIR:-/tmp}/pipewire-capture-test.XXXXXX")
bus_pid=""
pipewire_pid=""
wireplumber_pid=""

cleanup() {
  if [[ -n "$wireplumber_pid" ]]; then kill "$wireplumber_pid" 2>/dev/null || true; fi
  if [[ -n "$pipewire_pid" ]]; then kill "$pipewire_pid" 2>/dev/null || true; fi
  if [[ -n "$bus_pid" ]]; then kill "$bus_pid" 2>/dev/null || true; fi
  rm -rf "$tmp"
}
trap cleanup EXIT

chmod 700 "$tmp"
export XDG_RUNTIME_DIR="$tmp"
export DBUS_SESSION_BUS_ADDRESS="unix:path=$tmp/bus"
unset DBUS_STARTER_ADDRESS DBUS_STARTER_BUS_TYPE

dbus-daemon --session --address="unix:path=$tmp/bus" --fork --print-pid > "$tmp/dbus.pid"
bus_pid=$(cat "$tmp/dbus.pid")

pipewire > "$tmp/pipewire.log" 2>&1 &
pipewire_pid=$!

for _ in $(seq 1 100); do
  if [[ -S "$tmp/pipewire-0" ]]; then break; fi
  sleep 0.1
done
if [[ ! -S "$tmp/pipewire-0" ]]; then
  echo "FAIL: the PipeWire daemon did not come up" >&2
  cat "$tmp/pipewire.log" >&2
  exit 1
fi

# Without a session manager nothing links two client streams together.
wireplumber > "$tmp/wireplumber.log" 2>&1 &
wireplumber_pid=$!
for _ in $(seq 1 100); do
  if grep -q "wireplumber" "$tmp/wireplumber.log" 2>/dev/null; then break; fi
  sleep 0.1
done
sleep 1

"$probe"
