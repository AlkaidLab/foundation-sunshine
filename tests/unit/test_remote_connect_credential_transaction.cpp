#include <atomic>
#include <limits>
#include <mutex>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "src/remote_connect/credential_transaction.h"
#include "src/remote_connect/device_authorization.h"
#include "src/remote_connect/host_key.h"

namespace {
  namespace tx = remote_connect::credential_transaction;

  tx::device_t
  device(std::string id, std::uint8_t byte) {
    tx::device_t value;
    value.id = std::move(id);
    value.easytier_public_key.fill(byte);
    value.gamestream_certificate_sha256.fill(static_cast<std::uint8_t>(byte + 50));
    return value;
  }

  tx::transaction_id_t
  id(std::uint8_t byte) {
    tx::transaction_id_t value {};
    value[0] = byte;
    return value;
  }

  struct fake_store_t {
    std::mutex mutex;
    tx::record_t durable;
    bool fail_next = false;

    tx::record_t snapshot() {
      std::lock_guard lock(mutex);
      return durable;
    }

    bool write(const tx::event_t &event) {
      std::lock_guard lock(mutex);
      const auto next = tx::reduce(durable, event);
      if (!next || fail_next) {
        fail_next = false;
        return false;
      }
      durable = *next;
      return true;
    }
  };

  // Deliberately no real processes, network, credentials, ACLs or files.
  struct fake_core_t {
    bool gate_open = false;
    bool running = false;
    bool fail_start = false;
    std::map<std::string, tx::device_t> loaded;

    void close_gate() { gate_open = false; }
    void stop() { EXPECT_FALSE(gate_open); running = false; loaded.clear(); }
    bool start(const std::map<std::string, tx::device_t> &devices) {
      EXPECT_FALSE(gate_open);
      EXPECT_FALSE(running);
      if (fail_start) { fail_start = false; return false; }
      loaded = devices;
      running = true;
      return true;
    }
    void open_gate() { EXPECT_TRUE(running); gate_open = true; }
    void crash() { gate_open = false; running = false; loaded.clear(); }
  };

  tx::event_t
  event(tx::action_t action, const tx::record_t &record, tx::transaction_id_t transaction) {
    return {action, record.revision, transaction, std::nullopt, {}};
  }

  TEST(DeviceAuthorizationRecovery, ResumesWhenFinalRecoveryWriteFailed) {
    auto prepare = event(tx::action_t::prepare_add, {}, id(7));
    prepare.candidate = device("interrupted", 1);
    auto pending = tx::reduce({}, prepare);
    ASSERT_TRUE(pending);
    auto durable = *pending;

    bool allow_finish = false;
    std::vector<tx::phase_t> writes;
    std::vector<std::vector<std::string>> applied;
    remote_connect::device_authorization_effects_t effects;
    effects.persist = [&](const tx::record_t &next) {
      writes.push_back(next.phase);
      if (next.phase == tx::phase_t::stable && !allow_finish) return false;
      durable = next;
      return true;
    };
    effects.apply = [&](const std::vector<std::string> &keys) {
      applied.push_back(keys);
      return true;
    };

    remote_connect::device_authorizer_t before_restart(effects);
    EXPECT_FALSE(before_restart.adopt(durable).success);
    ASSERT_EQ(durable.phase, tx::phase_t::recovery_closed);
    EXPECT_TRUE(applied.empty());

    allow_finish = true;
    writes.clear();
    remote_connect::device_authorizer_t after_restart(effects);
    ASSERT_TRUE(after_restart.adopt(durable).success);
    EXPECT_EQ(writes, std::vector<tx::phase_t> {tx::phase_t::stable});
    EXPECT_EQ(durable.phase, tx::phase_t::stable);
    EXPECT_TRUE(durable.active.empty());
    EXPECT_FALSE(durable.candidate);
    ASSERT_EQ(applied.size(), 1);
    EXPECT_TRUE(applied.front().empty());
  }

