#include <gtest/gtest.h>
#include <src/remote_usb/dualsense_pipe.h>

namespace {
  using Pipe = remote_usb::dualsense_pipe;
  using Bytes = Pipe::B;
  void
  feed_split(Pipe &pipe, bool local, const Bytes &data) {
    for (auto ch : data) pipe.feed(local, &ch, 1);
  }
  Bytes
  batch(unsigned id) {
    Bytes w(4048);
    Pipe::put(w, 0, 1);
    Pipe::put(w, 4, id);
    Pipe::put(w, 16, 1);
    Pipe::put(w, 24, 3840);
    Pipe::put(w, 32, 10);
    for (int i = 0; i < 10; i++) {
      Pipe::put(w, 3888 + 16 * i, 384 * i);
      Pipe::put(w, 3892 + 16 * i, 384);
    }
    return w;
  }
  void
  connect_pad(Pipe &p, unsigned vidpid) {
    Bytes cmd(40), reply(320);
    Pipe::put(cmd, 0, 0x01118003);
    Pipe::put(reply, 0, 0x01110003);
    Pipe::put(reply, 308, vidpid);
    feed_split(p, true, cmd);
    feed_split(p, false, reply);
    ASSERT_EQ(p.toPad.front(), cmd);
    ASSERT_EQ(p.toWin.front(), reply);
    p.toPad.clear();
    p.toWin.clear();
  }
  TEST(DualSensePipe, OtherDevicesStayTransparent) {
    Pipe p;
    connect_pad(p, 0x054c1234);
    auto w = batch(13);
    p.feed(true, w.data(), w.size());
    ASSERT_TRUE(p.passthrough);
    ASSERT_EQ(p.toPad.front(), w);
    ASSERT_TRUE(p.toWin.empty());
  }
  TEST(DualSensePipe, RequiresLiveReportAndExactShape) {
    Pipe p;
    connect_pad(p, 0x054c0ce6);
    auto w = batch(13);
    feed_split(p, true, w);
    ASSERT_EQ(p.toPad.front(), w);
    p.active = true;
    w = batch(14);
    Pipe::put(w, 3892, 380);
    feed_split(p, true, w);
    ASSERT_EQ(p.toPad.back(), w);
    ASSERT_TRUE(p.toWin.empty());
  }
  TEST(DualSensePipe, TenOutstandingTwoHeldAndHardwareFailure) {
    Pipe p;
    connect_pad(p, 0x054c0ce6);
    p.active = true;
    feed_split(p, true, batch(31));
    ASSERT_TRUE(p.toWin.empty());
    feed_split(p, false, Pipe::completion(batch(31), true));
    ASSERT_TRUE(p.playback_ready);
    p.toWin.clear();
    p.toPad.clear();
    for (int i = 1; i <= 10; i++) feed_split(p, true, batch(i));
    ASSERT_EQ(p.toWin.size(), 8u);
    ASSERT_EQ(p.toPad.size(), 10u);
    ASSERT_EQ(Pipe::get(p.toPad.front(), 40), 0x44533501u);
    feed_split(p, false, Pipe::completion(batch(1), true));
    ASSERT_EQ(p.toWin.size(), 9u);
    ASSERT_EQ(p.outs, 9u);
    feed_split(p, false, Pipe::completion(batch(2), false));
    ASSERT_TRUE(p.broken);
    ASSERT_EQ(p.toWin.size(), 10u);
    ASSERT_NE(Pipe::get(p.toWin.back(), 20), 0u);
    feed_split(p, true, batch(11));
    ASSERT_EQ(p.toPad.size(), 10u);
    ASSERT_NE(Pipe::get(p.toWin.back(), 20), 0u);
  }
  TEST(DualSensePipe, NeverInventReports) {
    Pipe p;
    connect_pad(p, 0x054c0ce6);
    Bytes read(48);
    Pipe::put(read, 0, 1);
    Pipe::put(read, 4, 1);
    Pipe::put(read, 12, 1);
    Pipe::put(read, 16, 4);
    Pipe::put(read, 24, 64);
    auto answer = [&](int seq) {Bytes r(112);Pipe::put(r,0,3);Pipe::put(r,4,Pipe::get(p.toPad.front(),4));p.toPad.pop_front();Pipe::put(r,24,64);r[48]=1;r[55]=seq;feed_split(p,false,r); };
    feed_split(p, true, read);
    answer(1);
    p.toWin.clear();
    Pipe::put(read, 4, 2);
    feed_split(p, true, read);
    ASSERT_EQ(p.toPad.size(), 10u);
    answer(1);
    ASSERT_TRUE(p.toWin.empty());
    answer(2);
    ASSERT_EQ(p.toWin.size(), 1u);
    ASSERT_EQ(Pipe::get(p.toWin.front(), 4), 2u);
    ASSERT_EQ(p.toWin.front()[55], 2);
  }

