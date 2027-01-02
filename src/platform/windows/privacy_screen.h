#pragma once

#include <expected>
#include <filesystem>
#include <functional>
#include <string>

namespace platf::privacy_screen {
  // Called after the display settings for the captured output have been applied.
  // Success means every active output is covered by artwork excluded from capture,
  // and both input hooks are live. On later coverage loss, on_failure must enqueue
  // recovery on another thread.
  std::expected<void, std::string>
  start(const std::string &capture_device_id, const std::filesystem::path &image_path, std::function<void()> on_failure);

  // Releases the windows and hooks before returning. Safe to call repeatedly.
  void
  stop();

  // True while physical input is filtered. Remote HID must use SendInput then.
  bool
  active();
}  // namespace platf::privacy_screen
