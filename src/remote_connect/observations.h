#pragma once

#include "types.h"
#include "src/telemetry/remote.h"

namespace remote_connect {
  namespace metrics = telemetry::remote;

  inline metrics::method_e
  enrollment_method(const connection_source_t &source) noexcept {
    if (source.kind == source_kind_e::lan) return metrics::method_e::lan;
    if (source.kind != source_kind_e::overlay) return metrics::method_e::unknown;
    return source.invite_id.empty() ? metrics::method_e::overlay : metrics::method_e::invite;
  }

  inline metrics::path_e
  stream_path(const connection_source_t &source, bool wan) noexcept {
    if (source.kind == source_kind_e::lan) return metrics::path_e::lan;
    if (source.kind == source_kind_e::overlay) {
      return source.provider == "EasyTier" ? metrics::path_e::easytier : metrics::path_e::other_overlay;
    }
    return wan ? metrics::path_e::wan : metrics::path_e::unknown;
  }
}  // namespace remote_connect