  TEST(DualSensePipe, PassthroughPausesOnlyTheBlockedDirection) {
    Pipe p;
    connect_pad(p, 0x054c1234);
    Bytes block(128, 42);
    for (int i = 0; i < 300; ++i) {
      ASSERT_TRUE(p.can_read(true));
      p.feed(true, block.data(), block.size());
      ASSERT_FALSE(p.can_read(true));
      ASSERT_TRUE(p.can_read(false));
      p.feed(false, block.data(), block.size());
      ASSERT_FALSE(p.can_read(false));
      p.toWin.pop_front();
      ASSERT_FALSE(p.can_read(true));
      p.toPad.pop_front();
    }
  }
  TEST(DualSensePipe, FailedExporterNeverEarnsCredit) {
    Pipe p;
    connect_pad(p, 0x054c0ce6);
    p.active = true;
    for (unsigned id = 1; id < 5; ++id) {
      feed_split(p, true, batch(id));
      ASSERT_TRUE(p.toWin.empty());
      ASSERT_EQ(p.toPad.back(), batch(id));
    }
    for (unsigned id = 1; id < 5; ++id) {
      auto failed = Pipe::completion(batch(id), false);
      feed_split(p, false, failed);
      ASSERT_EQ(p.toWin.front(), failed);
      p.toWin.clear();
      ASSERT_FALSE(p.playback_ready);
    }
  }
  Bytes
  read_report(unsigned id) {
    Bytes b(48);
    Pipe::put(b, 0, 1);
    Pipe::put(b, 4, id);
    Pipe::put(b, 12, 1);
    Pipe::put(b, 16, 4);
    Pipe::put(b, 24, 64);
    return b;
  }
  TEST(DualSensePipe, PlaybackTimeoutDoesNotDiscardHid) {
    Pipe p;
    connect_pad(p, 0x054c0ce6);
    p.active = p.playback_ready = true;
    for (unsigned id = 1; id <= 10; ++id) p.command(batch(id));
    for (auto &entry : p.pending) entry.second.time -= std::chrono::seconds(1);
    p.command(read_report(20));
    p.expire(Pipe::C::now());
    ASSERT_TRUE(p.broken);
    ASSERT_EQ(p.toWin.size(), 10u);
    ASSERT_NE(Pipe::get(p.toWin.back(), 20), 0u);
    ASSERT_FALSE(p.direct_reads);
    feed_split(p, false, Pipe::completion(batch(2), true));
    ASSERT_EQ(p.toWin.size(), 10u);
    ASSERT_EQ(p.outs, 0u);
    Bytes hid(112);
    Pipe::put(hid, 0, 3);
    Pipe::put(hid, 4, Pipe::get(p.toPad.at(10), 4));
    Pipe::put(hid, 24, 64);
    hid[48] = 1;
    feed_split(p, false, hid);
    EXPECT_EQ(Pipe::get(p.toWin.back(), 4), 20u);
  }
  TEST(DualSensePipe, HidTimeoutFallsBackAndIgnoresStaleSamples) {
    Pipe p;
    connect_pad(p, 0x054c0ce6);
    p.active = true;
    p.command(read_report(12));
    unsigned id = Pipe::get(p.toPad.front(), 4);
    p.expire(Pipe::C::now() + std::chrono::seconds(1));
    ASSERT_TRUE(p.direct_reads);
    ASSERT_FALSE(p.broken);
    ASSERT_EQ(p.toPad.back(), read_report(12));
    Bytes reply(112);
    Pipe::put(reply, 0, 3);
    Pipe::put(reply, 4, id);
    Pipe::put(reply, 24, 64);
    reply[48] = 1;
    feed_split(p, false, reply);
    ASSERT_TRUE(p.toWin.empty());
    Pipe::put(reply, 4, 12);
    feed_split(p, false, reply);
    ASSERT_EQ(p.toWin.front(), reply);
  }
  TEST(DualSensePipe, FailedPrefetchReissuesRemainingReaders) {
    Pipe p;
    connect_pad(p, 0x054c0ce6);
    p.active = true;
    for (unsigned i = 1; i <= 12; ++i) p.command(read_report(i));
    for (unsigned i = 0; i < 10; ++i) {
      Bytes reply(48);
      Pipe::put(reply, 0, 3);
      Pipe::put(reply, 4, Pipe::get(p.toPad[i], 4));
      Pipe::put(reply, 20, unsigned(-5));
      feed_split(p, false, reply);
    }
    ASSERT_TRUE(p.readers.empty());
    ASSERT_EQ(p.toWin.size(), 10u);
    ASSERT_EQ(p.toPad.size(), 12u);
    ASSERT_EQ(p.toPad.back(), read_report(12));
  }
  TEST(DualSensePipe, CancelledInputConsumesLatePayloadWithoutDesync) {
    Pipe p;
    connect_pad(p, 0x054c0ce6);
    p.command(read_report(1));
    Bytes unlink(48);
    Pipe::put(unlink, 0, 2);
    Pipe::put(unlink, 4, 2);
    Pipe::put(unlink, 20, 1);
    p.command(unlink);
    Pipe::put(unlink, 0, 4);
    Pipe::put(unlink, 20, unsigned(-104));
    feed_split(p, false, unlink);
    Bytes reply(112);
    Pipe::put(reply, 0, 3);
    Pipe::put(reply, 4, 1);
    Pipe::put(reply, 24, 64);
    reply[48] = 1;
    feed_split(p, false, reply);
    ASSERT_EQ(p.toWin.size(), 1u);
    p.command(read_report(3));
    Pipe::put(reply, 4, 3);
    feed_split(p, false, reply);
    ASSERT_EQ(p.toWin.back(), reply);
  }

