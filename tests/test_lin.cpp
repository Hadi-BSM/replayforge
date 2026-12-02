#include <gtest/gtest.h>

#include "rf/lin.h"
#include "rf/rng.h"

using namespace rf;

namespace {
LinOp put(std::string v, Time a, Time b, bool ok = true) { return {true, std::move(v), a, b, ok}; }
LinOp get(std::string v, Time a, Time b) { return {false, std::move(v), a, b, true}; }
LinResult check(const std::vector<LinOp>& ops) { return check_register(ops, "", 1'000'000); }
}  // namespace

TEST(Linearizability, SequentialHistoryIsLinearizable) {
  EXPECT_EQ(check({put("a", 0, 1), get("a", 2, 3), put("b", 4, 5), get("b", 6, 7)}), LinResult::Linearizable);
}

TEST(Linearizability, StaleReadAfterCompletedWriteIsNot) {
  // put(b) completes before the get starts, yet the get returns the old value.
  EXPECT_EQ(check({put("a", 0, 1), put("b", 2, 3), get("a", 4, 5)}), LinResult::NotLinearizable);
}

TEST(Linearizability, ConcurrentReadMaySeeEitherValue) {
  EXPECT_EQ(check({put("a", 0, 1), put("b", 2, 10), get("a", 3, 4)}), LinResult::Linearizable);
  EXPECT_EQ(check({put("a", 0, 1), put("b", 2, 10), get("b", 3, 4)}), LinResult::Linearizable);
}

TEST(Linearizability, ReadsMustNotGoBackInTime) {
  // Two sequential reads during one long write: new value then old value is illegal.
  EXPECT_EQ(check({put("a", 0, 1), put("b", 2, 20), get("b", 3, 4), get("a", 5, 6)}), LinResult::NotLinearizable);
}

TEST(Linearizability, ReadOfNeverWrittenValueIsNot) {
  EXPECT_EQ(check({put("a", 0, 1), get("z", 2, 3)}), LinResult::NotLinearizable);
}

TEST(Linearizability, IndeterminateWriteMayTakeEffectLate) {
  // put(b) timed out; a later read seeing b is fine, and so is one not seeing it.
  EXPECT_EQ(check({put("a", 0, 1), put("b", 2, 3, false), get("b", 50, 51)}), LinResult::Linearizable);
  EXPECT_EQ(check({put("a", 0, 1), put("b", 2, 3, false), get("a", 50, 51)}), LinResult::Linearizable);
}

TEST(Linearizability, IndeterminateWriteCannotTakeEffectBeforeItsInvocation) {
  EXPECT_EQ(check({get("b", 0, 1), put("b", 5, 6, false)}), LinResult::NotLinearizable);
}

TEST(Linearizability, InitialValueIsEmpty) {
  EXPECT_EQ(check({get("", 0, 1), put("a", 2, 3)}), LinResult::Linearizable);
}

TEST(Linearizability, RandomSequentialHistoriesAlwaysPass) {
  for (std::uint64_t seed = 1; seed <= 200; ++seed) {
    Rng r(seed);
    std::vector<LinOp> ops;
    std::string cur;
    Time t = 0;
    for (int i = 0; i < 60; ++i) {
      if (r.chance(0.5)) {
        cur = "v" + std::to_string(i);
        ops.push_back(put(cur, t, t + 1));
      } else {
        ops.push_back(get(cur, t, t + 1));
      }
      t += 2;
    }
    ASSERT_EQ(check(ops), LinResult::Linearizable) << "seed " << seed;
  }
}

TEST(Linearizability, BudgetExhaustionIsReportedAsUnknown) {
  std::vector<LinOp> ops;
  for (int i = 0; i < 40; ++i) ops.push_back(put("v" + std::to_string(i), 0, 1000));
  ops.push_back(get("nope", 1001, 1002));
  EXPECT_EQ(check_register(ops, "", 100), LinResult::Unknown);
}