  TEST(DeviceAuthorizationRecovery, KeepsRevocationAfterUnconfirmedPublication) {
    const auto revoked = device("phone", 0x33);
    const auto remaining = device("other", 0x55);
    tx::record_t visible;
    visible.active.emplace(revoked.id, revoked);
    visible.active.emplace(remaining.id, remaining);

    std::vector<std::vector<std::string>> applied;
    remote_connect::device_authorization_effects_t effects;
    effects.persist = [&](const tx::record_t &next) {
      visible = next;
      // The replacement is visible before the directory sync reports failure.
      return next.phase != tx::phase_t::revoke_pending;
    };
    effects.apply = [&](const std::vector<std::string> &keys) {
      applied.push_back(keys);
      return true;
    };
    effects.next_transaction_id = [] { return id(7); };

    remote_connect::device_authorizer_t authorizer(effects);
    ASSERT_TRUE(authorizer.adopt(visible).success);
    applied.clear();

    EXPECT_FALSE(authorizer.revoke(revoked.id).success);
    EXPECT_FALSE(authorizer.authorized_keys());
    EXPECT_TRUE(applied.empty());
    ASSERT_EQ(visible.phase, tx::phase_t::revoke_pending);
    EXPECT_FALSE(visible.active.contains(revoked.id));

    ASSERT_TRUE(authorizer.adopt(visible).success);
    EXPECT_EQ(visible.phase, tx::phase_t::stable);
    EXPECT_FALSE(visible.active.contains(revoked.id));
    EXPECT_EQ(applied, std::vector<std::vector<std::string>> {{std::string(64, '5')}});
  }

  TEST(CredentialTransaction, FailedAddRollsBackOldSnapshotBehindClosedGate) {
    fake_store_t store;
    store.durable.active.emplace("old", device("old", 1));
    fake_core_t core;
    ASSERT_TRUE(core.start(store.snapshot().active));
    core.open_gate();
    core.close_gate();
    auto prepare = event(tx::action_t::prepare_add, store.snapshot(), id(1));
    prepare.candidate = device("new", 2);
    ASSERT_TRUE(store.write(prepare));
    EXPECT_FALSE(store.snapshot().active.contains("new"));
    core.stop();
    auto intended = store.snapshot().active;
    intended.emplace("new", *store.snapshot().candidate);
    core.fail_start = true;
    EXPECT_FALSE(core.start(intended));
    ASSERT_TRUE(store.write(event(tx::action_t::abort_add, store.snapshot(), id(1))));
    EXPECT_EQ(store.snapshot().phase, tx::phase_t::add_rollback_closed);
    EXPECT_FALSE(core.gate_open);
    ASSERT_TRUE(core.start(store.snapshot().active));
    ASSERT_TRUE(store.write(event(tx::action_t::finish_closed, store.snapshot(), id(1))));
    core.open_gate();
    EXPECT_TRUE(core.loaded.contains("old"));
    EXPECT_FALSE(core.loaded.contains("new"));
    EXPECT_EQ(store.snapshot().phase, tx::phase_t::stable);
  }

  TEST(CredentialTransaction, FailedRollbackStaysClosedAndCannotFinishWithoutTrustedEvent) {
    fake_store_t store;
    store.durable.active.emplace("old", device("old", 1));
    fake_core_t core;
    auto prepare = event(tx::action_t::prepare_add, store.snapshot(), id(1));
    prepare.candidate = device("new", 2);
    ASSERT_TRUE(store.write(prepare));
    ASSERT_TRUE(store.write(event(tx::action_t::abort_add, store.snapshot(), id(1))));
    core.fail_start = true;
    EXPECT_FALSE(core.start(store.snapshot().active));
    // No finish event is sent by the adapter when core activation fails.
    EXPECT_EQ(store.snapshot().phase, tx::phase_t::add_rollback_closed);
    EXPECT_FALSE(core.gate_open);
    EXPECT_FALSE(core.running);
  }

  TEST(CredentialTransaction, CrashBeforeCommitRestoresOldAfterCommitRestoresNew) {
    for (const bool committed : {false, true}) {
      fake_store_t store;
      store.durable.active.emplace("old", device("old", 1));
      fake_core_t core;
      auto prepare = event(tx::action_t::prepare_add, store.snapshot(), id(3));
      prepare.candidate = device("new", 2);
      ASSERT_TRUE(store.write(prepare));
      auto desired = store.snapshot().active;
      desired.emplace("new", *store.snapshot().candidate);
      ASSERT_TRUE(core.start(desired));
      ASSERT_TRUE(store.write(event(tx::action_t::add_verified, store.snapshot(), id(3))));
      if (committed) {
        ASSERT_TRUE(store.write(event(tx::action_t::commit_add, store.snapshot(), id(3))));
      }
      core.crash();
      ASSERT_TRUE(store.write(event(tx::action_t::recover_closed, store.snapshot(), id(3))));
      EXPECT_EQ(store.snapshot().phase, tx::phase_t::recovery_closed);
      EXPECT_FALSE(core.gate_open);
      EXPECT_EQ(store.snapshot().active.contains("new"), committed);
      ASSERT_TRUE(core.start(store.snapshot().active));
      ASSERT_TRUE(store.write(event(tx::action_t::finish_closed, store.snapshot(), id(3))));
      core.open_gate();
      EXPECT_EQ(core.loaded.contains("new"), committed);
    }
  }

