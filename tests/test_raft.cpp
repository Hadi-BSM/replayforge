#include <gtest/gtest.h>

#include "rf/harness.h"

using namespace rf;

TEST(Raft, CorrectBuildPassesWithoutFaults) {
  for (std::uint64_t seed = 1; seed <= 200; ++seed) {
    RunSpec s;
    s.seed = seed;
    s.plan = FaultPlan{};
    const Outcome o = run_spec(s);
    ASSERT_FALSE(o.result.violation) << "seed " << seed << ": " << o.result.violation->detail;
    ASSERT_GT(o.history_ops, 50u);
  }
}

TEST(Raft, CorrectBuildPassesWithAllFaults3Nodes) {
  const auto r = explore(RunSpec{}, 1, 3000, 2, false);
  EXPECT_EQ(r.failures, 0u) << "first failing seed " << r.first_failing_seed.value_or(0);
}

TEST(Raft, CorrectBuildPassesWithAllFaults5Nodes) {
  RunSpec s;
  s.servers = 5;
  const auto r = explore(s, 1, 1500, 2, false);
  EXPECT_EQ(r.failures, 0u) << "first failing seed " << r.first_failing_seed.value_or(0);
}

TEST(Raft, CorrectBuildPassesUnderPctAndFifo) {
  for (const char* strat : {"pct", "fifo"}) {
    RunSpec s;
    s.strategy = strat;
    const auto r = explore(s, 1, 1500, 2, false);
    EXPECT_EQ(r.failures, 0u) << strat;
  }
}

// Each planted bug that the benchmark finds quickly must be caught, and by the
// invariant we expect.
struct BugCase { std::uint32_t mask; const char* invariant; };
class PlantedBug : public ::testing::TestWithParam<BugCase> {};

TEST_P(PlantedBug, IsCaughtByTheExpectedInvariant) {
  RunSpec s;
  s.bugs = GetParam().mask;
  const auto r = explore(s, 1, 10000, 2, true);
  ASSERT_TRUE(r.first_failing_seed.has_value());
  EXPECT_EQ(r.first_violation->invariant, GetParam().invariant);
}

INSTANTIATE_TEST_SUITE_P(
    Bugs, PlantedBug,
    ::testing::Values(BugCase{raft::kVoteNoLogCheck, "leader completeness"},
                      BugCase{raft::kKeepStaleSuffix, "state machine safety"},
                      BugCase{raft::kLeaderKeepsRole, "election safety"},
                      BugCase{raft::kApplyUncommitted, "state machine safety"},
                      BugCase{raft::kAckBeforeFsync, "leader completeness"},
                      BugCase{raft::kStaleLocalRead, "linearizability"},
                      BugCase{raft::kNoChecksum, "state machine safety"}));
