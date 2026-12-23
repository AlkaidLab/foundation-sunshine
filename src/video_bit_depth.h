#pragma once

#include <string_view>

namespace video::depth {
  struct selection_t {
    int bits = 0;  // Absent in legacy sessions.
    const char *fallback = nullptr;
  };

  constexpr selection_t select(std::string_view request, int codec, int hevc_mode, int av1_mode, int chroma) {
    if (request == "8") return {8};
    if (codec != 1 && codec != 2) return {8, "codec-unsupported"};
    if (chroma != 0) return {8, "pipeline-unsupported"};
    if ((codec == 1 ? hevc_mode : av1_mode) != 3) return {8, "encoder-unsupported"};
    return {10};
  }
}  // namespace video::depth
