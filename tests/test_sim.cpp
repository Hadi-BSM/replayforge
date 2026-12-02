#include <gtest/gtest.h>

#include <set>
#include <vector>

#include "rf/harness.h"
#include "rf/sim.h"

using namespace rf;

namespace {

struct Ping final : Message {
  int n;
  explicit Ping(int v) : n(v) {}
  std::uint64_t hash() const override { return static_cast<std::uint64_t>(n) * 31 + 7; }
  std::string describe() const override { return "ping " + std::to_string(n); }
};

// Each node bounces pings to a random peer and sets random timers.
struct PingPong final : Process {
  std::uint32_t peers;
  std::vector<std::pair<Time, std::string>>* log;
  PingPong(std::uint32_t p, std::vector<std::pair<Time, std::string>>* l) : peers(p), log(l) {}
  void on_start(Env& env) override {
    env.set_timer(static_cast<Time>(env.rng().uniform(1, 20)) * kMs);
    if (env.id() == 0) env.send(1, std::make_shared<Ping>(0));
  }
  void on_message(Env& env, NodeId from, const MsgPtr& m) override {
    const int n = static_cast<const Ping&>(*m).n;
    if (log) log->push_back({env.now(), "n" + std::to_string(env.id()) + "<-n" + std::to_string(from)});
    if (n < 2000) env.send(static_cast<NodeId>(env.rng().uniform(0, peers - 1)), std::make_shared<Ping>(n + 1));
  }
  void on_timer(Env& env, TimerId) override {
    if (log) log->push_back({env.now(), "timer n" + std::to_string(env.id())});
    env.set_timer(static_cast<Time>(env.rng().uniform(1, 50)) * kMs);
  }
};

RunResult run_pingpong(std::uint64_t seed, std::vector<std::pair<Time, std::string>>* log = nullptr,
                       FaultPlan plan = {}) {
  SimConfig cfg;
  cfg.seed = seed;
  cfg.servers = 3;
  cfg.clients = 0;
  cfg.horizon = 2 * kSec;
  cfg.quiet = 0;
  RandomStrategy strat(Rng(seed).fork(9));
  Simulator sim(cfg, [log](NodeId) { return std::make_unique<PingPong>(3, log); }, plan, &strat);
  return sim.run();
}

}  // namespace

TEST(Simulator, SameSeedGivesIdenticalTrace) {
  const auto first = run_pingpong(42).trace_hash;
  for (int i = 0; i < 1000; ++i) ASSERT_EQ(run_pingpong(42).trace_hash, first) << "run " << i;
}

TEST(Simulator, DifferentSeedsGiveDifferentTraces) {
  std::set<std::uint64_t> hashes;
  for (std::uint64_t s = 1; s <= 50; ++s) hashes.insert(run_pingpong(s).trace_hash);
  EXPECT_EQ(hashes.size(), 50u);
}

TEST(Simulator, VirtualTimeNeverGoesBackwards) {
  std::vector<std::pair<Time, std::string>> log;
  run_pingpong(3, &log);
  ASSERT_GT(log.size(), 100u);
  for (std::size_t i = 1; i < log.size(); ++i) ASSERT_LE(log[i - 1].first, log[i].first);
}

TEST(Simulator, PartitionStopsTrafficBetweenSides) {
  std::vector<std::pair<Time, std::string>> log;
  FaultPlan plan;
  plan.events.push_back({500 * kMs, FaultEvent::Partition, 0b001, 0, 0});  // n0 | n1,n2
  run_pingpong(11, &log, plan);
  for (const auto& [t, what] : log) {
    if (t < 520 * kMs) continue;  // messages already in flight may still land
    EXPECT_NE(what, "n0<-n1");
    EXPECT_NE(what, "n0<-n2");
    EXPECT_NE(what, "n1<-n0");
    EXPECT_NE(what, "n2<-n0");
  }
}

TEST(Simulator, CrashedNodeIsSilentUntilRestart) {
  std::vector<std::pair<Time, std::string>> log;
  FaultPlan plan;
  plan.events.push_back({300 * kMs, FaultEvent::Crash, 2, 0, 0});
  plan.events.push_back({900 * kMs, FaultEvent::Restart, 2, 0, 0});
  run_pingpong(5, &log, plan);
  bool after_restart = false;
  for (const auto& [t, what] : log) {
    const bool n2 = what == "timer n2" || what.rfind("n2<-", 0) == 0;
    if (t > 300 * kMs && t < 900 * kMs) {
      EXPECT_FALSE(n2) << what << " at " << t;
    }
    if (t >= 900 * kMs && n2) after_restart = true;
  }
  EXPECT_TRUE(after_restart);
}

TEST(Simulator, ReplayFromReproFileIsExact) {
  RunSpec s;
  s.bugs = raft::kVoteNoLogCheck;
  s.seed = explore(s, 1, 1000, 2, true).first_failing_seed.value_or(1);
  const Outcome o = run_spec(s);
  ASSERT_TRUE(o.result.violation.has_value());
  Repro r{s, o.result.violation->invariant, o.result.trace_hash, o.result.violation->event_index};
  r.spec.plan = o.plan;
  const auto parsed = repro_from_text(repro_to_text(r));
  ASSERT_TRUE(parsed.has_value());
  for (int i = 0; i < 1000; ++i) {
    const Outcome again = run_spec(parsed->spec);
    ASSERT_EQ(again.result.trace_hash, r.trace_hash);
    ASSERT_TRUE(again.result.violation.has_value());
    ASSERT_EQ(again.result.violation->invariant, r.invariant);
    ASSERT_EQ(again.result.violation->event_index, r.event_index);
  }
}

TEST(Simulator, TamperedPlanDiverges) {
  RunSpec s;
  s.seed = 77;
  const Outcome o = run_spec(s);
  RunSpec t = s;
  t.plan = o.plan;
  ASSERT_FALSE(t.plan->events.empty());
  t.plan->events.erase(t.plan->events.begin());
  EXPECT_NE(run_spec(t).result.trace_hash, o.result.trace_hash);
}

// Golden hashes: the same seeds must produce the same traces on every
// compiler, standard library and OS. CI runs this on GCC, Clang and macOS.
TEST(Simulator, GoldenTraceHashesAreStableAcrossPlatforms) {
  const std::pair<std::uint64_t, std::uint64_t> golden[] = {
      {1, 0x1993e270d0af620bULL}, {2, 0xf4133e6ade8a725eULL}, {3, 0x9a8374e45ddcc8bcULL}};
  for (const auto& [seed, hash] : golden) {
    RunSpec s;
    s.seed = seed;
    EXPECT_EQ(run_spec(s).result.trace_hash, hash) << "seed " << seed;
  }
}
