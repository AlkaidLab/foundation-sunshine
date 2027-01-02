#include "file_drop.h"
#include "file_transfer_pull.h"
#include "src/config.h"
#include "src/crypto.h"
#include "src/nvhttp.h"
#include "src/session_info.h"
#include <map>
#include <mutex>
#include <nlohmann/json.hpp>
#ifdef _WIN32
  #include <iphlpapi.h>
  #include <windows.h>
#endif

namespace stream::session {
  std::vector<session_info_t>
  get_all_sessions_info();
}

namespace file_drop {
  using namespace std::chrono_literals;
  using json = nlohmann::json;
  using status = web::StatusCode;
  using namespace file_transfer_pull;
  namespace {
    using timer = std::chrono::steady_clock;
    using instant = timer::time_point;
    constexpr uint64_t gib = 1ULL << 30;
    std::string
    token() {
      auto bytes = crypto::rand(16);
      if (bytes.size() != 16) throw std::runtime_error("random unavailable");
      std::string result;
      for (unsigned char b : bytes) {
        result += "0123456789abcdef"[b >> 4];
        result += "0123456789abcdef"[b & 15];
      }
      return result;
    }
    void
    reply(web::detail::ResponseBuffer &r, const json &j, status s = status::ok) {
      r.write(s, j.dump(), { { "Content-Type", "application/json" }, { "Cache-Control", "no-store" } });
    }
    void
    error(web::detail::ResponseBuffer &r, std::string reason, status s = status::forbidden) {
      reply(r, { { "error", reason } }, s);
    }
    bool
    number(const json &v, uint64_t maximum) {
      return v.is_number_unsigned() && v.get<uint64_t>() <= maximum;
    }
    uint32_t
    console() {
#ifdef _WIN32
      return WTSGetActiveConsoleSessionId();
#else
      return UINT32_MAX;
#endif
    }
    // Confighttp authentication alone cannot distinguish two logged-in users.
    // Match the reverse TCP tuple to the process in the active console session.
    bool
    local_user(const web::Request &req, uint32_t user) {
#ifdef _WIN32
      if (user == UINT32_MAX || (req.remote.address().to_string() != "127.0.0.1" && req.remote.address().to_string() != "::ffff:127.0.0.1")) return false;
      ULONG size = 0;
      if (GetExtendedTcpTable(nullptr, &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_CONNECTIONS, 0) != ERROR_INSUFFICIENT_BUFFER) return false;
      std::vector<unsigned char> buf;
      DWORD result = ERROR_INSUFFICIENT_BUFFER;
      for (int attempt = 0; attempt < 3 && result == ERROR_INSUFFICIENT_BUFFER; ++attempt) {
        buf.resize(size);
        result = GetExtendedTcpTable(buf.data(), &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_CONNECTIONS, 0);
      }
      if (result != NO_ERROR) return false;
      auto table = reinterpret_cast<MIB_TCPTABLE_OWNER_PID *>(buf.data());
      for (DWORD i = 0; i < table->dwNumEntries; ++i) {
        const auto &row = table->table[i];
        if (row.dwState == MIB_TCP_STATE_ESTAB && row.dwLocalAddr == htonl(INADDR_LOOPBACK) && row.dwRemoteAddr == row.dwLocalAddr && ntohs(row.dwLocalPort) == req.remote.port() && ntohs(row.dwRemotePort) == req.local.port()) {
          DWORD session;
          return ProcessIdToSessionId(row.dwOwningPid, &session) && session == user;
        }
      }
#endif
      return false;
    }
    struct grant {
      uint64_t sid;
      std::string ref;
      instant until;
    };
    struct job {
      std::string client;
      uint64_t sid;
      json manifest, result;
      std::string owner;
      size_t next = 0;
      uint64_t end = 0;
      drop_ptr pull;
      instant touched = timer::now();
      json &
      item() { return result["items"][next]; }
      bool
      done() const { return next == manifest.at("files").size(); }
      void
      advance() {
        while (!done() && item()["state"] == "cancelled") ++next;
        result["done"] = done();
        touched = timer::now();
      }
      void
      cancel() {
        cancel_drop(pull);
        pull.reset();
        for (auto &i : result["items"]) {
          if (i["state"] == "queued" || i["state"] == "receiving") i["state"] = "cancelled";
        }
        advance();
      }
    };
    struct receiver {
      uint32_t user = UINT32_MAX;
      instant until {};
      json policy;
      std::map<std::string, grant> grants;
      std::map<std::string, job> jobs;
      void
      reset() {
        for (auto &[id, j] : jobs)
          if (!j.done()) j.cancel();
        *this = {};
      }
    };
    std::mutex mu;
    receiver agent;
    uint64_t revision = 0;

