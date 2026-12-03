#include "host_key.h"

#include <cstddef>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <system_error>

#include <nlohmann/json.hpp>
#include <openssl/crypto.h>
#include <openssl/evp.h>

#include "protected_file.h"

namespace remote_connect::host_key {
  namespace {
    // Bumped only when the meaning of a stored field changes.
    constexpr std::int64_t file_version = 1;
    // The file is a version and one 32-byte key in hex; anything larger is
    // not a host key of this host.
    constexpr std::size_t max_file_bytes = 4096;

    using pkey_t = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;
    using pkey_ctx_t = std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)>;

    bool
    all_zero(const private_key_t &key) {
      for (const auto byte : key) {
        if (byte != 0) return false;
      }
      return true;
    }

    std::string
    to_hex(const private_key_t &key) {
      static constexpr char digits[] = "0123456789abcdef";
      std::string out;
      out.reserve(key.size() * 2);
      for (const auto byte : key) {
        out.push_back(digits[byte >> 4]);
        out.push_back(digits[byte & 0x0f]);
      }
      return out;
    }

    std::optional<private_key_t>
    from_hex(const std::string &text) {
      const auto value = [](char ch) -> int {
        if (ch >= '0' && ch <= '9') return ch - '0';
        if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
        if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
        return -1;
      };
      constexpr auto size = sizeof(private_key_t);
      if (text.size() != size * 2) return std::nullopt;
      private_key_t out {};
      for (std::size_t index = 0; index < size; ++index) {
        const auto high = value(text[index * 2]);
        const auto low = value(text[index * 2 + 1]);
        if (high < 0 || low < 0) return std::nullopt;
        out[index] = static_cast<std::uint8_t>(high * 16 + low);
      }
      return out;
    }

    std::string
    file_text(const private_key_t &private_key) {
      nlohmann::json document = nlohmann::json::object();
      document["version"] = file_version;
      document["private_key"] = to_hex(private_key);
      return document.dump(2) + "\n";
    }

    // The private key a document holds, or nullopt when the document is not
    // a host key file of this host or its key is not usable.
    std::optional<private_key_t>
    key_from(const nlohmann::json &document) {
      try {
        if (!document.is_object()) return std::nullopt;
        if (document.at("version").get<std::int64_t>() != file_version) return std::nullopt;
        const auto key = from_hex(document.at("private_key").get<std::string>());
        if (!key || all_zero(*key) || !public_key_of(*key)) return std::nullopt;
        return key;
      }
      catch (...) {
        // A missing field or one of the wrong type: not a file of this host.
        return std::nullopt;
      }
    }
  }  // namespace

  std::optional<public_key_t>
  public_key_of(const private_key_t &private_key) {
    pkey_t key(
      EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, nullptr, private_key.data(), private_key.size()),
      EVP_PKEY_free
    );
    if (!key) return std::nullopt;

    public_key_t public_key {};
    std::size_t size = public_key.size();
    if (EVP_PKEY_get_raw_public_key(key.get(), public_key.data(), &size) != 1 || size != public_key.size()) {
      return std::nullopt;
    }
    return public_key;
  }

  std::optional<key_pair_t>
  generate() {
    pkey_ctx_t context(EVP_PKEY_CTX_new_id(EVP_PKEY_X25519, nullptr), EVP_PKEY_CTX_free);
    if (!context || EVP_PKEY_keygen_init(context.get()) != 1) return std::nullopt;

    EVP_PKEY *generated = nullptr;
    if (EVP_PKEY_keygen(context.get(), &generated) != 1 || generated == nullptr) return std::nullopt;
    pkey_t key(generated, EVP_PKEY_free);

    key_pair_t pair;
    std::size_t size = pair.private_key.size();
    if (EVP_PKEY_get_raw_private_key(key.get(), pair.private_key.data(), &size) != 1 || size != pair.private_key.size()) {
      return std::nullopt;
    }
    size = pair.public_key.size();
    if (EVP_PKEY_get_raw_public_key(key.get(), pair.public_key.data(), &size) != 1 || size != pair.public_key.size() ||
        all_zero(pair.private_key)) {
      OPENSSL_cleanse(pair.private_key.data(), pair.private_key.size());
      return std::nullopt;
    }
    return pair;
  }

  load_result_t
  load(const std::filesystem::path &path) {
    // Ask whether the file exists rather than reading its status: with some
    // standard libraries a missing file is reported as "no status" with an
    // error, which would turn a host that has never started remote access
    // into one whose key cannot be read.
    std::error_code error;
    const bool present = std::filesystem::exists(path, error);
    if (error) return { load_status_e::unreadable, std::nullopt };
    if (!present) return { load_status_e::fresh, std::nullopt };
    const bool regular = std::filesystem::is_regular_file(path, error);
    if (error || !regular) return { load_status_e::unreadable, std::nullopt };

    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) return { load_status_e::unreadable, std::nullopt };
    std::string contents;
    char buffer[512];
    while (in.read(buffer, sizeof buffer) || in.gcount() > 0) {
      contents.append(buffer, static_cast<std::size_t>(in.gcount()));
      if (contents.size() > max_file_bytes) return { load_status_e::invalid, std::nullopt };
    }
    if (in.bad()) return { load_status_e::unreadable, std::nullopt };

    const auto document = nlohmann::json::parse(contents, nullptr, false);
    if (document.is_discarded()) return { load_status_e::invalid, std::nullopt };
    const auto key = key_from(document);
    if (!key) return { load_status_e::invalid, std::nullopt };
    return { load_status_e::loaded, *key };
  }

  bool
  store(const std::filesystem::path &path, const private_key_t &private_key) {
    if (all_zero(private_key) || !public_key_of(private_key)) return false;
    return protected_file::store(path, file_text(private_key));
  }
}  // namespace remote_connect::host_key