  TEST(CredentialTransaction, RevocationFailureAndCrashNeverRestoreRevokedKey) {
    fake_store_t store;
    const auto revoked = device("phone", 4);
    store.durable.active.emplace(revoked.id, revoked);
    store.durable.active.emplace("other", device("other", 5));
    fake_core_t core;
    ASSERT_TRUE(core.start(store.snapshot().active));
    core.open_gate();
    core.close_gate();
    auto revoke = event(tx::action_t::prepare_revoke, store.snapshot(), id(4));
    revoke.target_id = revoked.id;
    ASSERT_TRUE(store.write(revoke)); // durable removal precedes activation
    EXPECT_FALSE(store.snapshot().active.contains("phone"));
    core.stop();
    core.fail_start = true;
    EXPECT_FALSE(core.start(store.snapshot().active));
    EXPECT_FALSE(store.write(event(tx::action_t::abort_add, store.snapshot(), id(4))));
    core.crash();
    ASSERT_TRUE(store.write(event(tx::action_t::recover_closed, store.snapshot(), id(4))));
    EXPECT_FALSE(store.snapshot().active.contains("phone"));
    ASSERT_TRUE(core.start(store.snapshot().active));
    ASSERT_TRUE(store.write(event(tx::action_t::finish_closed, store.snapshot(), id(4))));
    core.open_gate();
    EXPECT_FALSE(core.loaded.contains("phone"));
    EXPECT_TRUE(core.loaded.contains("other"));
    auto attempt = event(tx::action_t::prepare_add, store.snapshot(), id(5));
    attempt.candidate = revoked;
    EXPECT_TRUE(store.write(attempt));
  }

  TEST(CredentialTransaction, EveryDurableRevocationPhaseRecoversWithoutResurrection) {
    for (int stop_after = 0; stop_after < 3; ++stop_after) {
      fake_store_t store;
      store.durable.active.emplace("phone", device("phone", 4));
      store.durable.active.emplace("other", device("other", 5));
      auto revoke = event(tx::action_t::prepare_revoke, store.snapshot(), id(7));
      revoke.target_id = "phone";
      ASSERT_TRUE(store.write(revoke));
      if (stop_after >= 1) {
        ASSERT_TRUE(store.write(event(tx::action_t::revoke_verified, store.snapshot(), id(7))));
      }
      if (stop_after >= 2) {
        ASSERT_TRUE(store.write(event(tx::action_t::commit_revoke, store.snapshot(), id(7))));
      }
      fake_core_t core;
      core.crash();
      ASSERT_TRUE(store.write(event(tx::action_t::recover_closed, store.snapshot(), id(7))));
      EXPECT_FALSE(store.snapshot().active.contains("phone"));
      ASSERT_TRUE(core.start(store.snapshot().active));
      ASSERT_TRUE(store.write(event(tx::action_t::finish_closed, store.snapshot(), id(7))));
      core.open_gate();
      EXPECT_FALSE(core.loaded.contains("phone"));
      EXPECT_TRUE(core.loaded.contains("other"));
    }
  }

  TEST(CredentialTransaction, RejectsPersistedRevocationWithActiveTarget) {
    const auto revoked = device("phone", 4);
    for (const auto phase : {tx::phase_t::revoke_pending, tx::phase_t::revoke_verified_closed, tx::phase_t::revoke_committed_closed}) {
      SCOPED_TRACE(static_cast<int>(phase));
      tx::record_t record;
      record.phase = phase;
      record.transaction_id = id(7);
      record.revoke_target = revoked.id;
      const auto recovery = event(tx::action_t::recover_closed, record, record.transaction_id);
      ASSERT_TRUE(tx::valid(record));
      ASSERT_TRUE(tx::reduce(record, recovery));

      record.active.emplace(revoked.id, revoked);
      EXPECT_FALSE(tx::valid(record));
      EXPECT_FALSE(tx::reduce(record, recovery));
    }
  }

