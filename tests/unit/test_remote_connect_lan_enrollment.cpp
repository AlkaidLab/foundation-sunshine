#include <algorithm>
#include <memory>
#include <stdexcept>
#include <vector>

#include <gtest/gtest.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>

#include "src/remote_connect/lan_enrollment.h"

namespace {
  using namespace remote_connect;
  using key_t = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;
  using ctx_t = std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)>;

  lan_client_identity_t identity() {
    lan_client_identity_t result { "device-1", {} };
    result.certificate_sha256.fill(0x42);
    return result;
  }

  struct client_t {
    lan_bytes_t private_key {};
    lan_bytes_t public_key {};
    explicit client_t(std::uint8_t seed = 0x57) {
      private_key.fill(seed);
      key_t key(EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, nullptr, private_key.data(), private_key.size()), EVP_PKEY_free);
      std::size_t size = public_key.size();
      if (!key || EVP_PKEY_get_raw_public_key(key.get(), public_key.data(), &size) != 1 || size != public_key.size()) {
        throw std::runtime_error("Unable to create test X25519 key");
      }
    }
    lan_bytes_t proof(const lan_challenge_t &challenge) const {
      key_t client(EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, nullptr, private_key.data(), private_key.size()), EVP_PKEY_free);
      key_t host(EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, nullptr, challenge.host_ephemeral_public_key.data(), 32), EVP_PKEY_free);
      ctx_t ctx(client ? EVP_PKEY_CTX_new(client.get(), nullptr) : nullptr, EVP_PKEY_CTX_free);
      lan_bytes_t shared {};
      std::size_t size = shared.size();
      if (!client || !host || !ctx || EVP_PKEY_derive_init(ctx.get()) != 1 || EVP_PKEY_derive_set_peer(ctx.get(), host.get()) != 1 ||
          EVP_PKEY_derive(ctx.get(), shared.data(), &size) != 1 || size != shared.size()) throw std::runtime_error("Unable to derive test key");
    constexpr char label[] = "SUNSHINE-VPLUS-LAN-ENROLL-V1";
      std::vector<std::uint8_t> transcript(label, label + sizeof(label));
      transcript.insert(transcript.end(), challenge.challenge.begin(), challenge.challenge.end());
      transcript.insert(transcript.end(), challenge.host_ephemeral_public_key.begin(), challenge.host_ephemeral_public_key.end());
      transcript.insert(transcript.end(), public_key.begin(), public_key.end());
      lan_bytes_t result {};
      unsigned int length = 0;
      if (!HMAC(EVP_sha256(), shared.data(), static_cast<int>(shared.size()), transcript.data(), transcript.size(), result.data(), &length) ||
          length != result.size()) throw std::runtime_error("Unable to create test proof");
      return result;
    }
  };
}  // namespace

TEST(RemoteConnectLanEnrollment, ProofIsBoundToIdentityAndSingleUse) {
  lan_enrollment_t sessions;
  client_t client;
  const auto c = sessions.issue(identity());
  ASSERT_TRUE(c);
  auto wrong = identity();
  wrong.certificate_sha256[0] ^= 1;
  EXPECT_FALSE(sessions.complete(wrong, c->challenge, client.public_key, client.proof(*c)));
  const auto result = sessions.complete(identity(), c->challenge, client.public_key, client.proof(*c));
  ASSERT_TRUE(result);
  EXPECT_EQ(result->identity().uuid, identity().uuid);
  EXPECT_EQ(result->identity().certificate_sha256, identity().certificate_sha256);
  EXPECT_EQ(result->public_key(), client.public_key);
  EXPECT_FALSE(sessions.complete(identity(), c->challenge, client.public_key, client.proof(*c)));
}

TEST(RemoteConnectLanEnrollment, BadProofBurnsChallengeAndLowOrderKeyFails) {
  lan_enrollment_t sessions;
  client_t client;
  auto c = sessions.issue(identity());
  ASSERT_TRUE(c);
  auto proof = client.proof(*c);
  proof[0] ^= 1;
  EXPECT_FALSE(sessions.complete(identity(), c->challenge, client.public_key, proof));
  EXPECT_FALSE(sessions.complete(identity(), c->challenge, client.public_key, client.proof(*c)));
  c = sessions.issue(identity());
  ASSERT_TRUE(c);
  lan_bytes_t low_order {};
  low_order[0] = 1;
  EXPECT_FALSE(sessions.complete(identity(), c->challenge, low_order, {}));
}

TEST(RemoteConnectLanEnrollment, ChallengesExpireAndAreBounded) {
  auto now = lan_enrollment_t::clock_t::time_point {};
  lan_enrollment_t sessions([&] { return now; });
  client_t client;
  const auto c = sessions.issue(identity());
  ASSERT_TRUE(c);
  now += std::chrono::seconds(30);
  EXPECT_FALSE(sessions.complete(identity(), c->challenge, client.public_key, client.proof(*c)));
  for (int i = 0; i < 32; ++i) ASSERT_TRUE(sessions.issue(identity()));
  EXPECT_FALSE(sessions.issue(identity()));
  now += std::chrono::seconds(30);
  EXPECT_TRUE(sessions.issue(identity()));
}

