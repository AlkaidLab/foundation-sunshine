/**
 * @file tests/unit/test_ai_provider.cpp
 * @brief Regression coverage for the shared LLM compatibility service.
 */
#include "src/ai/provider.h"
#include <gtest/gtest.h>

TEST(AiProvider, RequiresHttpsBeforeSendingCredentials) {
  EXPECT_TRUE(ai::canSendApiKey("http://localhost:11434/v1/models", ""));
  EXPECT_TRUE(ai::canSendApiKey("HTTPS://gateway.test:8443/v1/messages", "test-key"));
  EXPECT_FALSE(ai::canSendApiKey("http://gateway.test/v1/models", "test-key"));
  EXPECT_FALSE(ai::canSendApiKey("http://gateway.test/v1/chat/completions", "test-key"));
  EXPECT_FALSE(ai::canSendApiKey("https://gateway.test/v1/models", "key\r\nheader"));
}

TEST(AiProvider, RecognizesExplicitDefaultPortsWithoutMatchingOtherHosts) {
  nlohmann::json cfg { { "provider", "custom" }, { "compatibility", "openai-chat" }, { "apiKey", "test-key" },
                       { "apiBase", "https://api.anthropic.com:443/v1" } };
  EXPECT_TRUE(ai::sameApiOrigin("https://api.anthropic.com", cfg.at("apiBase").get<std::string>()));
  EXPECT_TRUE(ai::sameApiOrigin("http://localhost:80/v1", "http://localhost"));
  EXPECT_TRUE(ai::isAnthropicProvider(cfg));
  EXPECT_TRUE(ai::providerHeaders(cfg).contains("x-api-key"));
  for (const auto *url : { "https://api.anthropic.com.example.test:443", "https://api.anthropic.com:8443" }) {
    cfg["apiBase"] = url;
    EXPECT_FALSE(ai::isAnthropicProvider(cfg));
  }
}

TEST(AiProvider, PreservesTemperatureOnlyWhenTheEffectiveEffortAllowsIt) {
  for (const auto *model : { "gpt-5.1", "gpt-5.2", "gpt-5.2-2025-12-11" }) {
    nlohmann::json cfg { { "provider", "openai" } };
    nlohmann::json body { { "model", model }, { "temperature", 0 }, { "reasoning_effort", "none" } };
    ai::applyProviderOptions(cfg, body);
    EXPECT_EQ(body.at("temperature"), 0);
    cfg["providerOptions"] = { { "effort", "high" } };
    ai::applyProviderOptions(cfg, body);
    EXPECT_FALSE(body.contains("temperature"));
    cfg["providerOptions"]["effort"] = "none";
    ASSERT_TRUE(ai::validProviderOptions(cfg));
    body["temperature"] = 0.5;
    ai::applyProviderOptions(cfg, body);
    EXPECT_EQ(body.at("temperature"), 0.5);
    body["model"] = "gpt-5.2-pro";
    ai::applyProviderOptions(cfg, body);
    EXPECT_FALSE(body.contains("temperature"));
  }
}

TEST(AiProvider, SharesDiscoveryAndChatAuthentication) {
  nlohmann::json cfg { { "provider", "custom" }, { "apiBase", "https://gateway.test/team/v1/messages/" },
                       { "compatibility", "anthropic-messages" }, { "apiKey", "test-key" } };
  EXPECT_EQ(ai::buildModelsEndpoint(cfg), "https://gateway.test/team/v1/models");
  auto headers = ai::providerHeaders(cfg);
  EXPECT_EQ(headers.at("x-api-key"), "test-key");
  EXPECT_EQ(headers.at("anthropic-version"), "2023-06-01");
  cfg["providerOptions"] = { { "auth", "bearer" }, { "version", "2026-10-21" } };
  ASSERT_TRUE(ai::validProviderOptions(cfg));
  headers = ai::providerHeaders(cfg);
  EXPECT_FALSE(headers.contains("x-api-key"));
  EXPECT_EQ(headers.at("Authorization"), "Bearer test-key");
  EXPECT_EQ(headers.at("anthropic-version"), "2026-10-21");
  cfg = { { "provider", "azure" }, { "apiBase", "https://example.test/openai/v1/chat/completions/" }, { "apiKey", "test-key" } };
  EXPECT_EQ(ai::buildModelsEndpoint(cfg), "https://example.test/openai/v1/models");
  headers = ai::providerHeaders(cfg);
  EXPECT_EQ(headers.at("api-key"), "test-key");
  EXPECT_EQ(headers.size(), 1u);
}

