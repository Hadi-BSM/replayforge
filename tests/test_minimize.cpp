#include <gtest/gtest.h>

#include "rf/harness.h"

using namespace rf;

namespace {
RunSpec first_failure(std::uint32_t bug) {
  RunSpec s;
  s.bugs = bug;
  const auto r = explore(s, 1, 10000, 2, true);
  EXPECT_TRUE(r.first_failing_seed.has_value());
  s.seed = r.first_failing_seed.value_or(1);
  return s;
}
}  // namespace

TEST(Minimize, ResultStillFailsWithSameInvariant) {
  const RunSpec s = first_failure(raft::kKeepStaleSuffix);
  const MinResult m = minimize(s);
  ASSERT_FALSE(m.invariant.empty());
  const Outcome o = run_spec(m.minimal);
  ASSERT_TRUE(o.result.violation.has_value());
  EXPECT_EQ(o.result.violation->invariant, m.invariant);
  EXPECT_LE(m.faults_after, m.faults_before);
}

TEST(Minimize, ResultIsOneMinimalInFaults) {
  for (std::uint32_t bug : {raft::kVoteNoLogCheck, raft::kAckBeforeFsync, raft::kNoChecksum}) {
    const MinResult m = minimize(first_failure(bug));
    ASSERT_FALSE(m.invariant.empty());
    const auto& evs = m.minimal.plan->events;
    for (std::size_t i = 0; i < evs.size(); ++i) {
      RunSpec t = m.minimal;
      t.plan->events.erase(t.plan->events.begin() + static_cast<std::ptrdiff_t>(i));
      const Outcome o = run_spec(t);
      const bool same = o.result.violation && o.result.violation->invariant == m.invariant;
      EXPECT_FALSE(same) << "fault " << i << " (" << describe(evs[i]) << ") was removable for bug " << bug;
    }
  }
}

TEST(Minimize, PassingRunIsLeftAlone) {
  RunSpec s;
  s.seed = 1;
  const MinResult m = minimize(s);
  EXPECT_TRUE(m.invariant.empty());
}
