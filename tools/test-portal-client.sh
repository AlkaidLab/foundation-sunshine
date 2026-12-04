#!/usr/bin/env bash
# Headless integration test for the org.freedesktop.portal.ScreenCast client.
#
# Starts a private session bus and tests/portal/stub_portal.cpp (so no desktop picker is
# involved), then runs tests/portal/portal_client_probe.cpp against it.
#
#   tools/test-portal-client.sh <portal_client_probe> <portal_stub>

set -euo pipefail

probe=${1:?usage: test-portal-client.sh <portal_client_probe> <portal_stub>}
stub=${2:?usage: test-portal-client.sh <portal_client_probe> <portal_stub>}

tmp=$(mktemp -d "${TMPDIR:-/tmp}/portal-client-test.XXXXXX")
daemon_pid=""
stub_pid=""

cleanup() {
  if [[ -n "$stub_pid" ]]; then kill "$stub_pid" 2>/dev/null || true; fi
  if [[ -n "$daemon_pid" ]]; then kill "$daemon_pid" 2>/dev/null || true; fi
  rm -rf "$tmp"
}
trap cleanup EXIT

chmod 700 "$tmp"
export XDG_RUNTIME_DIR="$tmp"
# sd_bus_open_user() prefers an explicit bus address over XDG_RUNTIME_DIR/bus; without this the
# stub and probe would land on the user's real session bus and fight the real portal for the name.
export DBUS_SESSION_BUS_ADDRESS="unix:path=$tmp/bus"
unset DBUS_STARTER_ADDRESS DBUS_STARTER_BUS_TYPE

dbus-daemon --session --address="unix:path=$tmp/bus" --fork --print-pid > "$tmp/dbus.pid"
daemon_pid=$(cat "$tmp/dbus.pid")

for _ in $(seq 1 50); do
  if [[ -S "$tmp/bus" ]]; then break; fi
  sleep 0.1
done
if [[ ! -S "$tmp/bus" ]]; then
  echo "FAIL: the private session bus did not come up" >&2
  exit 1
fi

"$stub" > "$tmp/stub.log" 2>&1 &
stub_pid=$!

for _ in $(seq 1 50); do
  if grep -q "stub: ready" "$tmp/stub.log" 2>/dev/null; then break; fi
  sleep 0.1
done
if ! grep -q "stub: ready" "$tmp/stub.log" 2>/dev/null; then
  echo "FAIL: the stub portal did not start" >&2
  cat "$tmp/stub.log" >&2
  exit 1
fi

"$probe"

# A portal that forgot the token: start_session() must fall back to a tokenless session.
kill "$stub_pid" 2>/dev/null || true
wait "$stub_pid" 2>/dev/null || true
stub_pid=""

STUB_PORTAL_REJECT_TOKEN=1 "$stub" > "$tmp/stub-fallback.log" 2>&1 &
stub_pid=$!
for _ in $(seq 1 50); do
  if grep -q "stub: ready" "$tmp/stub-fallback.log" 2>/dev/null; then break; fi
  sleep 0.1
done
if ! grep -q "stub: ready" "$tmp/stub-fallback.log" 2>/dev/null; then
  echo "FAIL: the fallback stub portal did not start" >&2
  cat "$tmp/stub-fallback.log" >&2
  exit 1
fi

PORTAL_PROBE_TOKEN_FALLBACK=1 "$probe"

# A session that dies right after Start must be observable, so the capture loop can end.
kill "$stub_pid" 2>/dev/null || true
wait "$stub_pid" 2>/dev/null || true
stub_pid=""

STUB_PORTAL_CLOSE_AFTER_START=1 "$stub" > "$tmp/stub-closed.log" 2>&1 &
stub_pid=$!
for _ in $(seq 1 50); do
  if grep -q "stub: ready" "$tmp/stub-closed.log" 2>/dev/null; then break; fi
  sleep 0.1
done
if ! grep -q "stub: ready" "$tmp/stub-closed.log" 2>/dev/null; then
  echo "FAIL: the closed-session stub portal did not start" >&2
  cat "$tmp/stub-closed.log" >&2
  exit 1
fi

PORTAL_PROBE_SESSION_CLOSED=1 "$probe"