TEST(AiProvider, RejectsForeignOptionsAndCredentialDestinations) {
  EXPECT_TRUE(ai::sameApiOrigin("https://Example.test/v1", "https://example.test/v2"));
  for (const auto *target : { "https://example.test.evil.test", "https://example.test@other.test", "http://example.test", "https://example.test:8443", "https:///example.test" }) {
    EXPECT_FALSE(ai::sameApiOrigin("https://example.test/v1", target));
  }
  nlohmann::json cfg { { "provider", "custom" } };
  EXPECT_TRUE(ai::validProviderOptions(cfg));
  for (const auto *key : { "auth", "headers", "apiKey", "version", "thinking", "effort" }) {
    cfg["providerOptions"] = { { key, "bearer\r\nX-Injected: test" } };
    EXPECT_FALSE(ai::validProviderOptions(cfg));
  }
  cfg["providerOptions"] = { { "thinking", "enabled" } };
  EXPECT_FALSE(ai::validProviderOptions(cfg));
  cfg["providerOptions"] = { { "tokens", 123 } };
  EXPECT_FALSE(ai::validProviderOptions(cfg));
}

TEST(AiProvider, TranslatesReasoningParametersAndRespectsExplicitLimits) {
  nlohmann::json cfg { { "provider", "openai" }, { "providerOptions", { { "effort", "high" } } } };
  nlohmann::json request { { "model", "gpt-5-mini" }, { "max_tokens", 20 }, { "temperature", 0.3 } };
  ai::applyProviderOptions(cfg, request);
  EXPECT_FALSE(request.contains("temperature"));
  EXPECT_FALSE(request.contains("max_tokens"));
  EXPECT_EQ(request.at("max_completion_tokens"), 20);
  EXPECT_EQ(request.at("reasoning_effort"), "high");
  request["max_tokens"] = 10;
  ai::applyProviderOptions(cfg, request);
  EXPECT_EQ(request.at("max_completion_tokens"), 20);
  cfg = { { "provider", "custom" }, { "providerOptions", { { "tokens", "max_tokens" }, { "omitTemperature", "on" } } } };
  request["temperature"] = 1;
  ai::applyProviderOptions(cfg, request);
  EXPECT_FALSE(request.contains("temperature"));
  EXPECT_FALSE(request.contains("max_completion_tokens"));
  EXPECT_EQ(request.at("max_tokens"), 20);
}

TEST(AiProvider, KeepsProviderSpecificParametersSeparate) {
  nlohmann::json cfg { { "provider", "qwen" }, { "providerOptions", { { "thinking", "disabled" } } } };
  auto body = nlohmann::json::object();
  ai::applyProviderOptions(cfg, body);
  EXPECT_EQ(body, nlohmann::json::parse(R"({"enable_thinking":false})"));
  cfg["provider"] = "deepseek";
  body.clear();
  ai::applyProviderOptions(cfg, body);
  EXPECT_EQ(body, nlohmann::json::parse(R"({"thinking":{"type":"disabled"}})"));
  cfg = { { "provider", "openrouter" }, { "providerOptions", { { "dataCollection", "deny" }, { "fallbacks", "off" } } } };
  body = { { "provider", { { "sort", "price" } } } };
  ai::applyProviderOptions(cfg, body);
  EXPECT_EQ(body, nlohmann::json::parse(R"({"provider":{"sort":"price","data_collection":"deny","allow_fallbacks":false}})"));
}

TEST(AiProvider, RoutesOpenCodeGoByConversation) {
  const std::string id = "7be7b86e-61a8-45ab-950f-79ac4b80646d";
  for (const auto *base : { "https://opencode.ai/inference/go/v1/", "https://OPENCODE.AI:443/zen/go/v1" }) {
    for (bool anthropic : { false, true }) {
      auto url = ai::buildAiEndpoint(base, anthropic);
      nlohmann::json body { { "sunshine_session_id", id }, { "stream", !anthropic } };
      std::map<std::string, std::string> headers;
      EXPECT_TRUE(ai::applyChatSession(url, body, headers, [] { return std::string("unexpected"); }));
      EXPECT_EQ(headers.at("x-opencode-session"), id);
      EXPECT_EQ(headers.at("User-Agent"), "Foundation-Sunshine");
      EXPECT_FALSE(body.contains("sunshine_session_id"));
      EXPECT_EQ(body.at("stream"), !anthropic);
    }
  }
}

TEST(AiProvider, ReplacesMissingOrUnsafeChatSessions) {
  for (const auto &value : nlohmann::json::array({ nullptr, 42, "", "7be7b86e-61a8-45ab-950f-79ac4b8064\r\n" })) {
    auto body = nlohmann::json::object();
    if (!value.is_null()) body["sunshine_session_id"] = value;
    std::map<std::string, std::string> headers;
    EXPECT_EQ(ai::applyChatSession("https://opencode.ai/zen/go/v1/chat/completions", body, headers, [] { return std::string("fresh"); }), !value.is_null());
    EXPECT_EQ(headers.at("x-opencode-session"), "fresh");
    EXPECT_TRUE(body.empty());
  }
}

