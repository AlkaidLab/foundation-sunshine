/**
 * @file src/ai/provider.cpp
 * @brief LLM endpoint and request/response compatibility.
 */
#define BOOST_BIND_GLOBAL_PLACEHOLDERS

#include "provider.h"
#include <string_view>

using namespace std::literals;
using json = nlohmann::json;

namespace ai {

  namespace {
    std::string
    originOf(const std::string &url) {
      const auto scheme = url.find("://");
      if (scheme == std::string::npos || url.find_first_of("\\ \r\n\t\0", 0, 6) != std::string::npos) return {};
      auto origin = url.substr(0, url.find_first_of("/?#", scheme + 3));
      if (origin.size() == scheme + 3 || origin.find('@') != std::string::npos) return {};
      for (auto &c : origin) {
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
      }
      if (!origin.starts_with("https://") && !origin.starts_with("http://")) return {};
      if (origin.starts_with("https://") && origin.ends_with(":443")) origin.resize(origin.size() - 4);
      if (origin.starts_with("http://") && origin.ends_with(":80")) origin.resize(origin.size() - 3);
      if (origin.ends_with("://")) return {};
      return origin;
    }

    bool
    isOpenCodeGo(const std::string &url) {
      const auto origin = originOf(url);
      if (origin != "https://opencode.ai") return false;
      const auto path = url.find_first_of("/?#", "https://"sv.size());
      if (path == std::string::npos) return false;
      const auto route = std::string_view(url).substr(path);
      return route.starts_with("/inference/go/") || route.starts_with("/zen/go/");
    }

