// Glue: build a run from a spec, check it, explore many seeds, minimise a
// failure, and save / load reproductions.
#pragma once
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "rf/faults.h"
#include "rf/raft.h"
#include "rf/sim.h"

namespace rf {

struct RunSpec {
  std::uint64_t seed = 1;
  std::uint32_t servers = 3;
  std::uint32_t clients = 2;
  std::uint32_t ops_per_client = 50;
  std::uint32_t bugs = 0;
  bool leader_noop = true;
  std::string strategy = "random";  // fifo | random | pct
  std::uint32_t pct_depth = 3;
  Time horizon = 10 * kSec;
  Time quiet = 3 * kSec;
  FaultProfile profile;
  std::optional<FaultPlan> plan;     // when empty, generated from the seed
  bool record_trace = false;
};

struct Outcome {
  RunResult result;
  FaultPlan plan;
  std::vector<TraceRecord> trace;
  std::uint64_t history_ops = 0;
  std::uint64_t lin_states = 0;
  bool lin_unknown = false;
};

FaultPlan plan_for(const RunSpec& spec);
Outcome run_spec(const RunSpec& spec);

// ---------------------------------------------------------------- exploration
struct ExploreResult {
  std::uint64_t seeds_run = 0;
  std::optional<std::uint64_t> first_failing_seed;  // seeds are tried in order
  std::optional<Violation> first_violation;
  std::uint64_t failures = 0;
  double wall_seconds = 0;
  std::uint64_t events = 0;
};
// Try seeds [first, first + budget). With stop_at_first, stop once a failure is
// found (the reported first failure is still the lowest failing seed).
ExploreResult explore(const RunSpec& base, std::uint64_t first, std::uint64_t budget, unsigned jobs,
                      bool stop_at_first);

// ---------------------------------------------------------------- minimisation
struct MinResult {
  RunSpec minimal;
  std::size_t faults_before = 0, faults_after = 0;
  std::uint64_t events_before = 0, events_after = 0;
  std::uint32_t ops_before = 0, ops_after = 0;
  std::uint64_t reruns = 0;
  std::string invariant;
};
// Shrink a failing spec while it still violates the same invariant.
MinResult minimize(const RunSpec& failing);

// ---------------------------------------------------------------- repro files
struct Repro {
  RunSpec spec;
  std::string invariant;
  std::uint64_t trace_hash = 0;
  std::uint64_t event_index = 0;
};
std::string repro_to_text(const Repro& r);
std::optional<Repro> repro_from_text(const std::string& text);
std::string trace_to_json(const RunSpec& spec, const Outcome& out);

}  // namespace rf