  TEST(DualSensePipe, PreservesBothEdgesAcrossMissingReaders) {
    Pipe p;
    connect_pad(p, 0x054c0ce6);
    auto send = [&](int seq, int buttons) {
      Bytes r(112);
      Pipe::put(r, 0, 3);
      Pipe::put(r, 4, Pipe::get(p.toPad.front(), 4));
      p.toPad.pop_front();
      Pipe::put(r, 24, 64);
      r[48] = 1;
      r[55] = seq;
      r[56] = buttons;
      feed_split(p, false, r);
    };
    p.command(read_report(1));
    send(1, 8);
    p.command(read_report(2));
    p.demand -= std::chrono::seconds(1);
    p.last_delivery -= std::chrono::seconds(1);
    send(2, 8);
    p.toWin.clear();
    send(3, 24);
    send(4, 24);
    send(5, 8);
    ASSERT_TRUE(p.toWin.empty());
    p.command(read_report(3));
    p.command(read_report(4));
    ASSERT_EQ(p.toWin.size(), 2u);
    EXPECT_EQ(p.toWin[0][55], 3);
    EXPECT_EQ(p.toWin[1][55], 5);
    EXPECT_EQ(Pipe::get(p.toWin[1], 4), 4u);
    send(6, 24);
    p.last_delivery -= std::chrono::seconds(1);
    p.command(read_report(5));
    ASSERT_EQ(p.toWin.size(), 2u);
    send(7, 8);
    EXPECT_EQ(p.toWin.back()[55], 7);
  }
  TEST(DualSensePipe, VerificationBudgetAndFailure) {
    Pipe p;
    connect_pad(p, 0x054c0ce6);
    p.active = true;
    for (unsigned id = 1; id <= 11; ++id) p.command(batch(id));
    EXPECT_EQ(p.outs, 10u);
    EXPECT_EQ(p.toPad.size(), 10u);
    p.response(Pipe::completion(batch(1), true));
    EXPECT_EQ(p.outs, 10u);
    EXPECT_EQ(p.toPad.size(), 11u);
    p.response(Pipe::completion(batch(2), false));
    EXPECT_TRUE(p.broken);
    EXPECT_FALSE(p.playback_ready);
    p.expire(Pipe::C::now() + std::chrono::seconds(1));
    EXPECT_EQ(p.outs, 0u);
    EXPECT_EQ(p.toWin.size(), 11u);
    p.response(Pipe::completion(batch(3), true));
    EXPECT_EQ(p.toWin.size(), 11u);
    EXPECT_FALSE(p.playback_ready);
  }

  TEST(DualSensePipe, VerificationTimeoutDoesNotGrantCreditAfterReset) {
    Pipe p;
    connect_pad(p, 0x054c0ce6);
    p.active = true;
    p.command(batch(1));
    Bytes reset(48);
    Pipe::put(reset, 0, 1);
    Pipe::put(reset, 4, 2);
    reset[40] = 1;
    reset[41] = 11;
    reset[44] = 1;
    p.command(reset);
    p.response(Pipe::completion(batch(1), true));
    EXPECT_FALSE(p.playback_ready);
    p.command(batch(3));
    EXPECT_EQ(p.outs, 1u);
    p.expire(Pipe::C::now() + std::chrono::seconds(1));
    ASSERT_TRUE(p.broken);
    EXPECT_EQ(p.outs, 0u);
    EXPECT_EQ(p.toWin.back(), Pipe::completion(batch(3), false));
    p.response(Pipe::completion(batch(3), true));
    EXPECT_FALSE(p.playback_ready);
    EXPECT_EQ(p.toWin.size(), 2u);
  }

