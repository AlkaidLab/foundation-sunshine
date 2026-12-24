/**
 * @file src/encoder_probe_guard.h
 * @brief Remembers which encoder was being probed when the process ended, so the next start does not walk into the same crash.
 */
#pragma once

#include <atomic>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <system_error>

namespace encoder_probe_guard {

  inline constexpr const char *FILE_NAME = "encoder_probe_guard.txt";

  /// Set once an exit was asked for. The start's probe runs on a thread of its own, and at the end of the process a probe still inside the graphics driver does not hold the exit: it is let go of.
  /// That is not a crash, and the marker must not say it was: the service starts the core again at the logoff of a restart, the shutdown ends that start inside its probe, and the start after
  /// the reboot would skip the encoder for its whole run.
  inline std::atomic<bool> exit_asked { false };

  /// The marker is written by the probe thread and removed by the main thread at the exit. One mutex keeps "check the exit, write" and "set the exit, remove" from interleaving, so that
  /// a probe thread that is never scheduled again after it has written (the exit does not wait for it for more than a few seconds) cannot leave a marker behind the exit.
  inline std::mutex marker_mutex;

  /// Whether the marker file was written by a probe of this process. The exit only removes such a marker; one left by a previous process for a crash stays for the next start.
  inline bool marker_belongs_to_this_process { false };

  inline std::filesystem::path
  marker_path(const std::filesystem::path &dir) {
    return dir / FILE_NAME;
  }

  /**
   * @brief The encoder the previous process was inside of when it ended, and forget it ("" when there is none).
   *
   * The probe loads the graphics driver's encoder, capture and shader code. When that code crashes (a crash report from a start-up loop ended inside the
   * NVIDIA driver 1.3 s after the start, 29 starts in a row; another inside the AMD runtime 5 s after the start), the service starts the core again and the
   * same probe runs into the same crash. The marker is written when a probe starts and removed when it ends, so a process that died in between leaves it
   * behind: the next start skips that one encoder (the others still run) and the stale marker is gone, so the encoder is tried again at the start after.
   */
  inline std::string
  take_interrupted(const std::filesystem::path &dir) {
    std::lock_guard lock { marker_mutex };
    const auto path = marker_path(dir);
    std::string name;
    {
      std::ifstream in { path };
      if (in) std::getline(in, name);
    }
    while (!name.empty() && (name.back() == '\r' || name.back() == ' ')) name.pop_back();
    if (name.size() > 64) name.clear();
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    marker_belongs_to_this_process = false;
    return name;
  }

  /**
   * @brief Whether the probe of @p encoder is to be skipped because the previous process ended inside it.
   * A person who asked for this encoder (@p configured), and a check the person started (@p user_check), are not held back.
   */
  inline bool
  should_skip(const std::string &interrupted, const std::string &encoder, const std::string &configured, bool user_check) {
    return !user_check && !interrupted.empty() && interrupted == encoder && configured != encoder;
  }

  /** Remove the marker written by this process (caller holds marker_mutex). Keep the ownership when removal fails so a later cleanup can retry. */
  inline void
  clear_marker(const std::filesystem::path &dir) {
    std::error_code ec;
    std::filesystem::remove(marker_path(dir), ec);
    if (!ec) marker_belongs_to_this_process = false;
  }

  /** The probe ended: remove the marker if this process wrote it. */
  inline void
  leave(const std::filesystem::path &dir) {
    std::lock_guard lock { marker_mutex };
    if (marker_belongs_to_this_process) clear_marker(dir);
  }

  /** The probe of @p name starts: write the marker (best effort, a probe never fails because of it). A probe that starts after the exit was asked for writes none. */
  inline void
  enter(const std::filesystem::path &dir, const std::string &name) {
    std::lock_guard lock { marker_mutex };
    if (exit_asked.load(std::memory_order_acquire)) return;
    std::error_code ignored;
    std::filesystem::create_directories(dir, ignored);
    std::ofstream out { marker_path(dir), std::ios::trunc };
    if (out) {
      out << name << '\n';
      marker_belongs_to_this_process = true;
    }
  }

  /** The exit was asked for: forget the marker of a probe that is running now, and write none for a probe that starts from here on. A marker left by a previous process is not removed. */
  inline void
  note_exit_requested(const std::filesystem::path &dir) {
    std::lock_guard lock { marker_mutex };
    exit_asked.store(true, std::memory_order_release);
    if (marker_belongs_to_this_process) clear_marker(dir);
  }

  /** The exit of a process happens once; a test binary that checked it starts the next test from the state of a fresh process. */
  inline void
  reset_for_tests() {
    std::lock_guard lock { marker_mutex };
    exit_asked.store(false, std::memory_order_release);
    marker_belongs_to_this_process = false;
  }

  /** Marks a probe for the length of the scope. */
  class scope_t {
  public:
    scope_t(std::filesystem::path dir, const std::string &name):
        dir_ { std::move(dir) } {
      enter(dir_, name);
    }

    ~scope_t() {
      leave(dir_);
    }

    scope_t(const scope_t &) = delete;
    scope_t &
    operator=(const scope_t &) = delete;

  private:
    std::filesystem::path dir_;
  };

}  // namespace encoder_probe_guard