    // Never take the stream lock while holding mu. Session teardown enters stopped() under that lock.
    using sessions = std::map<std::string, uint64_t>;
    sessions
    running() {
      sessions out;
      for (auto &s : stream::session::get_all_sessions_info()) {
        if (s.state != "RUNNING" || s.client_uuid.empty() || !nvhttp::is_client_enabled(s.client_uuid)) continue;
        if (!out.emplace(s.client_uuid, s.session_id).second) out[s.client_uuid] = 0;
      }
      return out;
    }
    // Session teardown takes the stream lock first. Retry the snapshot if another
    // request or teardown changed the receiver while we were outside mu.
    sessions
    snapshot(std::unique_lock<std::mutex> &lock) {
      for (;;) {
        auto before = revision;
        lock.unlock();
        auto active = running();
        lock.lock();
        if (revision == before) {
          ++revision;
          return active;
        }
      }
    }
    void
    prune(const sessions &active) {
      auto now = timer::now();
      if (agent.user != console() || !config::input.clipboard_sync) {
        agent.reset();
        return;
      }
      if (agent.until != instant {} && agent.until <= now) {
        // Expiry revokes all read/write permissions. Keep results and the one
        // already granted commit so its original owner can acknowledge it.
        agent.until = {};
        agent.grants.clear();
        for (auto &[id, j] : agent.jobs)
          if (!j.done()) {
            auto touched = j.touched;
            j.cancel();
            if (!j.done()) j.touched = touched;
          }
      }
      auto stale = [&](const std::string &client, uint64_t sid) {
        auto it = active.find(client);
        return it == active.end() || it->second != sid;
      };
      std::erase_if(agent.grants, [&](auto &p) { return p.second.until <= now || stale(p.first, p.second.sid); });
      for (auto &[id, j] : agent.jobs)
        if (!j.done() && now - j.touched > 90s) {
          j.cancel();
          if (!j.done()) {
            j.item()["state"] = "unknown";
            ++j.next;
            j.advance();
          }
        }
      for (auto it = agent.jobs.begin(); it != agent.jobs.end();) {
        auto &j = it->second;
        if (stale(j.client, j.sid) || (j.done() && now - j.touched > 10min)) {
          cancel_drop(j.pull);
          it = agent.jobs.erase(it);
        }
        else
          ++it;
      }
    }
    json
    parse(const web::Request &r) {
      if (r.content.size() > 256 * 1024) return nullptr;
      // The manifest is shallow. Bound nesting before constructing an arbitrary JSON tree.
      try {
        return json::parse(r.content.string(), [](int depth, json::parse_event_t, json &) {
        if (depth > 8) throw std::length_error("manifest depth");
        return true; }, false);
      }
      catch (const std::length_error &) {
        return nullptr;
      }
    }
  }  // namespace
  void
  stopped(uint64_t sid) {
    std::lock_guard lock(mu);
    ++revision;
    std::erase_if(agent.grants, [&](auto &p) { return p.second.sid == sid; });
    std::erase_if(agent.jobs, [&](auto &p) {
      if (p.second.sid != sid) return false;
      cancel_drop(p.second.pull);
      return true;
    });
  }
  void
  expire() {
    std::unique_lock lock(mu);
    if (agent.jobs.empty()) return;
    prune(snapshot(lock));
  }
  bool
  valid_manifest(const json &m, uint64_t file_limit, uint64_t batch_limit) {
    if (!m.is_object() || m.size() != 5 || !m.contains("version") || !number(m.at("version"), 1) || m.at("version") != 1) return false;
    for (auto key : { "sessionRef", "requestId", "offerId" })
      if (!m.contains(key) || !m.at(key).is_string() || m.at(key).get_ref<const std::string &>().empty() || m.at(key).get_ref<const std::string &>().size() > 100) return false;
    auto &id = m.at("offerId").get_ref<const std::string &>();
    if (id.size() != 64 || id.find_first_not_of("0123456789abcdef") != std::string::npos || !m.contains("files")) return false;
    auto &files = m.at("files");
    if (!files.is_array() || files.empty() || files.size() > 100) return false;
    size_t index = 0;
    for (auto &f : files) {
      if (!f.is_object() || f.size() != 3 || !f.contains("index") || !number(f.at("index"), 99) || f.at("index") != index++ || !f.contains("name") || !f.at("name").is_string() || f.at("name").get_ref<const std::string &>().size() > 1024 || !f.contains("size") || !number(f.at("size"), std::min(file_limit, batch_limit))) return false;
      batch_limit -= f.at("size").get<uint64_t>();
    }
    return true;
  }
  void
  device(std::shared_ptr<web::detail::ResponseBuffer> resp, const web::Request &r) {
    std::unique_lock lock(mu);
    auto active = snapshot(lock);
    auto client = r.client_uuid;
    auto sid = active[client];
    prune(active);
    auto &p = agent.policy;
    std::string reason;
    if (!config::input.clipboard_sync)
      reason = "clipboard_sync_disabled";
    else if (!sid)
      reason = "no_session";
    else if (p.is_null() || (agent.until == instant {} && (r.path.ends_with("/capability") || r.path.ends_with("/jobs"))))
      reason = "panel_offline";
    else if (!p["enabled"].get<bool>())
      reason = "disabled";
    else if (std::find(p["devices"].begin(), p["devices"].end(), json(client)) == p["devices"].end())
      reason = "unauthorized";
    if (r.path.ends_with("/capability")) {
      json caps = { { "version", 1 }, { "available", reason.empty() }, { "reason", reason } };
      if (reason.empty()) {
        auto &g = agent.grants[client];
        if (g.sid != sid || g.until < timer::now() + 10s) g = { sid, token(), timer::now() + 2min };
        caps.update(json { { "sessionRef", g.ref }, { "maxFiles", 100 }, { "maxFileBytes", p["maxFileBytes"] }, { "maxBatchBytes", p["maxBatchBytes"] }, { "destinationLabel", "Foundation Inbox" } });
      }
      return reply(*resp, caps);
    }
    if (!reason.empty()) return error(*resp, reason);
    if (r.path.ends_with("/jobs")) {
      auto m = parse(r);
      if (!valid_manifest(m, p["maxFileBytes"].get<uint64_t>(), p["maxBatchBytes"].get<uint64_t>())) return error(*resp, "invalid_manifest", status::bad_request);
      for (auto &[id, j] : agent.jobs)
        if (j.client == client && j.manifest["requestId"] == m["requestId"]) {
          if (j.manifest != m) return error(*resp, "conflict", status::conflict);
          return reply(*resp, j.result, status::accepted);
        }
      if (!agent.grants.contains(client) || agent.grants.at(client).ref != m["sessionRef"].get_ref<const std::string &>()) return error(*resp, "expired");
      if (agent.jobs.size() >= 128) return error(*resp, "busy", status::service_unavailable);
      for (auto &[id, j] : agent.jobs)
        if (!j.done() || j.manifest["offerId"] == m["offerId"]) return error(*resp, "busy", status::conflict);
      auto id = token();
      json result = { { "jobId", id }, { "done", false }, { "items", json::array() } };
      for (auto &f : m["files"]) result["items"].push_back({ { "index", f["index"] }, { "state", "queued" }, { "bytesWritten", 0 }, { "retryable", false } });
      agent.jobs.emplace(id, job { client, sid, std::move(m), result, p["agent"].get<std::string>() });
      agent.grants.erase(client);
      return reply(*resp, result, status::accepted);
    }
    auto it = agent.jobs.find(r.path_match[1].str());
    if (it == agent.jobs.end() || it->second.client != client) return error(*resp, "not_found", status::not_found);
    auto &j = it->second;
    if (r.method == "POST" && !j.done()) {
      // Repeated cancellation must not prolong an outstanding commit indefinitely.
      const auto touched = j.touched;
      j.cancel();
      if (!j.done()) j.touched = touched;
    }
    return reply(*resp, j.result);
  }

