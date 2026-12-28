#pragma once

#include <algorithm>

namespace display_device::w_utils {
  // Count raw CCD sources, before filtering paths whose monitor metadata is
  // unavailable. A clone with an unreadable device ID still shares the source.
  template<class Path, class Paths>
  bool
  unique_rotation_source(const Path &path, const Paths &paths) {
    const auto &source = path.sourceInfo;
    return std::count_if(paths.begin(), paths.end(), [&](const auto &candidate) {
      const auto &other = candidate.sourceInfo;
      return source.id == other.id && source.adapterId.LowPart == other.adapterId.LowPart &&
             source.adapterId.HighPart == other.adapterId.HighPart;
    }) == 1;
  }
}  // namespace display_device::w_utils
