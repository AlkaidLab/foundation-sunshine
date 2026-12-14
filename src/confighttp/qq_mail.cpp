#include "qq_mail.h"
#include "local_auth_token.h"
#include "src/config.h"
#include "src/file_handler.h"
#include <nlohmann/json.hpp>
#include <fstream>
#include <sstream>
#include <map>
#ifdef _WIN32
#include <winsock2.h>
#include <windows.h>
#include <wincrypt.h>
#endif
#include <ctime>
#include <filesystem>
#include <thread>
#include <openssl/hmac.h>
#include "common.h"
#include "src/crypto.h"
#include "src/utility.h"
#include <curl/curl.h>
#include <openssl/crypto.h>
#include <openssl/rand.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <regex>
#include <string_view>

namespace confighttp::qq_mail {
  namespace {
    using Clock = std::chrono::steady_clock;
    std::mutex lock;

    std::filesystem::path mailbox_file() {
      return file_handler::path_from_utf8(config::sunshine.config_file).parent_path() / "qq-mail.json";
    }

    std::string token() {
      std::array<unsigned char, 32> bytes;
      if (RAND_bytes(bytes.data(), bytes.size()) != 1) return {};
      constexpr char alphabet[] = "0123456789abcdef";
      std::string result;
      for (auto byte : bytes) {
        result += alphabet[byte >> 4];
        result += alphabet[byte & 15];
      }
      return result;
    }

    bool matches(const std::string &a, const std::string &b) {
      return !a.empty() && a.size() == b.size() && CRYPTO_memcmp(a.data(), b.data(), a.size()) == 0;
    }

    size_t read_mail(char *buffer, size_t size, size_t count, void *state) {
      auto &message = *static_cast<std::string_view *>(state);
      const size_t length = std::min(size * count, message.size());
      std::memcpy(buffer, message.data(), length);
      message.remove_prefix(length);
      return length;
    }

    bool deliver(const std::string &address, const std::string &secret, const std::string &subject, const std::string &text) {
      std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> smtp(curl_easy_init(), curl_easy_cleanup);
      const std::string envelope = "<" + address + ">";
      std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> to(curl_slist_append(nullptr, envelope.c_str()), curl_slist_free_all);
      if (!smtp || !to) return false;
      std::string body = "From: " + envelope + "\r\nTo: " + envelope +
        "\r\nSubject: " + subject + "\r\nContent-Type: text/plain; charset=UTF-8\r\n\r\n" + text + "\r\n";
      std::string_view data(body);
      curl_easy_setopt(smtp.get(), CURLOPT_URL, "smtps://smtp.qq.com:465");
      // QQ Mail accepts LOGIN over implicit TLS; automatic SASL selection can be rejected.
      curl_easy_setopt(smtp.get(), CURLOPT_LOGIN_OPTIONS, "AUTH=LOGIN");
      curl_easy_setopt(smtp.get(), CURLOPT_USERNAME, address.c_str());
      curl_easy_setopt(smtp.get(), CURLOPT_PASSWORD, secret.c_str());
      curl_easy_setopt(smtp.get(), CURLOPT_MAIL_FROM, envelope.c_str());
      curl_easy_setopt(smtp.get(), CURLOPT_MAIL_RCPT, to.get());
      curl_easy_setopt(smtp.get(), CURLOPT_UPLOAD, 1L);
      curl_easy_setopt(smtp.get(), CURLOPT_READFUNCTION, read_mail);
      curl_easy_setopt(smtp.get(), CURLOPT_READDATA, &data);
      curl_easy_setopt(smtp.get(), CURLOPT_TIMEOUT, 15L);
      curl_easy_setopt(smtp.get(), CURLOPT_NOSIGNAL, 1L);
      return curl_easy_perform(smtp.get()) == CURLE_OK;
    }

    std::string encode_authorization(const std::string &secret) {
#ifdef _WIN32
      DATA_BLOB input{static_cast<DWORD>(secret.size()), reinterpret_cast<BYTE *>(const_cast<char *>(secret.data()))};
      DATA_BLOB output{};
      if (!CryptProtectData(&input, L"Sunshine QQ Mail", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output)) return {};
      auto encoded = util::hex_vec(output.pbData, output.pbData + output.cbData, true);
      LocalFree(output.pbData);
      return encoded;
#else
      return secret;
#endif
    }

