/**
 * @file src/platform/linux/window_title_match.h
 * @brief Score a window title against the title the user asked Sunshine to stream.
 */
#pragma once

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>

namespace window_match {
  namespace detail {
    inline std::string
    fold(std::string_view text) {
      std::string lowered { text };
      std::transform(lowered.begin(), lowered.end(), lowered.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
      });
      return lowered;
    }

    /** True when every space separated word of @p needle occurs in @p haystack. */
    inline bool
    all_words_present(const std::string &needle, const std::string &haystack) {
      std::size_t begin = 0;
      while (begin < needle.size()) {
        while (begin < needle.size() && std::isspace(static_cast<unsigned char>(needle[begin]))) {
          ++begin;
        }
        if (begin == needle.size()) {
          break;
        }
        auto end = begin;
        while (end < needle.size() && !std::isspace(static_cast<unsigned char>(needle[end]))) {
          ++end;
        }
        if (haystack.find(needle.substr(begin, end - begin)) == std::string::npos) {
          return false;
        }
        begin = end;
      }
      return true;
    }
  }  // namespace detail

  /**
   * @brief How well @p title matches the requested @p needle.
   *
   * Mirrors the Windows picker's ordering: an exact title beats a title that
   * starts with the request, which beats a substring hit, which beats a title
   * that merely contains every requested word.
   *
   * @return 0 for no match, larger values for better matches (100 = exact).
   */
  inline int
  title_score(std::string_view needle, std::string_view title) {
    if (needle.empty() || title.empty()) {
      return 0;
    }

    const auto want = detail::fold(needle);
    const auto have = detail::fold(title);

    if (want == have) {
      return 100;
    }
    if (have.rfind(want, 0) == 0) {
      return 80;
    }
    if (have.find(want) != std::string::npos) {
      return 60;
    }
    if (detail::all_words_present(want, have)) {
      return 40;
    }
    return 0;
  }
}  // namespace window_match