  TEST(CredentialTransaction, FailedRevocationPersistenceCannotBeAcknowledged) {
    fake_store_t store;
    store.durable.active.emplace("phone", device("phone", 4));
    fake_core_t core;
    ASSERT_TRUE(core.start(store.snapshot().active));
    core.open_gate();
    core.close_gate();
    auto revoke = event(tx::action_t::prepare_revoke, store.snapshot(), id(4));
    revoke.target_id = "phone";
    store.fail_next = true;
    EXPECT_FALSE(store.write(revoke));
    EXPECT_TRUE(store.snapshot().active.contains("phone"));
    EXPECT_FALSE(core.gate_open);
    // No acknowledgement or core reopening is performed after the failed write.
  }

  TEST(CredentialTransaction, FailedPersistenceAndReplayDoNotCommit) {
    fake_store_t store;
    store.durable.active.emplace("old", device("old", 1));
    auto prepare = event(tx::action_t::prepare_add, store.snapshot(), id(1));
    prepare.candidate = device("new", 2);
    store.fail_next = true;
    EXPECT_FALSE(store.write(prepare));
    EXPECT_EQ(store.snapshot().revision, std::uint64_t {0});
    ASSERT_TRUE(store.write(prepare));
    EXPECT_FALSE(store.write(prepare));
    EXPECT_FALSE(store.write(event(tx::action_t::add_verified, store.snapshot(), id(2))));
    ASSERT_TRUE(store.write(event(tx::action_t::abort_add, store.snapshot(), id(1))));
    ASSERT_TRUE(store.write(event(tx::action_t::finish_closed, store.snapshot(), id(1))));
    prepare = event(tx::action_t::prepare_add, store.snapshot(), id(1));
    prepare.candidate = device("new", 2);
    EXPECT_FALSE(store.write(prepare));
  }

  TEST(CredentialTransaction, IssuingAKeyPairRequiresTheSameIdentityAndSurvivesInterruptedApply) {
    tx::record_t record;
    const auto original = device("phone", 1);
    record.active.emplace(original.id, original);
    auto issue = event(tx::action_t::issue_key_pair, record, id(1));
    issue.candidate = original;
    EXPECT_FALSE(tx::reduce(record, issue));
    const auto pair = remote_connect::host_key::generate();
    ASSERT_TRUE(pair);
    issue.candidate->easytier_public_key = pair->public_key;
    issue.candidate->easytier_private_key = pair->private_key;
    issue.candidate->gamestream_certificate_sha256[0] ^= 1;
    EXPECT_FALSE(tx::reduce(record, issue));
    issue.candidate->gamestream_certificate_sha256 = original.gamestream_certificate_sha256;
    const auto committed = tx::reduce(record, issue);
    ASSERT_TRUE(committed);
    const auto recovering = tx::reduce(*committed, event(tx::action_t::recover_closed, *committed, id(1)));
    ASSERT_TRUE(recovering);
    const auto recovered = tx::reduce(*recovering, event(tx::action_t::finish_closed, *recovering, id(1)));
    ASSERT_TRUE(recovered);
    EXPECT_EQ(recovered->active.at(original.id), *issue.candidate);
    issue.expected_revision = recovered->revision;
    issue.transaction_id = id(2);
    EXPECT_FALSE(tx::reduce(*recovered, issue));
  }

  TEST(CredentialTransaction, RejectsCandidateReusingActiveCertificate) {
    fake_store_t store;
    const auto first = device("phone-a", 1);
    store.durable.active.emplace(first.id, first);
    auto prepare = event(tx::action_t::prepare_add, store.snapshot(), id(1));
    auto second = device("phone-b", 2);
    second.gamestream_certificate_sha256 = first.gamestream_certificate_sha256;
    prepare.candidate = second;
    EXPECT_FALSE(store.write(prepare));
    EXPECT_EQ(store.snapshot().revision, std::uint64_t {0});
    EXPECT_EQ(store.snapshot().active.size(), std::size_t {1});
  }

