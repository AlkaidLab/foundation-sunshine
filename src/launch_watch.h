/**
 * @file src/launch_watch.h
 * @brief Local diagnostics for the serialized GameStream launch/resume path.
 */
#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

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
  };

  // One worker per server. No sampling, disk queries, logging or joins on the request path.
  class monitor_t final: public observer_t {
  public:
    using sink_t = std::function<void(const std::string &)>;
    explicit monitor_t(sink_t sink, std::chrono::milliseconds threshold = 2s,
                       std::chrono::milliseconds repeat = 5s);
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
    const char *change(const char *stage) override;
    void run();

    sink_t sink;
    const std::chrono::milliseconds threshold;
    const std::chrono::milliseconds repeat;
    std::mutex mutex;
    std::condition_variable wake;
    bool stopping = false;
    std::uint64_t sequence = 0;
    std::optional<snapshot_t> active;
    // Preserve the longest missed deadline if the request resumes before the worker.
    std::optional<snapshot_t> missed;
    clock_t::time_point finished;
    std::thread worker;
  };
}  // namespace launch_watch
