/**
 * @file src/platform/linux/system_load_linux.cpp
 * @brief Linux sampling for the system load route.
 *
 * CPU: /proc/stat, memory: /proc/meminfo, GPU: NVML loaded with dlopen so a host without the
 * NVIDIA driver simply reports no GPU figures. Every call is non-blocking; rate-based values
 * need two samples and are null until the second one exists.
 */
#include "src/system_load.h"

#include <dlfcn.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace system_load {

  namespace {
    using steady_t = std::chrono::steady_clock;

    // A second call this soon returns the previous value: counters need a measurable interval.
    constexpr auto min_interval = std::chrono::milliseconds(250);

    // NVML is dlopen'd: Sunshine runs without the NVIDIA driver on AMD/Intel hosts.
    struct nvml_t {
      struct utilization_t {
        unsigned int gpu;
        unsigned int memory;
      };

      using init_fn = int (*)();
      using shutdown_fn = int (*)();
      using count_fn = int (*)(unsigned int *);
      using handle_fn = int (*)(unsigned int, void **);
      using utilization_fn = int (*)(void *, utilization_t *);
      using name_fn = int (*)(void *, char *, unsigned int);

      init_fn init { nullptr };
      shutdown_fn shutdown { nullptr };
      count_fn count { nullptr };
      handle_fn handle { nullptr };
      utilization_fn utilization { nullptr };
      name_fn device_name { nullptr };

      bool attempted = false;
    };

    nvml_t &
    nvml() {
      static nvml_t api;
      static std::once_flag once;
      std::call_once(once, [] {
        api.attempted = true;
        void *library = dlopen("libnvidia-ml.so.1", RTLD_NOW | RTLD_LOCAL);
        if (!library) {
          library = dlopen("libnvidia-ml.so", RTLD_NOW | RTLD_LOCAL);
        }
        if (!library) {
          return;
        }
        api.init = reinterpret_cast<nvml_t::init_fn>(dlsym(library, "nvmlInit_v2"));
        api.shutdown = reinterpret_cast<nvml_t::shutdown_fn>(dlsym(library, "nvmlShutdown"));
        api.count = reinterpret_cast<nvml_t::count_fn>(dlsym(library, "nvmlDeviceGetCount_v2"));
        api.handle = reinterpret_cast<nvml_t::handle_fn>(dlsym(library, "nvmlDeviceGetHandleByIndex_v2"));
        api.utilization = reinterpret_cast<nvml_t::utilization_fn>(dlsym(library, "nvmlDeviceGetUtilizationRates"));
        api.device_name = reinterpret_cast<nvml_t::name_fn>(dlsym(library, "nvmlDeviceGetName"));
        if (!api.init || !api.count || !api.handle || !api.utilization) {
          api = {};
          api.attempted = true;
        }
      });
      return api;
    }

    std::optional<double>
    sample_cpu() {
      static std::mutex mutex;
      static std::optional<cpu_times_t> previous;
      static steady_t::time_point previous_at;
      static std::optional<double> last;

      std::lock_guard lock { mutex };

      std::ifstream stat { "/proc/stat" };
      std::string line;
      if (!std::getline(stat, line) || line.rfind("cpu ", 0) != 0) {
        return last;
      }

      unsigned long long user = 0, nice = 0, system = 0, idle = 0, iowait = 0, irq = 0, softirq = 0, steal = 0;
      if (std::sscanf(line.c_str(), "cpu %llu %llu %llu %llu %llu %llu %llu %llu",
            &user, &nice, &system, &idle, &iowait, &irq, &softirq, &steal) < 4) {
        return last;
      }

      // /proc/stat counts in clock ticks; the shared helper works in 100 ns ticks.
      const auto hz = sysconf(_SC_CLK_TCK) > 0 ? static_cast<unsigned long long>(sysconf(_SC_CLK_TCK)) : 100ull;
      const auto to_ticks = [hz](unsigned long long ticks) {
        return ticks * (10000000ull / hz);
      };

      const auto kernel = to_ticks(user + nice + system + irq + softirq + steal);
      const auto idle_ticks = to_ticks(idle + iowait);
      const cpu_times_t now { idle_ticks, kernel, 0 };
      const auto now_at = steady_t::now();

      if (!previous) {
        previous = now;
        previous_at = now_at;
        return last;
      }

      if (now_at - previous_at < min_interval) {
        return last;
      }

      last = cpu_percent_from_times(*previous, now);
      previous = now;
      previous_at = now_at;
      return last;
    }

    std::optional<std::pair<std::uint64_t, std::uint64_t>>
    read_memory() {
      std::ifstream meminfo { "/proc/meminfo" };
      if (!meminfo) {
        return std::nullopt;
      }

      std::optional<std::uint64_t> total;
      std::optional<std::uint64_t> available;
      std::string key;
      std::uint64_t value = 0;
      std::string unit;
      while (meminfo >> key >> value >> unit) {
        if (key == "MemTotal:") {
          total = value * 1024;
        }
        else if (key == "MemAvailable:") {
          available = value * 1024;
        }
        if (total && available) {
          break;
        }
      }

      if (!total || !available) {
        return std::nullopt;
      }
      return std::make_pair(*total, *available);
    }

    struct gpu_sample_t {
      double percent = 0;
      std::string name;
    };

    std::optional<gpu_sample_t>
    sample_gpu() {
      auto &api = nvml();
      if (!api.attempted || !api.init) {
        return std::nullopt;
      }

      static std::mutex mutex;
      std::lock_guard lock { mutex };

      if (api.init() != 0) {
        return std::nullopt;
      }

      unsigned int count = 0;
      if (api.count(&count) != 0 || count == 0) {
        return std::nullopt;
      }

      // The busiest adapter is what the home tile shows, matching the Windows aggregate.
      std::optional<gpu_sample_t> busiest;
      for (unsigned int index = 0; index < count; ++index) {
        void *device = nullptr;
        if (api.handle(index, &device) != 0 || !device) {
          continue;
        }
        nvml_t::utilization_t utilization {};
        if (api.utilization(device, &utilization) != 0) {
          continue;
        }
        if (busiest && utilization.gpu <= busiest->percent) {
          continue;
        }
        gpu_sample_t sample;
        sample.percent = utilization.gpu;
        if (api.device_name) {
          char name[96] { 0 };
          if (api.device_name(device, name, sizeof(name) - 1) == 0) {
            sample.name = name;
          }
        }
        busiest = std::move(sample);
      }

      return busiest;
    }
  }  // namespace

  snapshot_t
  sample() {
    snapshot_t result;
    result.supported = true;

    result.cpu_percent = sample_cpu();

    if (const auto memory = read_memory()) {
      result.memory_total = memory->first;
      result.memory_available = memory->second;
      result.memory_percent = memory_percent_from_bytes(memory->first, memory->second);
    }

    if (const auto gpu = sample_gpu()) {
      result.gpu_percent = gpu->percent;
      if (!gpu->name.empty()) {
        result.gpu_name = gpu->name;
      }
    }

    return result;
  }

}  // namespace system_load
