/**
 * @file src/launch_watch.cpp
 * @brief Report stalled startup stages without holding up the request.
 */
#include "launch_watch.h"

#include <sstream>
#include <utility>

#ifdef _WIN32
#include "system_load.h"
#include <windows.h>
#include <pdh.h>
#include <pdhmsg.h>
#endif

namespace launch_watch {
  namespace {
    auto
    ms(clock_t::duration duration) {
      return std::chrono::duration_cast<std::chrono::milliseconds>(duration).count();
    }

#ifdef _WIN32
    std::uint64_t
    ticks(FILETIME time) {
      return (std::uint64_t(time.dwHighDateTime) << 32) | time.dwLowDateTime;
    }

    struct counters_t {
      std::optional<system_load::cpu_times_t> cpu;
      std::optional<std::uint64_t> thread;

      explicit counters_t(DWORD tid) {
        FILETIME idle, kernel, user, created, exited;
        if (GetSystemTimes(&idle, &kernel, &user)) {
          cpu = system_load::cpu_times_t { ticks(idle), ticks(kernel), ticks(user) };
        }
        if (auto handle = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, tid)) {
          if (GetThreadTimes(handle, &created, &exited, &kernel, &user)) {
            thread = ticks(kernel) + ticks(user);
          }
          CloseHandle(handle);
        }
      }
    };

    struct sampler_t {
      PDH_HQUERY query = nullptr;
      PDH_HCOUNTER disk = nullptr;
      std::optional<counters_t> previous;
      clock_t::time_point sampled;

      ~sampler_t() {
        if (query) PdhCloseQuery(query);
      }

      void sample(unsigned long tid, std::ostream *out) {
        const auto now = clock_t::now();
        counters_t next(tid);
        if (out) {
          *out << " tid=" << tid;
          if (previous) {
            *out << " sample_ms=" << ms(now - sampled);
            if (previous->cpu && next.cpu) {
              if (auto cpu = system_load::cpu_percent_from_times(*previous->cpu, *next.cpu)) {
                *out << " host_cpu_pct=" << int(*cpu);
              }
            }
            if (previous->thread && next.thread && *next.thread >= *previous->thread) {
              *out << " request_cpu_ms=" << (*next.thread - *previous->thread) / 10000;
            }
          }
          MEMORYSTATUSEX mem {};
          mem.dwLength = sizeof(mem);
          if (GlobalMemoryStatusEx(&mem)) {
            *out << " memory_pct=" << mem.dwMemoryLoad << " available_mb=" << mem.ullAvailPhys / 1048576;
          }
        }
        previous = next;
        sampled = now;

        // PDH rate counters need a baseline. Missing counters must not look like zero latency.
        if (!query && PdhOpenQueryW(nullptr, 0, &query) == ERROR_SUCCESS) {
          if (PdhAddEnglishCounterW(query, L"\\PhysicalDisk(_Total)\\Avg. Disk sec/Transfer", 0, &disk) != ERROR_SUCCESS) {
            disk = nullptr;
          }
        }
        PDH_FMT_COUNTERVALUE value {};
        if (disk && PdhCollectQueryData(query) == ERROR_SUCCESS && out &&
            PdhGetFormattedCounterValue(disk, PDH_FMT_DOUBLE, nullptr, &value) == ERROR_SUCCESS &&
            (value.CStatus == PDH_CSTATUS_VALID_DATA || value.CStatus == PDH_CSTATUS_NEW_DATA)) {
          *out << " disk_avg_ms=" << value.doubleValue * 1000;
        }
      }
    };
#else
    struct sampler_t {
      void sample(unsigned long, std::ostream *) {}
    };
#endif
  }  // namespace

  monitor_t::monitor_t(sink_t sink, std::chrono::milliseconds threshold, std::chrono::milliseconds repeat):
      sink(std::move(sink)), threshold(threshold), repeat(repeat) {
    try {
      worker = std::thread([this] { run(); });
    } catch (const std::system_error &) {
      this->sink("Launch watch unavailable: could not start worker");
    }
  }

  monitor_t::~monitor_t() {
    {
      std::lock_guard lock(mutex);
      stopping = true;
    }
    wake.notify_one();
    if (worker.joinable()) worker.join();
  }

  monitor_t::request_t::request_t(monitor_t &owner, const char *operation): owner(owner) {
    std::lock_guard lock(owner.mutex);
    const auto now = clock_t::now();
    unsigned long tid = 0;
#ifdef _WIN32
    tid = GetCurrentThreadId();
#endif
    owner.active = snapshot_t { ++owner.sequence, operation, "request", now, now, now + owner.threshold, tid };
    current = &owner;
    owner.wake.notify_one();
  }

  monitor_t::request_t::~request_t() {
    current = nullptr;
    owner.change(nullptr);
  }

  const char *
  monitor_t::change(const char *stage) {
    std::lock_guard lock(mutex);
    const auto now = clock_t::now();
    auto &s = *active;
    const auto old = s.stage;
    if (now >= s.deadline && (!missed || now - s.deadline > finished - missed->deadline)) {
      missed = s;
      finished = now;
    }
    if (stage) {
      s.stage = stage;
      s.since = now;
      s.deadline = now + threshold;
    } else {
      active.reset();
    }
    wake.notify_one();
    return old;
  }

  void
  monitor_t::run() {
    std::optional<sampler_t> sampler;
    std::uint64_t sampled_id = 0;
    clock_t::duration baseline_time {};
    std::unique_lock lock(mutex);
    while (!stopping || missed) {
      if (!missed && !active) {
        wake.wait(lock);
        continue;
      }
      const bool ended = missed.has_value();
      const auto s = ended ? *missed : *active;
      const auto now = ended ? finished : clock_t::now();
      if (!ended && now < s.deadline) {
        if (sampled_id != s.id) {
          // Skip the PDH setup entirely for quick requests.
          const auto baseline = s.start + threshold / 4;
          if (now < baseline) {
            wake.wait_until(lock, baseline);
            continue;
          }
          sampled_id = s.id;
          lock.unlock();
          sampler.emplace().sample(s.tid, nullptr);
          baseline_time = clock_t::now() - now;
          lock.lock();
        } else {
          wake.wait_until(lock, s.deadline);
        }
        continue;
      }
      if (ended) {
        missed.reset();
      } else {
        active->deadline = now + repeat;
      }
      lock.unlock();
      try {
        std::ostringstream out;
        out << "Launch watch id=" << s.id << " op=" << s.operation << " stage=" << s.stage
            << " stage_ms=" << ms(now - s.since) << " total_ms=" << ms(now - s.start)
            << " late_ms=" << ms(now - s.deadline) << " state=" << (ended ? "ended_before_sample" : "pending");
        if (sampled_id == s.id) out << " baseline_ms=" << ms(baseline_time);
        if (!ended) {
          if (sampled_id != s.id) {
            sampled_id = s.id;
            baseline_time = {};
            sampler.emplace();
          }
          sampler->sample(s.tid, &out);
          out << " probe_ms=" << ms(clock_t::now() - now);
        }
        sink(out.str());
      } catch (...) {
        // Diagnostics must not terminate the host.
      }
      lock.lock();
    }
  }
}  // namespace launch_watch
