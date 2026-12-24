#pragma once

#include <string_view>

namespace video::depth {
  struct selection_t {
    int bits = 0;  // Absent in legacy sessions.
    const char *fallback = nullptr;
  };

  template <class Reserve>
  constexpr selection_t select(std::string_view request, int codec, int chroma, Reserve reserve) {
    if (request == "8") return {8};
    if (codec != 1 && codec != 2) return {8, "codec-unsupported"};
    if (chroma != 0) return {8, "pipeline-unsupported"};
    if (!reserve()) return {8, "encoder-unsupported"};
    return {10};
  }
}  // namespace video::depth
