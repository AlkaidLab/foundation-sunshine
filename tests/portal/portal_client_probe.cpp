/**
 * @file tests/portal/portal_client_probe.cpp
 * @brief Exercises platf::linux_portal::screencast_t against tests/portal/stub_portal.cpp.
 *
 * Run through tools/test-portal-client.sh, which owns the private session bus and the stub.
 */

#include <unistd.h>

#include <cstdio>
#include <chrono>
#include <cstdlib>
#include <string>

#include "src/platform/linux/portal_screencast.h"

using namespace platf::linux_portal;

namespace {

  bool
  fail(const std::string &what) {
    std::printf("FAIL %s\n", what.c_str());
    return false;
  }

}  // namespace

int
main() {
  std::string error;

  // STUB_PORTAL_CLOSE_AFTER_START makes the stub end the session right after Start, which the
  // client has to observe instead of consuming a dead PipeWire node forever.
  if (std::getenv("PORTAL_PROBE_SESSION_CLOSED")) {
    auto client = screencast_t::open(&error);
    if (!client) {
      std::printf("FAIL open: %s\n", error.c_str());
      return 1;
    }
    if (!client->create_session(&error) ||
        !client->select_sources(source::monitor, cursor::embedded, false, {}, 0, &error)) {
      std::printf("FAIL session setup: %s\n", error.c_str());
      return 1;
    }
    if (!client->start(&error)) {
      std::printf("FAIL start: %s\n", error.c_str());
      return 1;
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline && !client->session_closed()) {
      usleep(50 * 1000);
    }
    if (!client->session_closed()) {
      std::printf("FAIL the client did not observe the closed session\n");
      return 1;
    }
    std::printf("ok session closed\n");
    return 0;
  }

  // The stub refuses any restore token when STUB_PORTAL_REJECT_TOKEN is set, which is how a portal
  // that forgot the source behaves. start_session() must then retry without the token.
  if (std::getenv("PORTAL_PROBE_TOKEN_FALLBACK")) {
    auto fallback = screencast_t::open(&error);
    if (!fallback) {
      std::printf("FAIL open: %s\n", error.c_str());
      return 1;
    }
    std::string used_token;
    const auto started = fallback->start_session(source::monitor, cursor::embedded, false,
      "stale-restore-token", 2, &used_token, &error);
    if (!started) {
      std::printf("FAIL fallback start_session: %s\n", error.c_str());
      return 1;
    }
    if (!used_token.empty()) {
      std::printf("FAIL fallback reported used_token '%s'\n", used_token.c_str());
      return 1;
    }
    std::printf("ok token fallback node=%u\n", started->streams.front().pipewire_node);
    return 0;
  }

  auto client = screencast_t::open(&error);
  if (!client) {
    std::printf("FAIL open: %s\n", error.c_str());
    return 1;
  }
  std::printf("ok open\n");

  const auto caps = client->capabilities(&error);
  if (!caps) {
    return fail("capabilities: " + error) ? 0 : 1;
  }
  if (caps->version != 6 || caps->source_types != (source::monitor | source::window) ||
      caps->cursor_modes != (cursor::hidden | cursor::embedded | cursor::metadata)) {
    std::printf("FAIL capabilities version=%u sources=%u cursors=%u\n", caps->version,
      caps->source_types, caps->cursor_modes);
    return 1;
  }
  std::printf("ok capabilities version=%u sources=%u cursors=%u\n", caps->version,
    caps->source_types, caps->cursor_modes);

  if (!client->create_session(&error)) {
    std::printf("FAIL create_session: %s\n", error.c_str());
    return 1;
  }
  const std::string session = client->session_handle();
  if (session.rfind("/org/freedesktop/portal/desktop/session/", 0) != 0) {
    std::printf("FAIL session handle %s\n", session.c_str());
    return 1;
  }
  std::printf("ok create_session %s\n", session.c_str());

  // The stub echoes whatever token it was given, so passing a known one proves both directions:
  // restore_token reaches the portal and Start's token reaches the caller.
  const std::string restore_token = "probe-restore-token";
  if (!client->select_sources(source::monitor | source::window, cursor::embedded, true, restore_token, 2, &error)) {
    std::printf("FAIL select_sources: %s\n", error.c_str());
    return 1;
  }
  if (client->session_handle() != session) {
    std::printf("FAIL select_sources changed the session\n");
    return 1;
  }
  std::printf("ok select_sources\n");

  const auto started = client->start(&error);
  if (!started) {
    std::printf("FAIL start: %s\n", error.c_str());
    return 1;
  }
  if (started->streams.size() != 1 || started->streams[0].pipewire_node != 42 || started->streams[0].width != 1920 ||
      started->streams[0].height != 1080 || started->streams[0].source_type != source::monitor) {
    std::printf("FAIL start returned an unexpected stream set\n");
    return 1;
  }
  if (started->restore_token != restore_token) {
    std::printf("FAIL start returned restore_token '%s'\n", started->restore_token.c_str());
    return 1;
  }
  std::printf("ok start node=%u %dx%d restore_token=%s\n", started->streams[0].pipewire_node,
    started->streams[0].width, started->streams[0].height, started->restore_token.c_str());

  const int remote_fd = client->open_pipewire_remote(&error);
  if (remote_fd < 0) {
    std::printf("FAIL open_pipewire_remote: %s\n", error.c_str());
    return 1;
  }
  char marker = 0;
  if (read(remote_fd, &marker, 1) != 1 || marker != 'x') {
    std::printf("FAIL the PipeWire remote fd did not carry the stub's marker\n");
    close(remote_fd);
    return 1;
  }
  close(remote_fd);
  std::printf("ok open_pipewire_remote fd=%d\n", remote_fd);

  client->close();
  if (!client->session_handle().empty()) {
    std::printf("FAIL close did not drop the session handle\n");
    return 1;
  }
  std::printf("ok close\n");

  return 0;
}
