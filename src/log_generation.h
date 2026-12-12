/**
 * @file src/log_generation.h
 * @brief Track host log rotations even when the new file outgrows the old one between reads.
 */
#pragma once

#include <atomic>
#include <cstdint>

namespace logging {
  inline std::atomic<std::uint64_t> file_generation { 0 };
}  // namespace logging