  TEST(CredentialTransaction, AnUnpairedDeviceMayEnrollAgainWithTheSameCertificate) {
    fake_store_t store;
    const auto first = device("old-phone", 1);
    store.durable.active.emplace(first.id, first);
    auto revoke = event(tx::action_t::prepare_revoke, store.snapshot(), id(1));
    revoke.target_id = first.id;
    ASSERT_TRUE(store.write(revoke));
    ASSERT_TRUE(store.write(event(tx::action_t::revoke_verified, store.snapshot(), id(1))));
    ASSERT_TRUE(store.write(event(tx::action_t::commit_revoke, store.snapshot(), id(1))));
    ASSERT_TRUE(store.write(event(tx::action_t::finish_closed, store.snapshot(), id(1))));
    auto prepare = event(tx::action_t::prepare_add, store.snapshot(), id(2));
    auto second = device("new-phone", 2);
    second.gamestream_certificate_sha256 = first.gamestream_certificate_sha256;
    prepare.candidate = second;
    EXPECT_TRUE(store.write(prepare));
  }

  TEST(CredentialTransaction, RejectsPersistedDuplicateCertificatesAmongActiveDevicesAndCandidate) {
    tx::record_t record;
    const auto first = device("first", 1);
    auto second = device("second", 2);
    second.gamestream_certificate_sha256 = first.gamestream_certificate_sha256;
    record.active.emplace(first.id, first);
    record.active.emplace(second.id, second);
    const auto recovery = event(tx::action_t::recover_closed, record, id(1));
    EXPECT_FALSE(tx::reduce(record, recovery));
    record.active.erase(second.id);
    record.phase = tx::phase_t::add_prepared;
    record.transaction_id = id(1);
    record.candidate = second;
    EXPECT_FALSE(tx::reduce(record, recovery));
  }

  TEST(CredentialTransaction, ConcurrentCompareAndPersistAllowsOnlyOneMutation) {
    fake_store_t store;
    std::atomic<bool> start {false};
    std::atomic<int> writes {0};
    std::vector<std::thread> threads;
    for (int i = 1; i <= 24; ++i) threads.emplace_back([&, i] {
      tx::event_t prepare {tx::action_t::prepare_add, 0, id(static_cast<std::uint8_t>(i)), device("device-" + std::to_string(i), static_cast<std::uint8_t>(i)), {}};
      while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
      if (store.write(prepare)) ++writes;
    });
    start.store(true, std::memory_order_release);
    for (auto &thread : threads) thread.join();
    EXPECT_EQ(writes.load(), 1);
    EXPECT_EQ(store.snapshot().revision, std::uint64_t {1});
    EXPECT_EQ(store.snapshot().phase, tx::phase_t::add_prepared);
    EXPECT_TRUE(store.snapshot().active.empty());
  }

  TEST(CredentialTransaction, RejectsMalformedRecordsAndRevisionOverflow) {
    tx::record_t record;
    auto prepare = event(tx::action_t::prepare_add, record, id(1));
    prepare.candidate = device("ok", 1);
    record.phase = static_cast<tx::phase_t>(255);
    EXPECT_FALSE(tx::reduce(record, prepare));
    record = {};
    record.revision = std::numeric_limits<std::uint64_t>::max();
    prepare.expected_revision = record.revision;
    EXPECT_FALSE(tx::reduce(record, prepare));
    record = {};
    record.active.emplace("different-id", device("wrong", 2));
    prepare.expected_revision = 0;
    EXPECT_FALSE(tx::reduce(record, prepare));
  }

  TEST(CredentialTransaction, FullRecordRejectsEnrollmentAndStillRevokes) {
    tx::record_t record;
    const auto make_device = [](std::uint16_t index) {
      auto value = device("device-" + std::to_string(index), 17);
      value.easytier_public_key[0] = value.gamestream_certificate_sha256[0] = static_cast<std::uint8_t>(index);
      value.easytier_public_key[1] = value.gamestream_certificate_sha256[1] = static_cast<std::uint8_t>(index >> 8);
      return value;
    };
    for (std::uint16_t index = 0; index < 1024; ++index) {
      const auto value = make_device(index);
      record.active.emplace(value.id, value);
    }
    ASSERT_TRUE(tx::valid(record));

    auto prepare = event(tx::action_t::prepare_add, record, id(1));
    prepare.candidate = make_device(1024);
    EXPECT_FALSE(tx::reduce(record, prepare));

    auto revoke = event(tx::action_t::prepare_revoke, record, id(2));
    revoke.target_id = "device-1023";
    const auto after = tx::reduce(record, revoke);
    ASSERT_TRUE(after);
    EXPECT_EQ(after->active.size(), 1023u);
    EXPECT_FALSE(after->active.contains("device-1023"));
    ASSERT_TRUE(after->revoke_target);
    EXPECT_EQ(*after->revoke_target, "device-1023");
  }
}  // namespace