  TEST(DualSensePipe, DeferredVerificationKeepsOriginalEpoch) {
    Pipe p;
    connect_pad(p, 0x054c0ce6);
    p.active = true;
    for (unsigned i = 1; i <= 11; ++i) p.command(batch(i));
    Bytes reset(48);
    Pipe::put(reset, 0, 1);
    Pipe::put(reset, 4, 12);
    reset[40] = 1;
    reset[41] = 11;
    reset[44] = 1;
    p.command(reset);
    p.response(Pipe::completion(batch(1), true));
    ASSERT_EQ(p.pending.at(11).epoch, 0u);
    p.response(Pipe::completion(batch(11), true));
    ASSERT_FALSE(p.playback_ready);
    p.command(batch(13));
    ASSERT_EQ(p.pending.at(13).kind, Pipe::verify_out);
    p.response(Pipe::completion(batch(13), true));
    EXPECT_TRUE(p.playback_ready);
  }
  TEST(DualSensePipe, HeldCompletionPrecedesLateUnlink) {
    Pipe p;
    connect_pad(p, 0x054c0ce6);
    p.active = p.playback_ready = true;
    for (unsigned i = 1; i <= 10; ++i) p.command(batch(i));
    Bytes unlink(48);
    Pipe::put(unlink, 0, 2);
    Pipe::put(unlink, 4, 11);
    Pipe::put(unlink, 20, 9);
    p.command(unlink);
    ASSERT_EQ(p.toWin.size(), 8u);
    p.response(Pipe::completion(batch(1), true));
    ASSERT_EQ(p.toWin.size(), 10u);
    EXPECT_EQ(Pipe::get(p.toWin[8], 4), 9u);
    EXPECT_EQ(Pipe::get(p.toWin[9], 4), 11u);
    EXPECT_EQ(Pipe::get(p.toWin[9], 20), unsigned(-2));
  }

  TEST(DualSensePipe, BlockedWriteDropsExpiredUnsentPlaybackOnly) {
    for (bool verified : { false, true }) {
      Pipe p;
      connect_pad(p, 0x054c0ce6);
      p.active = true;
      p.playback_ready = verified;
      p.command(batch(1));
      p.command(batch(2));
      p.expire(Pipe::C::now() + std::chrono::seconds(1));
      ASSERT_EQ(p.toPad.size(), 2u);
      // The first write completes after the deadline. No second write started.
      p.toPad.pop_front();
      p.command(read_report(3));
      p.prepare_device_write(Pipe::C::now());
      ASSERT_FALSE(p.toPad.empty());
      EXPECT_EQ(Pipe::get(p.toPad.front(), 16), 4u);
      EXPECT_FALSE(p.pending.contains(2));
      EXPECT_TRUE(p.pending.contains(1));
      p.response(Pipe::completion(batch(1), true));
      EXPECT_FALSE(p.pending.contains(1));
      EXPECT_EQ(p.toWin.size(), 2u);
    }
  }
  TEST(DualSensePipe, WriteCompletionExpiresBacklogBeforeNextTimerTick) {
    for (bool verified : { false, true }) {
      Pipe p;
      connect_pad(p, 0x054c0ce6);
      p.active = true;
      p.playback_ready = verified;
      p.command(batch(1));
      p.command(batch(2));
      ASSERT_EQ(p.toPad.size(), 2u);
      p.toPad.pop_front();
      p.prepare_device_write(Pipe::C::now() + std::chrono::milliseconds(950));
      EXPECT_TRUE(p.toPad.empty());
      EXPECT_TRUE(p.broken);
      EXPECT_EQ(p.outs, 0u);
      EXPECT_FALSE(p.pending.contains(2));
      EXPECT_TRUE(p.pending.contains(1));
      ASSERT_EQ(p.toWin.size(), 2u);
      for (const auto &reply : p.toWin) EXPECT_EQ(Pipe::get(reply, 20) == 0, verified);
      p.response(Pipe::completion(batch(1), true));
      EXPECT_TRUE(p.pending.empty());
      EXPECT_EQ(p.toWin.size(), 2u);
    }
  }
}  // namespace