  void
  panel(file_transfer_http::resp_https_t resp, const web::Request &r) {
    auto user = console();
    if (!local_user(r, user)) return error(*resp, "wrong_user");
    auto a = parse(r);
    if (!a.is_object() || !a["agent"].is_string() || !a["op"].is_string()) return error(*resp, "invalid", status::bad_request);
    auto op = a["op"];
    std::unique_lock lock(mu);
    prune(snapshot(lock));
    if (user != console()) return error(*resp, "wrong_user");
    if (op == "heartbeat") {
      if (!a["enabled"].is_boolean() || !a["devices"].is_array() || !number(a["maxFileBytes"], 1024 * gib) || !number(a["maxBatchBytes"], 4096 * gib)) return error(*resp, "policy");
      if (agent.policy != a || agent.user != user) {
        if (agent.user == user && !agent.policy.is_null() && a["enabled"] == true && agent.policy["devices"] == a["devices"] && agent.policy["enabled"] == true) {
          agent.grants.clear();
          for (auto &[id, j] : agent.jobs)
            if (!j.done()) j.cancel();
        }
        else
          agent.reset();
        agent.policy = a;
        agent.user = user;
      }
      agent.until = timer::now() + 8s;
      return reply(*resp, json::object());
    }
    if (op == "recover") {
      if (!a["jobId"].is_string() || !number(a["index"], 99) || !a["finalName"].is_string()) return error(*resp, "invalid");
      auto it = agent.jobs.find(a["jobId"].get<std::string>());
      if (it == agent.jobs.end() || it->second.owner != a["agent"].get_ref<const std::string &>()) return error(*resp, "expired", status::gone);
      auto &j = it->second;
      auto index = a["index"].get<size_t>();
      if (index >= j.manifest["files"].size()) return error(*resp, "invalid");
      auto &item = j.result["items"][index];
      if (item["state"] == "saved" && item["finalName"] == a["finalName"]) return reply(*resp, item);
      if (item["state"] != "committing" && item["state"] != "unknown") return error(*resp, "state");
      item["state"] = "saved";
      item["finalName"] = a["finalName"];
      if (index == j.next) {
        ++j.next;
        j.cancel();
      }
      return reply(*resp, item);
    }
    if (agent.until == instant {} || agent.policy.is_null() || a["agent"] != agent.policy["agent"]) return error(*resp, "offline");
    if (op == "claim") {
      for (auto &[id, j] : agent.jobs) {
        if (j.done() || j.item()["state"] != "queued") continue;
        j.item()["state"] = "receiving";
        j.touched = timer::now();
        return reply(*resp, { { "jobId", id }, { "file", j.manifest["files"][j.next] } });
      }
      return reply(*resp, json::object());
    }
    if (!a["jobId"].is_string() || !number(a["index"], 99)) return error(*resp, "invalid");
    auto it = agent.jobs.find(a["jobId"].get<std::string>());
    if (it == agent.jobs.end()) return error(*resp, "expired");
    auto &j = it->second;
    auto index = a["index"].get<uint32_t>();
    if (index < j.next && (op == "saved" || op == "failed")) return reply(*resp, j.result["items"][index]);
    if (j.done() || index != j.next) return error(*resp, "stale");
    auto &item = j.item();
    auto size = j.manifest["files"][index]["size"].get<uint64_t>();
    auto offset = item["bytesWritten"].get<uint64_t>();
    if (op == "failed") {
      cancel_drop(j.pull);
      j.pull.reset();
      item["state"] = "failed";
      item["retryable"] = true;
      item["error"] = "write_failed";
      for (auto word : { "changed", "disk_full", "invalid_name", "transfer_failed", "unsafe_directory", "write_failed" })
        if (a["error"] == word) item["error"] = word;
    }
    else if (op == "saved" && item["state"] == "committing" && a["finalName"].is_string()) {
      item["state"] = "saved";
      item["finalName"] = a["finalName"];
    }
    else {
      if (item["state"] != "receiving" || !number(a["offset"], size)) return error(*resp, "state");
      if (j.pull) {
        if (!j.pull->delivered || a["offset"] != j.end) return error(*resp, "incomplete");
        item["bytesWritten"] = offset = j.end;
        j.pull.reset();
      }
      if (a["offset"] != offset) return error(*resp, "offset");
      j.touched = timer::now();
      if (op == "commit" && offset == size) {
        item["state"] = "committing";
        return reply(*resp, item);
      }
      if (op != "pull" || offset >= size) return error(*resp, "range");
      auto length = std::min<uint64_t>(size - offset, 1024 * 1024);
      auto pull = std::make_shared<drop_pull_t>();
      pull->client = j.client;
      j.pull = pull;
      j.end = offset + length;
      auto sid = j.sid;
      auto offer = j.manifest["offerId"].get<std::string>();
      lock.unlock();
      return pull_chunk(resp, sid, offer, index, offset, length, pull);
    }
    ++j.next;
    j.advance();
    return reply(*resp, item);
  }
}  // namespace file_drop
