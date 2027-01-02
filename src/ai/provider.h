/**
 * @file src/ai/provider.h
 * @brief Provider compatibility helpers shared by AI proxy and model discovery.
 */
#pragma once

#include <map>
#include <nlohmann/json.hpp>
#include <string>

namespace ai {
  bool
  canSendApiKey(const std::string &url, const std::string &key);
  bool
  sameApiOrigin(const std::string &first, const std::string &second);
  bool
  validProviderOptions(const nlohmann::json &cfg);
  std::map<std::string, std::string>
  providerHeaders(const nlohmann::json &cfg);
  std::string
  buildModelsEndpoint(const nlohmann::json &cfg);
  void
  applyProviderOptions(const nlohmann::json &cfg, nlohmann::json &body);
  bool
  isAnthropicProvider(const nlohmann::json &cfg);
  bool
  isApiKeyRequired(const nlohmann::json &cfg);
  bool
  hasSuffix(const std::string &value, const std::string &suffix);
  std::string
  buildAiEndpoint(std::string apiBase, bool isAnthropic);
  // Returns true when private session metadata was removed from the body.
  bool
  applyChatSession(const std::string &targetUrl, nlohmann::json &body, std::map<std::string, std::string> &headers, std::string (*newSession)());
  std::string
  convertToAnthropicFormat(const std::string &openaiBody, const std::string &model);
  std::string
  convertFromAnthropicFormat(const std::string &anthropicResponse);
}  // namespace ai
