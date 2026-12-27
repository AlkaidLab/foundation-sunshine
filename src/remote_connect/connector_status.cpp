#include "connector_status.h"

#include <algorithm>
#include <array>

#include <nlohmann/json.hpp>

#ifdef _WIN32
  #include "windows_service_job.h"
#endif

#include "peer_url.h"

namespace remote_connect::connector_status {
  namespace {
    constexpr std::size_t max_reply_bytes = 4096;

#ifdef _WIN32
    std::optional<std::string>
    read_reply(std::uint32_t process_id) {
      using windows_service_job::handle_t;

      const auto name = LR"(\\.\pipe\EasyTier-Connectors-v1-)" + std::to_wstring(process_id);
      const auto file = CreateFileW(name.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
                                    FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_ANONYMOUS, nullptr);
      if (file == INVALID_HANDLE_VALUE) {
        return std::nullopt;
      }
      handle_t pipe(file, CloseHandle);
      ULONG server_pid = 0;
      if (!GetNamedPipeServerProcessId(pipe.get(), &server_pid) || server_pid != process_id) {
        return std::nullopt;
      }

      handle_t ready(CreateEventW(nullptr, TRUE, FALSE, nullptr), CloseHandle);
      if (!ready) {
        return std::nullopt;
      }
      // A single newline terminates the JSON reply. Bound the whole exchange,
      // including partial reads, and drain cancelled I/O before freeing the buffer.
      const auto deadline = GetTickCount64() + 500;
      std::array<char, max_reply_bytes> buffer;
      std::size_t used = 0;
      while (used < buffer.size()) {
        OVERLAPPED operation {};
        operation.hEvent = ready.get();
        DWORD count = 0;
        if (!ReadFile(pipe.get(), buffer.data() + used, static_cast<DWORD>(buffer.size() - used), &count, &operation)) {
          if (GetLastError() != ERROR_IO_PENDING) {
            return std::nullopt;
          }
          const auto now = GetTickCount64();
          if (now >= deadline || WaitForSingleObject(ready.get(), static_cast<DWORD>(deadline - now)) != WAIT_OBJECT_0) {
            CancelIoEx(pipe.get(), &operation);
            GetOverlappedResult(pipe.get(), &operation, &count, TRUE);
            return std::nullopt;
          }
          if (!GetOverlappedResult(pipe.get(), &operation, &count, FALSE)) {
            return std::nullopt;
          }
        }
        if (count == 0) {
          return std::nullopt;
        }
        used += count;
        if (buffer[used - 1] == '\n') {
          return std::string(buffer.data(), used);
        }
      }
      return std::nullopt;
    }
#endif
  }  // namespace

  std::optional<snapshot_t>
  parse(std::string_view reply, const std::vector<std::string> &bound_peers) {
    if (reply.size() > max_reply_bytes) {
      return std::nullopt;
    }
    const auto entries = nlohmann::json::parse(reply, nullptr, false);
    if (!entries.is_array()) {
      return std::nullopt;
    }
    snapshot_t peers;
    for (const auto &peer : bound_peers) {
      peers.push_back({peer, "unknown", std::nullopt});
    }
    for (const auto &entry : entries) {
      const auto url = entry.find("url");
      const auto status = entry.find("status");
      const auto error = entry.find("error");
      if (url == entry.end() || !url->is_string() || status == entry.end() || !status->is_string() ||
          (error != entry.end() && !error->is_null() && !error->is_string())) {
        return std::nullopt;
      }
      std::string_view address = url->get_ref<const std::string &>();
      if (address.ends_with('/')) {
        address.remove_suffix(1);
      }
      const auto normalized = normalize_peer_url(address);
      if (!normalized) {
        continue;
      }
      const auto peer = std::ranges::find(peers, *normalized, &peer_state_t::peer);
      if (peer == peers.end()) {
        continue;
      }
      if (peer->state != "unknown") {
        return std::nullopt;
      }
      if (*status == "connected") {
        peer->state = "connected";
      } else if (*status == "connecting" || *status == "disconnected") {
        peer->state = status->get<std::string>();
        if (error != entry.end() &&
            (*error == "handshake_closed" || *error == "timeout" || *error == "refused" || *error == "other")) {
          peer->error = error->get<std::string>();
        }
      }
    }
    return peers;
  }

  std::optional<snapshot_t>
  query(const target_t &target) {
#ifdef _WIN32
    if (const auto reply = read_reply(target.process_id)) {
      return parse(*reply, target.bound_peers);
    }
#else
    (void) target;
#endif
    return std::nullopt;
  }
}  // namespace remote_connect::connector_status
