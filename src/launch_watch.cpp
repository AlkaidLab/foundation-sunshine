/**
 * @file src/launch_watch.cpp
 * @brief Report stalled startup stages without holding up the request.
 */
#include "launch_watch.h"
#include "background_probe.h"

#include <cerrno>
#include <cstdio>
#include <string_view>
#include <ctime>
#include <sstream>
#include <utility>

#ifdef _WIN32
#include "system_load.h"
#include <windows.h>
#include <pdh.h>
#include <pdhmsg.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace launch_watch {
  namespace {
    // Never truncate through a link or open a pipe as a log. Check the opened
    // file itself so a path replacement cannot redirect the size reset.
    void
    append_line(const std::filesystem::path &path, const std::string &line) {
      constexpr std::size_t limit = 1024 * 1024;
      constexpr std::string_view header = "# Sunshine Launch Watch v1\n";
      if (line.size() > limit - header.size()) return;
      char prefix[header.size()] {};
#ifdef _WIN32
      const auto file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
      if (file == INVALID_HANDLE_VALUE) return;
      const bool created = GetLastError() != ERROR_ALREADY_EXISTS;
      BY_HANDLE_FILE_INFORMATION info {};
      LARGE_INTEGER size {};
      DWORD count = 0;
      if (GetFileType(file) == FILE_TYPE_DISK && GetFileInformationByHandle(file, &info) &&
          !(info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) &&
          info.nNumberOfLinks == 1 && GetFileSizeEx(file, &size) &&
          (created || (ReadFile(file, prefix, sizeof(prefix), &count, nullptr) &&
                       count == sizeof(prefix) && std::string_view(prefix, sizeof(prefix)) == header))) {
        const bool reset = created || size.QuadPart > static_cast<LONGLONG>(limit - line.size());
        if (SetFilePointerEx(file, {}, nullptr, reset ? FILE_BEGIN : FILE_END) &&
            (!reset || (SetEndOfFile(file) && WriteFile(file, header.data(), sizeof(prefix), &count, nullptr) &&
                        count == sizeof(prefix)))) {
          WriteFile(file, line.data(), static_cast<DWORD>(line.size()), &count, nullptr);
        }
      }
      CloseHandle(file);
#else
      constexpr int flags = O_RDWR | O_APPEND | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
      int file = ::open(path.c_str(), flags | O_CREAT | O_EXCL, 0600);
      const bool created = file >= 0;
      if (!created && errno == EEXIST) file = ::open(path.c_str(), flags);
      if (file < 0) return;
      struct stat info {};
      constexpr auto length = static_cast<ssize_t>(header.size());
      if (::fstat(file, &info) == 0 && S_ISREG(info.st_mode) && info.st_nlink == 1 &&
          (created || (::pread(file, prefix, sizeof(prefix), 0) == length &&
                       std::string_view(prefix, sizeof(prefix)) == header))) {
        const bool reset = created || info.st_size > static_cast<off_t>(limit - line.size());
        if (!reset || (::ftruncate(file, 0) == 0 && ::write(file, header.data(), header.size()) == length)) {
          const auto written = ::write(file, line.data(), line.size());
          (void) written;
        }
      }
      ::close(file);
#endif
    }

    bool
    conflicts_with_state(const std::filesystem::path &path, const std::filesystem::path &state) {
      if (state.empty()) return false;
      namespace fs = std::filesystem;
      std::error_code ec;
      const auto candidate = fs::weakly_canonical(fs::absolute(path), ec);
      if (ec) return true;
      const auto reserved = fs::weakly_canonical(fs::absolute(state), ec);
      if (ec) return true;
#ifdef _WIN32
      const auto result = CompareStringOrdinal(candidate.c_str(), -1, reserved.c_str(), -1, TRUE);
      return result == 0 || result == CSTR_EQUAL;
#else
      return candidate == reserved;
#endif
    }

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

  monitor_t::sink_t
  local_log(std::filesystem::path main_log, int min_level, std::filesystem::path state_file) {
    main_log += ".launch-watch";
    return [path = std::move(main_log), state = std::move(state_file), min_level](bool warning, const std::string &message) {
      if ((warning ? 3 : 2) < min_level) return;
      const auto now = std::chrono::system_clock::now();
      const auto seconds = std::chrono::floor<std::chrono::seconds>(now);
      const auto time = std::chrono::system_clock::to_time_t(seconds);
      std::tm local {};
#ifdef _WIN32
      if (localtime_s(&local, &time) != 0) return;
#else
      if (!localtime_r(&time, &local)) return;
#endif
      char prefix[64];
      std::snprintf(prefix, sizeof(prefix), "[%04d-%02d-%02d %02d:%02d:%02d.%03d] %s: ",
        local.tm_year + 1900, local.tm_mon + 1, local.tm_mday, local.tm_hour, local.tm_min,
        local.tm_sec, static_cast<int>(ms(now - seconds)), warning ? "Warning" : "Info");
      if (conflicts_with_state(path, state)) return;
      append_line(path, prefix + message + "\n");
    };
  }

  // Only this state and the owned sink may survive a blocked provider call.
  struct state_t final: observer_t {
    monitor_t::sink_t sink;
    const std::chrono::milliseconds threshold;
    const std::chrono::milliseconds warning_after;
    std::mutex mutex;
    std::condition_variable wake;
    bool stopping = false;
    std::uint64_t sequence = 0;
    std::optional<snapshot_t> active;
    std::optional<snapshot_t> missed;
    clock_t::time_point finished;

    state_t(monitor_t::sink_t output, std::chrono::milliseconds first, std::chrono::milliseconds warning):
        sink(std::move(output)), threshold(first), warning_after(warning) {}

    const char *change(const char *stage) override;
    void run();
  };

  struct monitor_t::worker_t {
    std::shared_ptr<state_t> state;
    startup::bounded_thread_t thread { 100ms };
  };

  monitor_t::monitor_t(sink_t sink, std::chrono::milliseconds threshold, std::chrono::milliseconds warning_after):
      worker(std::make_unique<worker_t>()) {
    worker->state = std::make_shared<state_t>(std::move(sink), threshold, warning_after);
    try {
      worker->thread.start([state = worker->state] { state->run(); });
    } catch (const std::system_error &) {
      // The server thread must never perform diagnostic I/O, even on failure.
    }
  }

  monitor_t::~monitor_t() {
    auto &state = *worker->state;
    {
      std::lock_guard lock(state.mutex);
      state.stopping = true;
    }
    state.wake.notify_one();
    // bounded_thread_t gives a stalled provider or sink 100 ms, then releases it.
  }

  monitor_t::request_t::request_t(monitor_t &owner, const char *operation): owner(owner) {
    auto &state = *owner.worker->state;
    std::lock_guard lock(state.mutex);
    const auto now = clock_t::now();
    unsigned long tid = 0;
#ifdef _WIN32
    tid = GetCurrentThreadId();
#endif
    state.active = snapshot_t { ++state.sequence, operation, "request", now, now, now + state.threshold, tid };
    current = &state;
    state.wake.notify_one();
  }

  monitor_t::request_t::~request_t() {
    current = nullptr;
    owner.worker->state->change(nullptr);
  }

  const char *
  state_t::change(const char *stage) {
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
  state_t::run() {
    std::optional<sampler_t> sampler;
    std::uint64_t sampled_id = 0;
    clock_t::duration baseline_time {};
    std::unique_lock lock(mutex);
    while (!stopping) {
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
        // Keep the deadline armed while sampling. A stage that finishes during
        // the probe records its own end time and must not inherit later CPU use.
        const bool warning = now - s.since >= warning_after;
        bool valid = true;
        {
          std::lock_guard guard(mutex);
          if (stopping) return;
          if (!ended) {
            if (!active || !s.matches(*active)) {
              valid = false;
            } else {
              active->deadline = warning ? now + 5s : s.since + warning_after;
            }
          }
        }
        if (valid) sink(warning, out.str());
      } catch (...) {
        // Diagnostics must not terminate the host.
      }
      lock.lock();
    }
  }
}  // namespace launch_watch
