/**
 * @file src/launch_watch.h
 * @brief Local diagnostics for the serialized GameStream launch/resume path.
 */
#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <memory>

namespace launch_watch {
  using clock_t = std::chrono::steady_clock;
  using namespace std::chrono_literals;

  // Only the request thread publishes stages. Never keep request data or user strings.
  struct observer_t {
    virtual const char *change(const char *stage) = 0;

  protected:
    ~observer_t() = default;
  };
  inline thread_local observer_t *current = nullptr;

  inline const char *
  mark(const char *stage) {
    return current ? current->change(stage) : nullptr;
  }

  struct stage_t {
    const char *previous;
    explicit stage_t(const char *stage): previous(mark(stage)) {}
    ~stage_t() {
      if (previous) mark(previous);
    }
  };

  struct snapshot_t {
    std::uint64_t id;
    const char *operation;
    const char *stage;
    clock_t::time_point start;
    clock_t::time_point since;
    clock_t::time_point deadline;
    unsigned long tid;

    bool
    matches(const snapshot_t &other) const {
      return id == other.id && since == other.since && stage == other.stage;
    }
  };

  // One worker per server. No sampling, disk queries, logging or joins on the request path.
  class monitor_t final {
  public:
    // The worker can outlive shutdown. Sinks must own all dependencies.
    using sink_t = std::function<void(bool warning, const std::string &)>;
    explicit monitor_t(sink_t sink, std::chrono::milliseconds threshold = 2s,
                       std::chrono::milliseconds warning_after = 5s);
    ~monitor_t();

    class request_t {
    public:
      request_t(monitor_t &owner, const char *operation);
      ~request_t();
      request_t(const request_t &) = delete;

    private:
      monitor_t &owner;
    };

  private:
    struct worker_t;
    std::unique_ptr<worker_t> worker;
  };
  // Independent of the host logger, including its synchronous rotation lock.
  monitor_t::sink_t
  local_log(std::filesystem::path main_log, int min_level, std::filesystem::path state_file = {},
            std::filesystem::path credentials_file = {});
}  // namespace launch_watch