TEST(AiProvider, KeepsSessionMetadataOffOtherUpstreams) {
  for (const auto *base : { "https://example.test/v1", "https://opencode.ai/zen/v1", "https://opencode.ai/zen/gone/v1",
                            "https://opencode.ai.example.test/zen/go/v1", "https://opencode.ai@example.test/zen/go/v1",
                            "http://opencode.ai/inference/go/v1", "https://opencode.ai:8443/inference/go/v1" }) {
    nlohmann::json body { { "sunshine_session_id", "7be7b86e-61a8-45ab-950f-79ac4b80646d" } };
    std::map<std::string, std::string> headers;
    EXPECT_TRUE(ai::applyChatSession(ai::buildAiEndpoint(base, false), body, headers, [] { return std::string("unexpected"); }));
    EXPECT_TRUE(headers.empty()) << base;
    EXPECT_TRUE(body.empty());
  }
}

TEST(AiProvider, NormalizesEndpointSuffixes) {
  EXPECT_EQ(ai::buildAiEndpoint("https://example.test/v1///", false), "https://example.test/v1/chat/completions");
  EXPECT_EQ(ai::buildAiEndpoint("https://example.test/v1/chat/completions/", false), "https://example.test/v1/chat/completions");
  EXPECT_EQ(ai::buildAiEndpoint("https://example.test", true), "https://example.test/v1/messages");
  EXPECT_EQ(ai::buildAiEndpoint("https://example.test/v1/", true), "https://example.test/v1/messages");
  EXPECT_EQ(ai::buildAiEndpoint("https://example.test/messages", true), "https://example.test/messages");
}

TEST(AiProvider, PreservesProviderAndLocalCredentialRules) {
  EXPECT_TRUE(ai::isAnthropicProvider({ { "compatibility", "anthropic-messages" } }));
  EXPECT_TRUE(ai::isAnthropicProvider({ { "provider", "anthropic" } }));
  EXPECT_TRUE(ai::isAnthropicProvider({ { "apiBase", "https://api.anthropic.com" } }));
  EXPECT_FALSE(ai::isAnthropicProvider({ { "provider", "openai" } }));
  EXPECT_FALSE(ai::isApiKeyRequired({ { "provider", "ollama" } }));
  for (const auto *url : { "http://localhost:11434", "http://127.0.0.1:11434", "http://[::1]:11434" }) {
    EXPECT_FALSE(ai::isApiKeyRequired({ { "apiBase", url } }));
  }
  EXPECT_TRUE(ai::isApiKeyRequired({ { "apiBase", "https://example.test/v1" } }));
}

TEST(AiProvider, ConvertsChatRequestWithoutLosingParameters) {
  const nlohmann::json input {
    { "messages", { { { "role", "system" }, { "content", "instructions" } }, { { "role", "user" }, { "content", "hello" } } } },
    { "temperature", 0.4 },
    { "top_p", 0.8 },
    { "stream", false },
    { "max_tokens", 512 },
  };
  const auto output = nlohmann::json::parse(ai::convertToAnthropicFormat(input.dump(), "default-model"));
  EXPECT_EQ(output["system"], "instructions");
  EXPECT_EQ(output["messages"].size(), 1);
  EXPECT_EQ(output["messages"][0], input["messages"][1]);
  EXPECT_EQ(output["model"], "default-model");
  EXPECT_EQ(output["max_tokens"], 512);
  EXPECT_EQ(output["temperature"], input["temperature"]);
  EXPECT_EQ(output["top_p"], input["top_p"]);
  EXPECT_EQ(output["stream"], false);
}

TEST(AiProvider, ConvertsResponseContentAndUsage) {
  const nlohmann::json input {
    { "id", "message-1" },
    { "model", "test-model" },
    { "stop_reason", "end_turn" },
    { "content", { { { "type", "text" }, { "text", "hello " } }, { { "type", "tool_use" } }, { { "type", "text" }, { "text", "world" } } } },
    { "usage", { { "input_tokens", 11 }, { "output_tokens", 7 } } },
  };
  const auto output = nlohmann::json::parse(ai::convertFromAnthropicFormat(input.dump()));
  EXPECT_EQ(output["choices"][0]["message"]["content"], "hello world");
  EXPECT_EQ(output["choices"][0]["finish_reason"], "end_turn");
  EXPECT_EQ(output["usage"]["total_tokens"], 18);
  EXPECT_EQ(output["object"], "chat.completion");
}

TEST(AiProvider, PreservesMalformedPayloadFallback) {
  const std::string malformed = "{not-json";
  EXPECT_EQ(ai::convertToAnthropicFormat(malformed, "model"), malformed);
  EXPECT_EQ(ai::convertFromAnthropicFormat(malformed), malformed);
}