TEST(RemoteConnectLanEnrollment, StrictHexAndStableAddressAssignment) {
  const auto value = identity().certificate_sha256;
  const auto hex = format_lan_hex(value);
  EXPECT_EQ(parse_lan_hex(hex), value);
  EXPECT_FALSE(parse_lan_hex(hex.substr(1)));
  EXPECT_FALSE(parse_lan_hex(std::string(64, 'A')));
  EXPECT_FALSE(parse_lan_hex(std::string(64, 'g')));
  EXPECT_GE(lan_client_octet(value), 2);
  EXPECT_LE(lan_client_octet(value), 254);
  EXPECT_EQ(lan_client_octet(value), lan_client_octet(value));
}

TEST(RemoteConnectLanEnrollment, ApprovalIsBoundToTheObservedConnection) {
  lan_enrollment_t sessions;
  auto id = identity();
  id.source = { source_kind_e::overlay, "EasyTier", "100.64.10.7", "first" };
  client_t client;
  const auto challenge = sessions.issue(id);
  ASSERT_TRUE(challenge);
  const auto proof = client.proof(*challenge);
  auto other = id;
  other.source.provider = "Other";
  EXPECT_FALSE(sessions.complete(other, challenge->challenge, client.public_key, proof));
  const auto proven = sessions.complete(id, challenge->challenge, client.public_key, proof);
  ASSERT_TRUE(proven);
  const auto waiting = sessions.request_approval(*proven, challenge->challenge);
  ASSERT_TRUE(waiting);
  EXPECT_EQ(waiting->identity.source, id.source);
  sessions.clear_invite_approvals("different");
  EXPECT_TRUE(sessions.pending_approval(id.uuid));
  sessions.clear_invite_approvals("first");
  EXPECT_FALSE(sessions.approve(id.uuid, waiting->request_id));
}

TEST(RemoteConnectLanEnrollment, SwitchingNetworksRequiresAFreshApproval) {
  lan_enrollment_t sessions;
  auto id = identity();
  client_t client;
  id.source = { source_kind_e::lan, "", "192.168.5.7", "" };
  const auto first = sessions.issue(id);
  ASSERT_TRUE(first);
  const auto local = sessions.complete(id, first->challenge, client.public_key, client.proof(*first));
  ASSERT_TRUE(local);
  ASSERT_TRUE(sessions.request_approval(*local, first->challenge));
  ASSERT_TRUE(sessions.approve(id.uuid, first->challenge));

  id.source = { source_kind_e::overlay, "EasyTier", "100.64.10.7", "invite" };
  const auto next = sessions.issue(id);
  ASSERT_TRUE(next);
  const auto remote = sessions.complete(id, next->challenge, client.public_key, client.proof(*next));
  ASSERT_TRUE(remote);
  const auto waiting = sessions.request_approval(*remote, next->challenge);
  ASSERT_TRUE(waiting);
  EXPECT_FALSE(waiting->approved);
  EXPECT_EQ(waiting->request_id, next->challenge);
  EXPECT_EQ(waiting->identity.source, id.source);
  EXPECT_FALSE(sessions.approve(id.uuid, first->challenge));
}

TEST(RemoteConnectLanEnrollment, ApprovalIsBoundToProvenKeyAndExpires) {
  auto now = lan_enrollment_t::clock_t::time_point {};
  lan_enrollment_t sessions([&] { return now; });
  const auto id = identity();
  client_t original;
  client_t copy(0x6f);
  const auto challenge = sessions.issue(id);
  const auto other_challenge = sessions.issue(id);
  ASSERT_TRUE(challenge);
  ASSERT_TRUE(other_challenge);
  const auto proven = sessions.complete(id, challenge->challenge, original.public_key, original.proof(*challenge));
  const auto other = sessions.complete(id, other_challenge->challenge, copy.public_key, copy.proof(*other_challenge));
  ASSERT_TRUE(proven);
  ASSERT_TRUE(other);

  const auto waiting = sessions.request_approval(*proven, challenge->challenge);
  ASSERT_TRUE(waiting);
  EXPECT_FALSE(waiting->approved);
  EXPECT_FALSE(sessions.approve(id.uuid, other_challenge->challenge));
  EXPECT_FALSE(sessions.request_approval(*other, other_challenge->challenge));

  ASSERT_TRUE(sessions.approve(id.uuid, waiting->request_id));
  EXPECT_FALSE(sessions.pending_approval(id.uuid));
  const auto retry = sessions.request_approval(*proven, other_challenge->challenge);
  ASSERT_TRUE(retry);
  EXPECT_EQ(retry->request_id, waiting->request_id);
  EXPECT_TRUE(retry->approved);
  EXPECT_FALSE(sessions.request_approval(*other, other_challenge->challenge));

  now += std::chrono::minutes(3);
  EXPECT_FALSE(sessions.approve(id.uuid, waiting->request_id));
  const auto fresh = sessions.request_approval(*other, other_challenge->challenge);
  ASSERT_TRUE(fresh);
  EXPECT_FALSE(fresh->approved);
  sessions.clear_approvals(id.uuid);
  EXPECT_FALSE(sessions.approve(id.uuid, fresh->request_id));
}
