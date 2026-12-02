#include <gtest/gtest.h>

#include "rf/disk.h"
#include "rf/faults.h"

using namespace rf;

TEST(Disk, UnsyncedWritesAreVisibleButNotDurable) {
  Disk d;
  Rng r(1);
  d.append("f", "abc");
  EXPECT_EQ(d.read("f"), "abc");
  d.crash(r, false, false);
  EXPECT_EQ(d.read("f"), "");
}

TEST(Disk, FsyncedWritesSurviveCrash) {
  Disk d;
  Rng r(1);
  d.append("f", "abc");
  d.make_durable("f", d.pending_ops("f"));
  d.append("f", "def");
  d.crash(r, false, false);
  EXPECT_EQ(d.read("f"), "abc");
}

TEST(Disk, FsyncCoversOnlyWritesIssuedBeforeIt) {
  Disk d;
  Rng r(1);
  d.append("f", "a");
  const auto covered = d.pending_ops("f");
  d.append("f", "b");  // issued after the fsync call
  d.make_durable("f", covered);
  d.crash(r, false, false);
  EXPECT_EQ(d.read("f"), "a");
}

TEST(Disk, TornWriteKeepsAStrictPrefixPossiblyZeroFilled) {
  for (std::uint64_t seed = 1; seed < 200; ++seed) {
    Disk d;
    Rng r(seed);
    d.append("f", "0123456789");
    d.crash(r, true, false);
    const std::string& s = d.read("f");
    ASSERT_GE(s.size(), 1u);
    ASSERT_LE(s.size(), 10u);
    std::size_t i = 0;
    while (i < s.size() && s[i] != '\0') { ASSERT_EQ(s[i], "0123456789"[i]); ++i; }
    while (i < s.size()) { ASSERT_EQ(s[i], '\0'); ++i; }
    ASSERT_NE(s, "0123456789");
  }
}

TEST(Disk, CorruptionFlipsExactlyOneBit) {
  Disk d;
  Rng r(3);
  d.append("f", std::string(64, 'x'));
  d.make_durable("f", 1);
  d.crash(r, false, true);
  int diff = 0;
  for (char c : d.read("f")) diff += __builtin_popcount(static_cast<unsigned char>(c ^ 'x'));
  EXPECT_EQ(diff, 1);
}

TEST(FaultPlan, TextRoundTrip) {
  const auto plan = FaultPlan::generate(Rng(9), FaultProfile{}, 3, 10 * kSec, 3 * kSec);
  ASSERT_FALSE(plan.events.empty());
  const auto back = FaultPlan::from_text(plan.to_text());
  EXPECT_EQ(back.events, plan.events);
}

TEST(FaultPlan, FaultsStayOutOfTheQuietPeriod) {
  for (std::uint64_t s = 0; s < 500; ++s) {
    const auto plan = FaultPlan::generate(Rng(s), FaultProfile{}, 5, 10 * kSec, 3 * kSec);
    for (const auto& f : plan.events) ASSERT_LE(f.at, 7 * kSec);
  }
}

TEST(FaultPlan, GenerationIsDeterministic) {
  const auto a = FaultPlan::generate(Rng(123), FaultProfile{}, 3, 10 * kSec, 3 * kSec);
  const auto b = FaultPlan::generate(Rng(123), FaultProfile{}, 3, 10 * kSec, 3 * kSec);
  EXPECT_EQ(a.events, b.events);
}
