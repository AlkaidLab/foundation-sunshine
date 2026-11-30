/**
 * @file tests/portal/portal_client_probe.cpp
 * @brief Exercises platf::linux_portal::screencast_t against tests/portal/stub_portal.cpp.
 *
 * Run through tools/test-portal-client.sh, which owns the private session bus and the stub.
 */

#include <unistd.h>

#include <cstdio>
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

  if (!client->select_sources(source::monitor | source::window, cursor::embedded, true, &error)) {
    std::printf("FAIL select_sources: %s\n", error.c_str());
    return 1;
  }
  if (client->session_handle() != session) {
    std::printf("FAIL select_sources changed the session\n");
    return 1;
  }
  std::printf("ok select_sources\n");

  const auto streams = client->start(false, &error);
  if (!streams) {
    std::printf("FAIL start: %s\n", error.c_str());
    return 1;
  }
  if (streams->size() != 1 || (*streams)[0].pipewire_node != 42 || (*streams)[0].width != 1920 ||
      (*streams)[0].height != 1080 || (*streams)[0].source_type != source::monitor) {
    std::printf("FAIL start returned an unexpected stream set\n");
    return 1;
  }
  std::printf("ok start node=%u %dx%d\n", (*streams)[0].pipewire_node, (*streams)[0].width,
    (*streams)[0].height);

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