    std::string decode_authorization(const std::string &encoded) {
#ifdef _WIN32
      if (encoded.empty() || encoded.size() > 16384 || encoded.size() % 2 ||
          encoded.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) return {};
      auto bytes = util::from_hex_vec(encoded, true);
      DATA_BLOB input{static_cast<DWORD>(bytes.size()), reinterpret_cast<BYTE *>(bytes.data())};
      DATA_BLOB output{};
      if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output)) return {};
      std::string secret(reinterpret_cast<char *>(output.pbData), output.cbData);
      SecureZeroMemory(output.pbData, output.cbData);
      LocalFree(output.pbData);
      return secret;
#else
      return encoded;
#endif
    }

    bool credentials(std::string &owner, std::string &secret) {
      std::ifstream input(mailbox_file());
      if (!input) return false;
      auto value = nlohmann::json::parse(input, nullptr, false);
      if (!value.is_object() || !value["email"].is_string() || !value["authorization"].is_string()) return false;
      owner = value["email"].get<std::string>();
      secret = decode_authorization(value["authorization"].get_ref<const std::string &>());
      static const std::regex mailbox(R"(^[a-zA-Z0-9._+-]{1,64}@qq\.com$)");
      return std::regex_match(owner, mailbox) && !secret.empty();
    }
  }  // namespace

  namespace {
    constexpr char requests[] = "Sunshine-Link-Requests";
    constexpr char replies[] = "Sunshine-Link-Replies";
    struct grant { std::string cert, pin; Clock::time_point until; };
    std::map<std::string, grant> grants;
    bool hex_value(const std::string &s, size_t size) {
      return s.size() == size && s.find_first_not_of("0123456789abcdef") == std::string::npos;
    }
    size_t collect(char *p, size_t size, size_t n, void *out) {
      auto &data = *static_cast<std::string *>(out);
      if (size*n > 65536 - data.size()) return 0;
      data.append(p, size*n);
      return size*n;
    }
    struct mailbox {
      std::string owner, password;
      std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> c{nullptr, curl_easy_cleanup};

      bool call(const std::string &path, const std::string &command, std::string &out, std::string_view upload = {}) {
        const auto attempt = [&] {
          out.clear();
          if (!perform(path, command, out, upload)) return false;
          return !command.empty() || !upload.empty() || !out.empty();
        };
        if (attempt()) return true;
        c.reset();
        // Retry a failed FETCH or APPEND once on a fresh connection. Keep the same
        // signed reply and ticket even if the first APPEND only lost its acknowledgement.
        if (!command.empty()) return false;
        return attempt();
      }

      bool perform(const std::string &path, const std::string &command, std::string &out, std::string_view upload) {
        // Reset per-command callbacks and buffers, keeping the authenticated IMAP connection.
        if (!c) c.reset(curl_easy_init());
        if (!c) return false;
        curl_easy_reset(c.get());
        auto url = "imaps://imap.qq.com:993/" + path;
        curl_easy_setopt(c.get(), CURLOPT_URL, url.c_str());
        curl_easy_setopt(c.get(), CURLOPT_USERNAME, owner.c_str());
        curl_easy_setopt(c.get(), CURLOPT_PASSWORD, password.c_str());
        curl_easy_setopt(c.get(), CURLOPT_WRITEFUNCTION, collect);
        curl_easy_setopt(c.get(), CURLOPT_WRITEDATA, &out);
        curl_easy_setopt(c.get(), CURLOPT_CONNECTTIMEOUT, 4L);
        curl_easy_setopt(c.get(), CURLOPT_TIMEOUT, 7L);
        curl_easy_setopt(c.get(), CURLOPT_MAXLIFETIME_CONN, 25L);
        if (!command.empty()) curl_easy_setopt(c.get(), CURLOPT_CUSTOMREQUEST, command.c_str());
        if (!upload.empty()) {
          curl_easy_setopt(c.get(), CURLOPT_UPLOAD, 1L);
          curl_easy_setopt(c.get(), CURLOPT_INFILESIZE_LARGE, static_cast<curl_off_t>(upload.size()));
          curl_easy_setopt(c.get(), CURLOPT_READFUNCTION, read_mail);
          curl_easy_setopt(c.get(), CURLOPT_READDATA, &upload);
        }
        return curl_easy_perform(c.get()) == CURLE_OK;
      }
    };
    std::string digest(const std::string &key, const std::string &text) {
      unsigned char bytes[EVP_MAX_MD_SIZE];
      unsigned int n = 0;
      if (!HMAC(EVP_sha256(), key.data(), static_cast<int>(key.size()), reinterpret_cast<const unsigned char *>(text.data()), text.size(), bytes, &n)) return {};
      auto hex = util::hex_vec(bytes, bytes+n, true);
      std::transform(hex.begin(),hex.end(),hex.begin(),[](unsigned char v){return std::tolower(v);});
      return hex;
    }
    void process_ticket(mailbox &box, const std::string &raw, int port, const std::string &host_id,
                        const std::function<std::string()> &address) {
      auto split = raw.find("\r\n\r\n");
      if (split == std::string::npos) return;
      std::istringstream headers(raw.substr(0,split));
      std::string line;
      unsigned from=0,to=0;
      while (std::getline(headers,line)) {
        if (!line.empty() && line.back()=='\r') line.pop_back();
        auto pos=line.find(':');
        if (pos==std::string::npos) continue;
        auto name=line.substr(0,pos);
        std::transform(name.begin(),name.end(),name.begin(),[](unsigned char c){return std::tolower(c);});
        if (name!="from" && name!="to") continue;
        auto address=line.substr(pos+1);
        address.erase(0,address.find_first_not_of(" \t"));
        if (address!=box.owner && address!="<"+box.owner+">") return;
        if (name=="from") ++from; else ++to;
      }
      if (from!=1 || to!=1) return;
      std::istringstream fields(raw.substr(split+4));
      std::string kind, id, key, cert, cached, selected, extra;
      std::int64_t timestamp;
      if (!(fields >> kind >> timestamp >> id >> key >> cert >> cached >> selected) || fields >> extra ||
          kind != "Q1" || !hex_value(id,32) || !hex_value(key,64) || !hex_value(cert,64) ||
          (selected != "-" && selected != host_id) || cached.size()>45) return;
      auto now = std::time(nullptr);
      if (timestamp < now-180 || timestamp > now+45) return;
      // The private APPEND contains the request key. SMTP carries only a notification.
      auto ip = address();
      if (ip.empty()) return;
      auto pin = token();
      if (pin.empty()) return;
      {
        std::lock_guard guard(lock);
        std::string current_owner, current_secret;
        if (!credentials(current_owner, current_secret) || current_owner != box.owner) return;
        std::erase_if(grants,[](const auto &v){return v.second.until < Clock::now();});
        if (grants.contains(id) || grants.size() >= 32) return;
        grants.emplace(id, grant{cert,pin,Clock::now()+std::chrono::minutes(3)});
      }
      auto value = ip == cached ? "=" : ip;
      auto record = "R1 " + id + " " + host_id + " " + value + " " + std::to_string(port) + " " + pin;
      auto signature = digest(key,record);
      if (signature.empty()) return;
      const auto subject = "Sunshine link reply " + id;
      std::string result;
      const auto &name = config::nvhttp.sunshine_name;
      auto name_hex = util::hex_vec(name.begin(), name.end(), true);
      auto message = "X-Sunshine-Host: "+name_hex+"\r\nFrom: "+box.owner+"\r\nTo: "+box.owner+"\r\nSubject: "+subject+"\r\nContent-Type: text/plain; charset=us-ascii\r\n\r\n"+record+" "+signature+"\r\n";
      // Moonlight reads the signed reply from IMAP. SMTP only notifies the mailbox owner.
      if (box.call(replies,{},result,message)) {
        deliver(box.owner,box.password,subject,ip == cached ? "IPv6 unchanged." : "IPv6: "+ip);
      }
    }
  }

  void listen_mailbox(std::stop_token stop, int port, const std::string &host_id, std::function<std::string()> address) {
    unsigned long cursor = 0;
    bool folders_ready = false;
    std::string validity;
    mailbox box;
    static const std::regex validity_pattern(R"(UIDVALIDITY ([0-9]+))");
    static const std::regex next_pattern(R"(UIDNEXT ([1-9][0-9]{0,9})\b)");
    while (!stop.stop_requested()) {
      std::string owner, password;
      if (credentials(owner, password) && !host_id.empty()) {
        if (owner != box.owner || password != box.password) {
          box.c.reset();
          folders_ready = false;
          if (owner != box.owner) {
            cursor = 0;
            validity.clear();
          }
          box.owner = std::move(owner);
          box.password = std::move(password);
        }
        std::string out;
        if (!folders_ready) {
          // The phone also creates both folders before submitting a request.
          // Do not repeat CREATE on every transient STATUS failure.
          box.call("",std::string("CREATE ")+requests,out);
          box.call("",std::string("CREATE ")+replies,out);
          folders_ready = true;
        }
        const bool have_status = box.call("",std::string("STATUS ")+requests+" (UIDNEXT UIDVALIDITY)",out);
        std::smatch next_match, generation;
        if (have_status && std::regex_search(out,next_match,next_pattern) && std::regex_search(out,generation,validity_pattern)) {
          auto next=std::stoull(next_match[1].str());
          if (validity!=generation[1].str()) {
            cursor=0;
            validity=generation[1].str();
          }
          // Request UIDs never go backwards within one UIDVALIDITY generation.
          // Limit catch-up on restart to recent messages in our private folder.
          if (next>21 && cursor<next-21) cursor=static_cast<unsigned long>(next-21);
          // After a restart the newest request should not wait behind expired tickets.
          auto completed = next - 1;
          for (auto uid = completed; uid > cursor && !stop.stop_requested(); --uid) {
            if (box.call(std::string(requests)+"/;UID="+std::to_string(uid),{},out)) {
              process_ticket(box,out,port,host_id,address);
            } else {
              // A deleted UID is a hole; a network failure must be retried.
              std::string exists;
              if (!box.call(requests,"UID SEARCH UID "+std::to_string(uid),exists) ||
                  std::regex_search(exists,std::regex("\\b"+std::to_string(uid)+"\\b"))) {
                completed = uid - 1;
              }
            }
          }
          cursor = static_cast<unsigned long>(completed);
        }
      } else if (!box.owner.empty()) {
        box = mailbox{};
      }
      for (int i=0;i<40 && !stop.stop_requested();++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
  }

  pairing_mail claim(const std::string &id,const std::string &pem) {
    std::lock_guard guard(lock);
    auto it=grants.find(id);
    auto hash=util::hex_vec(crypto::hash(pem),true);
    std::transform(hash.begin(),hash.end(),hash.begin(),[](unsigned char c){return std::tolower(c);});
    if (it==grants.end() || it->second.until < Clock::now() || !matches(it->second.cert,hash)) return {403,"mail_denied",{}};
    auto proof=std::move(it->second.pin);
    grants.erase(it);
    return {200,{},std::move(proof)};
  }

  bool authenticate_mailbox(const std::string &email, const std::string &authorization) {
    const auto &owner = email;
    static const std::regex valid_email(R"(^[a-zA-Z0-9._+-]{1,64}@qq\.com$)");
    if (!std::regex_match(email, valid_email) || authorization.size() != 16 ||
        authorization.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") != std::string::npos) return false;
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> imap(curl_easy_init(), curl_easy_cleanup);
    if (!imap) return false;
    curl_easy_setopt(imap.get(), CURLOPT_URL, "imaps://imap.qq.com:993/");
    curl_easy_setopt(imap.get(), CURLOPT_USERNAME, owner.c_str());
    curl_easy_setopt(imap.get(), CURLOPT_PASSWORD, authorization.c_str());
    curl_easy_setopt(imap.get(), CURLOPT_CUSTOMREQUEST, "NOOP");
    curl_easy_setopt(imap.get(), CURLOPT_NOBODY, 1L);
    curl_easy_setopt(imap.get(), CURLOPT_TIMEOUT, 12L);
    if (curl_easy_perform(imap.get()) != CURLE_OK) return false;
    std::lock_guard guard(lock);
    // Keep a usable binding, including one created while IMAP was verifying this account.
    // A previous Windows account's DPAPI data may be unreadable and can be replaced after verification.
    std::string bound_email, bound_authorization;
    if (credentials(bound_email, bound_authorization)) return false;
    const auto encoded = encode_authorization(authorization);
    if (encoded.empty()) return false;
    if (!local_auth_token::write_restricted_file(mailbox_file(), nlohmann::json{{"email", email}, {"authorization", encoded}}.dump())) return false;
    grants.clear();
    return true;
  }

  logout_result disconnect_mailbox(const std::string &expected_email) {
    std::lock_guard guard(lock);
    std::string owner, secret;
    if (!credentials(owner, secret) || owner != expected_email) return logout_result::changed;
    std::error_code error;
    std::filesystem::remove(mailbox_file(), error);
    if (error) return logout_result::failed;
    grants.clear();
    return logout_result::done;
  }

  std::string connected_email() {
    std::lock_guard guard(lock);
    std::string owner, secret;
    return credentials(owner, secret) ? owner : std::string{};
  }
}  // namespace confighttp::qq_mail
