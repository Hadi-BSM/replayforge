// rf: the ReplayForge command-line tool.
//
//   rf run      --seed N [--bug K] [--strategy fifo|random|pct] [--no-faults] [--trace out.json] [--repro out.rfr]
//               (any command also takes --servers N, --ops N, --no-leader-noop, --corruption)
//   rf explore  [--bug K] [--seeds N] [--first S] [--jobs J] [--strategy S] [--all]
//   rf minimize --seed N [--bug K] [--strategy S] [--out repro.rfr] [--trace min.json]
//   rf replay   repro.rfr [--trace out.json]
//   rf bench    [--seeds N] [--jobs J] [--out results.csv]
//   rf perf     [--runs N]
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "rf/harness.h"

using namespace rf;

namespace {

struct Args {
  std::string cmd;
  std::vector<std::string> positional;
  std::map<std::string, std::string> opts;
  bool has(const std::string& k) const { return opts.count(k) > 0; }
  std::string get(const std::string& k, const std::string& d = "") const {
    auto it = opts.find(k);
    return it == opts.end() ? d : it->second;
  }
  std::uint64_t num(const std::string& k, std::uint64_t d) const {
    auto it = opts.find(k);
    return it == opts.end() ? d : std::strtoull(it->second.c_str(), nullptr, 10);
  }
};

Args parse(int argc, char** argv) {
  Args a;
  if (argc > 1) a.cmd = argv[1];
  for (int i = 2; i < argc; ++i) {
    std::string s = argv[i];
    if (s.rfind("--", 0) == 0) {
      std::string key = s.substr(2);
      if (i + 1 < argc && std::string(argv[i + 1]).rfind("--", 0) != 0) a.opts[key] = argv[++i];
      else a.opts[key] = "1";
    } else {
      a.positional.push_back(s);
    }
  }
  return a;
}

std::uint32_t bug_mask(const Args& a) {
  if (!a.has("bug")) return 0;
  const auto id = a.num("bug", 0);
  for (const auto& b : raft::all_bugs())
    if (b.id == id) return b.bug;
  std::cerr << "unknown bug id " << id << "\n";
  std::exit(2);
}

RunSpec spec_from(const Args& a) {
  RunSpec s;
  s.seed = a.num("seed", 1);
  s.bugs = bug_mask(a);
  s.strategy = a.get("strategy", "random");
  s.servers = static_cast<std::uint32_t>(a.num("servers", 3));
  s.ops_per_client = static_cast<std::uint32_t>(a.num("ops", 50));
  if (a.has("no-faults")) s.plan = FaultPlan{};
  if (a.has("no-leader-noop")) s.leader_noop = false;
  if (a.has("corruption")) s.profile.corruption = true;  // media bit flips: outside Raft's fault model
  return s;
}

void write_file(const std::string& path, const std::string& data) {
  std::ofstream f(path, std::ios::binary);
  f << data;
}

void print_outcome(const RunSpec& s, const Outcome& o) {
  std::printf("seed=%llu strategy=%s bugs=%u faults=%zu events=%llu sim_time=%.3fs history_ops=%llu hash=%016llx\n",
              static_cast<unsigned long long>(s.seed), s.strategy.c_str(), s.bugs, o.plan.events.size(),
              static_cast<unsigned long long>(o.result.events), o.result.end_time / 1e6,
              static_cast<unsigned long long>(o.history_ops), static_cast<unsigned long long>(o.result.trace_hash));
  if (o.result.violation)
    std::printf("VIOLATION %s at event %llu (t=%.3fs): %s\n", o.result.violation->invariant.c_str(),
                static_cast<unsigned long long>(o.result.violation->event_index), o.result.violation->at / 1e6,
                o.result.violation->detail.c_str());
  else
    std::printf("OK: all invariants held%s\n", o.lin_unknown ? " (linearizability check hit its budget)" : "");
}

int cmd_run(const Args& a) {
  RunSpec s = spec_from(a);
  s.record_trace = a.has("trace");
  const Outcome o = run_spec(s);
  print_outcome(s, o);
  if (a.has("trace")) write_file(a.get("trace"), trace_to_json(s, o));
  if (a.has("repro")) {
    Repro r{s, o.result.violation ? o.result.violation->invariant : "", o.result.trace_hash,
            o.result.violation ? o.result.violation->event_index : 0};
    r.spec.plan = o.plan;
    write_file(a.get("repro"), repro_to_text(r));
  }
  return o.result.violation ? 1 : 0;
}

int cmd_explore(const Args& a) {
  RunSpec s = spec_from(a);
  const auto seeds = a.num("seeds", 1000);
  const auto first = a.num("first", 1);
  const unsigned jobs = static_cast<unsigned>(a.num("jobs", std::thread::hardware_concurrency()));
  const auto r = explore(s, first, seeds, jobs, !a.has("all"));
  std::printf("seeds_run=%llu failures=%llu wall=%.2fs events=%llu (%.0f events/s)\n",
              static_cast<unsigned long long>(r.seeds_run), static_cast<unsigned long long>(r.failures), r.wall_seconds,
              static_cast<unsigned long long>(r.events), r.events / std::max(1e-9, r.wall_seconds));
  if (r.first_failing_seed)
    std::printf("first failing seed=%llu: %s: %s\n", static_cast<unsigned long long>(*r.first_failing_seed),
                r.first_violation->invariant.c_str(), r.first_violation->detail.c_str());
  return r.failures ? 1 : 0;
}

int cmd_minimize(const Args& a) {
  RunSpec s = spec_from(a);
  const auto t0 = std::chrono::steady_clock::now();
  const MinResult m = minimize(s);
  const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  if (m.invariant.empty()) {
    std::printf("seed %llu does not fail; nothing to minimise\n", static_cast<unsigned long long>(s.seed));
    return 2;
  }
  std::printf("invariant: %s\nfaults: %zu -> %zu\nevents: %llu -> %llu\nops per client: %u -> %u, clients: %u\nreruns: %llu in %.1fs\n",
              m.invariant.c_str(), m.faults_before, m.faults_after, static_cast<unsigned long long>(m.events_before),
              static_cast<unsigned long long>(m.events_after), m.ops_before, m.ops_after, m.minimal.clients,
              static_cast<unsigned long long>(m.reruns), secs);
  RunSpec ms = m.minimal;
  ms.record_trace = true;
  const Outcome o = run_spec(ms);
  std::printf("minimal fault plan:\n");
  for (const auto& f : o.plan.events) std::printf("  t=%.3fs  %s\n", f.at / 1e6, describe(f).c_str());
  Repro r{m.minimal, m.invariant, o.result.trace_hash, o.result.violation ? o.result.violation->event_index : 0};
  write_file(a.get("out", "repro.rfr"), repro_to_text(r));
  if (a.has("trace")) write_file(a.get("trace"), trace_to_json(ms, o));
  std::printf("wrote %s\n", a.get("out", "repro.rfr").c_str());
  return 0;
}

int cmd_replay(const Args& a) {
  if (a.positional.empty()) { std::cerr << "usage: rf replay repro.rfr\n"; return 2; }
  std::ifstream f(a.positional[0], std::ios::binary);
  std::stringstream ss;
  ss << f.rdbuf();
  auto r = repro_from_text(ss.str());
  if (!r) { std::cerr << "not a ReplayForge repro file\n"; return 2; }
  r->spec.record_trace = a.has("trace");
  const Outcome o = run_spec(r->spec);
  print_outcome(r->spec, o);
  if (a.has("trace")) write_file(a.get("trace"), trace_to_json(r->spec, o));
  const bool same_hash = o.result.trace_hash == r->trace_hash;
  const std::string got = o.result.violation ? o.result.violation->invariant : "";
  const bool same_violation = got == r->invariant &&
                              (!o.result.violation || o.result.violation->event_index == r->event_index);
  std::printf("replay %s: trace hash %s, violation %s\n", same_hash && same_violation ? "EXACT" : "DIVERGED",
              same_hash ? "matches" : "differs", same_violation ? "matches" : "differs");
  return same_hash && same_violation ? 0 : 3;
}

int cmd_bench(const Args& a) {
  const auto seeds = a.num("seeds", 2000);
  const unsigned jobs = static_cast<unsigned>(a.num("jobs", std::thread::hardware_concurrency()));
  std::ofstream csv(a.get("out", "results.csv"));
  csv << "bug_id,bug,strategy,seeds_budget,found,first_failing_seed,seeds_to_failure,wall_seconds,invariant,"
         "faults_before,faults_after,events_before,events_after,min_seconds\n";
  struct Row { std::string id, name; std::uint32_t mask; bool noop; };
  std::vector<Row> rows = {{"0", "none (correct build)", 0, true}};
  for (const auto& b : raft::all_bugs()) rows.push_back({std::to_string(b.id), b.name, b.bug, true});
  rows.push_back({"3b", "figure8-commit, no leader no-op", raft::kFigure8Commit, false});
  for (const auto& row : rows) {
    for (const std::string strategy : {"random", "pct"}) {
      RunSpec s;
      s.strategy = strategy;
      s.bugs = row.mask;
      s.leader_noop = row.noop;
      const auto r = explore(s, 1, seeds, jobs, true);
      csv << row.id << ",\"" << row.name << "\"," << strategy << "," << seeds << "," << (r.first_failing_seed ? 1 : 0) << ",";
      std::printf("bug %-3s %-32s %-6s ", row.id.c_str(), row.name.c_str(), strategy.c_str());
      if (!r.first_failing_seed) {
        csv << ",," << r.wall_seconds << ",,,,,,\n";
        std::printf("not found in %llu seeds (%.1fs)\n", static_cast<unsigned long long>(r.seeds_run), r.wall_seconds);
        std::fflush(stdout);
        continue;
      }
      RunSpec failing = s;
      failing.seed = *r.first_failing_seed;
      const auto t0 = std::chrono::steady_clock::now();
      const MinResult m = minimize(failing);
      const double ms = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
      csv << *r.first_failing_seed << "," << (*r.first_failing_seed) << "," << r.wall_seconds << ",\""
          << r.first_violation->invariant << "\"," << m.faults_before << "," << m.faults_after << ","
          << m.events_before << "," << m.events_after << "," << ms << "\n";
      std::printf("found at seed %llu (%.1fs): %s; minimised faults %zu->%zu, events %llu->%llu (%.1fs)\n",
                  static_cast<unsigned long long>(*r.first_failing_seed), r.wall_seconds,
                  r.first_violation->invariant.c_str(), m.faults_before, m.faults_after,
                  static_cast<unsigned long long>(m.events_before), static_cast<unsigned long long>(m.events_after), ms);
      std::fflush(stdout);
    }
  }
  return 0;
}

int cmd_perf(const Args& a) {
  const auto runs = a.num("runs", 50);
  std::uint64_t events = 0;
  const auto t0 = std::chrono::steady_clock::now();
  for (std::uint64_t i = 1; i <= runs; ++i) {
    RunSpec s;
    s.seed = i;
    events += run_spec(s).result.events;
  }
  const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  std::printf("%llu runs, %llu events in %.2fs on one core: %.0f events/s, %.0fx faster than real time\n",
              static_cast<unsigned long long>(runs), static_cast<unsigned long long>(events), secs, events / secs,
              runs * 10.0 / secs);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  const Args a = parse(argc, argv);
  if (a.cmd == "run") return cmd_run(a);
  if (a.cmd == "explore") return cmd_explore(a);
  if (a.cmd == "minimize") return cmd_minimize(a);
  if (a.cmd == "replay") return cmd_replay(a);
  if (a.cmd == "bench") return cmd_bench(a);
  if (a.cmd == "perf") return cmd_perf(a);
  std::cerr << "usage: rf <run|explore|minimize|replay|bench|perf> [options]\n";
  return 2;
}
