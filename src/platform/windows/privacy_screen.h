#pragma once

#include <filesystem>
#include <functional>
#include <string>

namespace platf::privacy_screen {
  // Called after extending the desktop and selecting the VDD as the capture target.
  // Success means every other active output is covered and both input hooks are live.
  // On later coverage loss, on_failure must enqueue recovery on another thread.
  bool
  start(const std::string &vdd_device_id, const std::filesystem::path &image_path, std::function<void()> on_failure);

  // Releases the windows and hooks before returning. Safe to call repeatedly.
  void
  stop();

  // True while physical input is filtered. Remote HID must use SendInput then.
  bool
  active();
}  // namespace platf::privacy_screen