    bool
    isSessionUuid(std::string_view id) {
      if (id.size() != 36) return false;
      for (size_t i = 0; i < id.size(); ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
          if (id[i] != '-') return false;
        }
        else if ("0123456789abcdefABCDEF"sv.find(id[i]) == std::string_view::npos) {
          return false;
        }
      }
      return true;
    }
  }  // namespace

  bool
  canSendApiKey(const std::string &url, const std::string &key) {
    return key.empty() || (originOf(url).starts_with("https://") && key.find_first_of("\r\n\0", 0, 3) == std::string::npos);
  }

  bool
  sameApiOrigin(const std::string &first, const std::string &second) {
    const auto origin = originOf(first);
    return !origin.empty() && origin == originOf(second);
  }

  bool
  validProviderOptions(const json &cfg) {
    if (!cfg.contains("providerOptions")) return true;
    const auto &options = cfg.at("providerOptions");
    if (!options.is_object()) return false;
    const auto provider = cfg.value("provider", "");
    const bool messages = isAnthropicProvider(cfg);
    for (const auto &[key, value] : options.items()) {
      if (!value.is_string()) return false;
      if (key == "omitTemperature" && value == "on") continue;
      if (key == "auth" && (provider == "custom" || provider == "azure" || messages) &&
          (value == "bearer" || value == "api-key" || value == "x-api-key")) continue;
      if (messages) {
        if (key == "version" && (value == "2023-06-01" || value == "2026-10-21")) continue;
        return false;
      }
      if (key == "tokens" && (provider == "openai" || provider == "azure" || provider == "custom" || provider == "ollama") &&
          (value == "max_tokens" || value == "max_completion_tokens")) continue;
      if (key == "effort" && (provider == "openai" || provider == "azure") && value == "none") continue;
      if (key == "effort" && (provider == "openai" || provider == "azure" || provider == "gemini" || provider == "ollama" || provider == "custom") &&
          (value == "low" || value == "medium" || value == "high")) continue;
      if (key == "thinking" && (provider == "qwen" || provider == "deepseek") && (value == "enabled" || value == "disabled")) continue;
      if (provider == "openrouter" && ((key == "dataCollection" && value == "deny") || (key == "fallbacks" && value == "off"))) continue;
      return false;
    }
    return true;
  }

  std::map<std::string, std::string>
  providerHeaders(const json &cfg) {
    const bool messages = isAnthropicProvider(cfg);
    const auto options = cfg.value("providerOptions", json::object());
    const std::string defaultAuth = messages ? "x-api-key" : (cfg.value("provider", "") == "azure" ? "api-key" : "bearer");
    const auto auth = options.value("auth", defaultAuth);
    const auto key = cfg.value("apiKey", "");
    std::map<std::string, std::string> headers;
    if (!key.empty()) {
      if (auth == "api-key" || auth == "x-api-key") headers[auth] = key;
      else headers["Authorization"] = "Bearer " + key;
    }
    if (messages) headers["anthropic-version"] = options.value("version", "2023-06-01");
    return headers;
  }

  std::string
  buildModelsEndpoint(const json &cfg) {
    const bool messages = isAnthropicProvider(cfg);
    auto url = buildAiEndpoint(cfg.value("apiBase", ""), messages);
    url.resize(url.size() - (messages ? "/messages"sv.size() : "/chat/completions"sv.size()));
    return url + "/models";
  }

  void
  applyProviderOptions(const json &cfg, json &body) {
    if (!body.is_object()) return;
    const auto options = cfg.value("providerOptions", json::object());
    if (options.contains("omitTemperature")) body.erase("temperature");
    if (isAnthropicProvider(cfg)) return;
    if (options.contains("effort")) body["reasoning_effort"] = options["effort"];
    if (options.contains("thinking")) {
      if (cfg.value("provider", "") == "deepseek") body["thinking"] = { { "type", options["thinking"] } };
      else body["enable_thinking"] = options["thinking"] == "enabled";
    }
    if (options.contains("dataCollection") || options.contains("fallbacks")) {
      auto &routing = body["provider"];
      if (!routing.is_object()) routing = json::object();
      if (options.contains("dataCollection")) routing["data_collection"] = "deny";
      if (options.contains("fallbacks")) routing["allow_fallbacks"] = false;
    }
    const auto model = body.contains("model") && body["model"].is_string() ? body["model"].get<std::string>() : "";
    const auto provider = cfg.value("provider", "");
    const bool reasoning = (provider == "openai" || provider == "azure") &&
                           (model.starts_with("o1") || model.starts_with("o3") || model.starts_with("o4") || model.starts_with("gpt-5"));
    // Only the base models and their dated snapshots support sampling with effort=none.
    const bool supportsSampling = model == "gpt-5.1" || model == "gpt-5.2" ||
                                  model.starts_with("gpt-5.1-20") || model.starts_with("gpt-5.2-20");
    const bool noReasoning = body.contains("reasoning_effort") && body["reasoning_effort"] == "none";
    if (reasoning && !(supportsSampling && noReasoning)) body.erase("temperature");
    const std::string tokens = options.value("tokens", reasoning ? "max_completion_tokens"s : "max_tokens"s);
    if ((reasoning || options.contains("tokens")) && body.contains("max_tokens") && tokens == "max_completion_tokens") {
      if (!body.contains(tokens)) body[tokens] = body.at("max_tokens");
      body.erase("max_tokens");
    }
    if (options.contains("tokens") && tokens == "max_tokens" && body.contains("max_completion_tokens")) {
      if (!body.contains(tokens)) body[tokens] = body.at("max_completion_tokens");
      body.erase("max_completion_tokens");
    }
  }

  bool
  applyChatSession(const std::string &targetUrl, json &body, std::map<std::string, std::string> &headers, std::string (*newSession)()) {
    // Local metadata must never reach a provider's JSON API.
    std::string session;
    auto it = body.find("sunshine_session_id");
    const bool hasSession = it != body.end();
    if (hasSession) {
      if (it->is_string() && isSessionUuid(it->get_ref<const std::string &>())) {
        session = it->get<std::string>();
      }
      body.erase(it);
    }
    if (isOpenCodeGo(targetUrl)) {
      headers["x-opencode-session"] = session.empty() ? newSession() : session;
      headers["User-Agent"] = "Foundation-Sunshine";
    }
    return hasSession;
  }

  /**
   * @brief 检测 provider 是否为 Anthropic（需要不同的 API 格式）
   */
  bool
  isAnthropicProvider(const nlohmann::json &cfg) {
    std::string compatibility = cfg.value("compatibility", "");
    std::string provider = cfg.value("provider", "");
    std::string apiBase = cfg.value("apiBase", "");
    return compatibility == "anthropic-messages" || provider == "anthropic" || originOf(apiBase) == "https://api.anthropic.com";
  }

  bool
  isApiKeyRequired(const nlohmann::json &cfg) {
    std::string provider = cfg.value("provider", "");
    std::string apiBase = cfg.value("apiBase", "");
    return provider != "ollama" &&
           apiBase.find("localhost") == std::string::npos &&
           apiBase.find("127.0.0.1") == std::string::npos &&
           apiBase.find("[::1]") == std::string::npos;
  }

  bool
  hasSuffix(const std::string &value, const std::string &suffix) {
    return value.size() >= suffix.size() &&
           value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0;
  }

  std::string
  buildAiEndpoint(std::string apiBase, bool isAnthropic) {
    while (!apiBase.empty() && apiBase.back() == '/') {
      apiBase.pop_back();
    }

    if (isAnthropic) {
      if (hasSuffix(apiBase, "/v1/messages") || hasSuffix(apiBase, "/messages")) {
        return apiBase;
      }
      if (hasSuffix(apiBase, "/v1")) {
        return apiBase + "/messages";
      }
      return apiBase + "/v1/messages";
    }

    if (hasSuffix(apiBase, "/chat/completions")) {
      return apiBase;
    }
    return apiBase + "/chat/completions";
  }

  /**
   * @brief 将 OpenAI 格式的请求转换为 Anthropic 格式
   */
  std::string
  convertToAnthropicFormat(const std::string &openaiBody, const std::string &model) {
    try {
      auto input = nlohmann::json::parse(openaiBody);
      nlohmann::json anthropic;

      anthropic["model"] = input.value("model", model);
      anthropic["max_tokens"] = input.value("max_tokens", 4096);

      // 提取 system message 和 user/assistant messages
      if (input.contains("messages")) {
        nlohmann::json messages = nlohmann::json::array();
        for (auto &msg : input["messages"]) {
          std::string role = msg.value("role", "");
          if (role == "system") {
            anthropic["system"] = msg.value("content", "");
          }
          else {
            messages.push_back(msg);
          }
        }
        anthropic["messages"] = messages;
      }

      // 转换 temperature, top_p 等通用参数
      if (input.contains("temperature")) anthropic["temperature"] = input["temperature"];
      if (input.contains("top_p")) anthropic["top_p"] = input["top_p"];
      if (input.contains("stream")) anthropic["stream"] = input["stream"];

      return anthropic.dump();
    }
    catch (...) {
      return openaiBody;  // 转换失败，原样返回
    }
  }

  /**
   * @brief 将 Anthropic 格式的响应转换回 OpenAI 格式
   */
  std::string
  convertFromAnthropicFormat(const std::string &anthropicResponse) {
    try {
      auto resp = nlohmann::json::parse(anthropicResponse);
      nlohmann::json openai;

      openai["id"] = resp.value("id", "");
      openai["object"] = "chat.completion";
      openai["model"] = resp.value("model", "");

      // 转换 content blocks
      nlohmann::json choice;
      choice["index"] = 0;
      choice["finish_reason"] = resp.value("stop_reason", "stop");

      std::string content;
      if (resp.contains("content") && resp["content"].is_array()) {
        for (auto &block : resp["content"]) {
          if (block.value("type", "") == "text") {
            content += block.value("text", "");
          }
        }
      }
      choice["message"]["role"] = "assistant";
      choice["message"]["content"] = content;
      openai["choices"] = nlohmann::json::array({ choice });

      // 转换 usage
      if (resp.contains("usage")) {
        openai["usage"]["prompt_tokens"] = resp["usage"].value("input_tokens", 0);
        openai["usage"]["completion_tokens"] = resp["usage"].value("output_tokens", 0);
        openai["usage"]["total_tokens"] =
          resp["usage"].value("input_tokens", 0) + resp["usage"].value("output_tokens", 0);
      }

      return openai.dump();
    }
    catch (...) {
      return anthropicResponse;
    }
  }

}  // namespace ai
