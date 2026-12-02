#include "rf/harness.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <thread>

#include "rf/lin.h"

namespace rf {

namespace {

class RaftChecker final : public Checker {
 public:
  explicit RaftChecker(raft::Observer& obs) : obs_(obs) {}

  std::optional<Violation> after_event(Simulator&) override {
    if (obs_.violation) return obs_.violation;
    return std::nullopt;
  }

  std::optional<Violation> at_end(Simulator&) override {
    if (obs_.violation) return obs_.violation;
    // Linearizability, one register per key.
    std::map<std::string, std::vector<LinOp>> by_key;
    for (const auto& h : obs_.history) {
      LinOp op;
      op.is_put = h.kind == raft::Op::Put;
      op.value = h.value;
      op.invoke = h.invoke;
      op.complete = h.complete;
      op.ok = h.ok;
      by_key[h.key].push_back(std::move(op));
    }
    for (const auto& [key, ops] : by_key) {
      const auto r = check_register(ops, "", 2'000'000, &lin_states);
      if (r == LinResult::Unknown) lin_unknown = true;
      if (r == LinResult::NotLinearizable)
        return Violation{"linearizability", "history of key '" + key + "' (" + std::to_string(ops.size()) +
                                                " ops) has no legal sequential order", 0, 0};
    }
    // Bounded liveness: after every fault is healed, something must complete.
    if (obs_.ok_in_quiet == 0)
      return Violation{"liveness", "no client operation completed during the fault-free quiet period", 0, 0};
    return std::nullopt;
  }

  std::uint64_t lin_states = 0;
  bool lin_unknown = false;

 private:
  raft::Observer& obs_;
};

std::unique_ptr<Strategy> make_strategy(const RunSpec& spec) {
  const Rng r = Rng(spec.seed).fork(9);
  if (spec.strategy == "fifo") return std::make_unique<FifoStrategy>();
  if (spec.strategy == "pct")
    return std::make_unique<PctStrategy>(r, spec.servers + spec.clients, spec.pct_depth, 20'000);
  return std::make_unique<RandomStrategy>(r);
}

}  // namespace

FaultPlan plan_for(const RunSpec& spec) {
  if (spec.plan) return *spec.plan;
  return FaultPlan::generate(Rng(spec.seed).fork(7), spec.profile, spec.servers, spec.horizon, spec.quiet);
}

Outcome run_spec(const RunSpec& spec) {
  raft::ClusterConfig cc;
  cc.servers = spec.servers;
  cc.clients = spec.clients;
  cc.ops_per_client = spec.ops_per_client;
  cc.bugs = spec.bugs;
  cc.leader_noop = spec.leader_noop;
  cc.quiet_start = spec.horizon - spec.quiet;
  raft::Observer obs;
  RaftChecker checker(obs);

  SimConfig sc;
  sc.seed = spec.seed;
  sc.servers = spec.servers;
  sc.clients = spec.clients;
  sc.horizon = spec.horizon;
  sc.quiet = spec.quiet;
  sc.record_trace = spec.record_trace;

  Outcome out;
  out.plan = plan_for(spec);
  auto strategy = make_strategy(spec);
  Simulator sim(sc, raft::make_factory(cc, &obs), out.plan, strategy.get(), &checker);
  out.result = sim.run();
  out.trace = sim.trace();
  out.history_ops = obs.history.size();
  out.lin_states = checker.lin_states;
  out.lin_unknown = checker.lin_unknown;
  return out;
}

// ---------------------------------------------------------------- exploration
ExploreResult explore(const RunSpec& base, std::uint64_t first, std::uint64_t budget, unsigned jobs,
                      bool stop_at_first) {
  ExploreResult res;
  const auto t0 = std::chrono::steady_clock::now();
  std::atomic<std::uint64_t> next{0};
  std::atomic<bool> stop{false};
  std::mutex mu;
  std::map<std::uint64_t, Violation> failures;
  std::uint64_t ran = 0, events = 0;

  auto worker = [&] {
    for (;;) {
      if (stop.load()) return;
      const std::uint64_t i = next.fetch_add(1);
      if (i >= budget) return;
      RunSpec spec = base;
      spec.seed = first + i;
      spec.plan.reset();
      const Outcome out = run_spec(spec);
      std::lock_guard<std::mutex> lock(mu);
      ++ran;
      events += out.result.events;
      if (out.result.violation) {
        failures.emplace(spec.seed, *out.result.violation);
        if (stop_at_first) stop = true;
      }
    }
  };
  std::vector<std::thread> pool;
  for (unsigned j = 0; j < std::max(1u, jobs); ++j) pool.emplace_back(worker);
  for (auto& t : pool) t.join();

  res.seeds_run = ran;
  res.events = events;
  res.failures = failures.size();
  if (!failures.empty()) {
    res.first_failing_seed = failures.begin()->first;
    res.first_violation = failures.begin()->second;
  }
  res.wall_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  return res;
}

// ---------------------------------------------------------------- minimisation
MinResult minimize(const RunSpec& failing) {
  MinResult mr;
  RunSpec cur = failing;
  cur.record_trace = false;
  cur.plan = plan_for(failing);
  const Outcome first = run_spec(cur);
  if (!first.result.violation) return mr;
  mr.invariant = first.result.violation->invariant;
  mr.faults_before = cur.plan->events.size();
  mr.events_before = first.result.events;
  mr.ops_before = cur.ops_per_client;

  auto fails = [&](const RunSpec& s) {
    ++mr.reruns;
    const Outcome o = run_spec(s);
    return o.result.violation && o.result.violation->invariant == mr.invariant;
  };

  // 1. ddmin over fault events (Zeller & Hildebrandt 2002).
  auto with_events = [&](const std::vector<FaultEvent>& evs) {
    RunSpec s = cur;
    s.plan = FaultPlan{evs};
    return s;
  };
  std::vector<FaultEvent> evs = cur.plan->events;
  std::size_t n = 2;
  while (evs.size() >= 2) {
    const std::size_t chunk = (evs.size() + n - 1) / n;
    bool reduced = false;
    for (std::size_t start = 0; start < evs.size() && !reduced; start += chunk) {
      std::vector<FaultEvent> subset(evs.begin() + static_cast<std::ptrdiff_t>(start),
                                     evs.begin() + static_cast<std::ptrdiff_t>(std::min(evs.size(), start + chunk)));
      if (fails(with_events(subset))) { evs = subset; n = 2; reduced = true; }
    }
    for (std::size_t start = 0; start < evs.size() && !reduced && n > 2; start += chunk) {
      std::vector<FaultEvent> comp;
      for (std::size_t i = 0; i < evs.size(); ++i)
        if (i < start || i >= start + chunk) comp.push_back(evs[i]);
      if (fails(with_events(comp))) { evs = comp; n = std::max<std::size_t>(n - 1, 2); reduced = true; }
    }
    if (!reduced) {
      if (n >= evs.size()) break;
      n = std::min(evs.size(), n * 2);
    }
  }
  if (evs.size() == 1 && fails(with_events({}))) evs.clear();
  // Make the result 1-minimal explicitly: no single remaining fault can go.
  auto one_minimal = [&] {
    for (bool changed = true; changed;) {
      changed = false;
      for (std::size_t i = 0; i < evs.size(); ++i) {
        std::vector<FaultEvent> comp = evs;
        comp.erase(comp.begin() + static_cast<std::ptrdiff_t>(i));
        if (fails(with_events(comp))) { evs = comp; changed = true; break; }
      }
    }
    cur.plan = FaultPlan{evs};
  };
  one_minimal();

  // 2. Fewer client operations, then fewer clients.
  for (std::uint32_t k : {1u, 2u, 3u, 5u, 8u, 13u, 21u, 34u}) {
    if (k >= cur.ops_per_client) break;
    RunSpec s = cur;
    s.ops_per_client = k;
    if (fails(s)) { cur = s; break; }
  }
  if (cur.clients > 1) {
    RunSpec s = cur;
    s.clients = 1;
    if (fails(s)) cur = s;
  }
  one_minimal();  // a smaller workload can make more faults unnecessary

  const Outcome last = run_spec(cur);
  mr.minimal = cur;
  mr.faults_after = cur.plan->events.size();
  mr.events_after = last.result.events;
  mr.ops_after = cur.ops_per_client;
  return mr;
}

// ---------------------------------------------------------------- repro files
std::string repro_to_text(const Repro& r) {
  std::ostringstream o;
  const RunSpec& s = r.spec;
  o << "replayforge-repro v1\n"
    << "seed " << s.seed << "\nservers " << s.servers << "\nclients " << s.clients << "\nops " << s.ops_per_client
    << "\nbugs " << s.bugs << "\nleader_noop " << s.leader_noop << "\nstrategy " << s.strategy << "\npct_depth " << s.pct_depth << "\nhorizon_us "
    << s.horizon << "\nquiet_us " << s.quiet << "\ninvariant " << (r.invariant.empty() ? "-" : r.invariant)
    << "\ntrace_hash " << r.trace_hash << "\nevent_index " << r.event_index << "\nplan\n"
    << plan_for(s).to_text();
  return o.str();
}

std::optional<Repro> repro_from_text(const std::string& text) {
  std::istringstream in(text);
  std::string line;
  if (!std::getline(in, line) || line != "replayforge-repro v1") return std::nullopt;
  Repro r;
  std::string key;
  while (in >> key) {
    if (key == "plan") {
      std::string rest((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
      r.spec.plan = FaultPlan::from_text(rest);
      break;
    }
    if (key == "seed") in >> r.spec.seed;
    else if (key == "servers") in >> r.spec.servers;
    else if (key == "clients") in >> r.spec.clients;
    else if (key == "ops") in >> r.spec.ops_per_client;
    else if (key == "bugs") in >> r.spec.bugs;
    else if (key == "leader_noop") in >> r.spec.leader_noop;
    else if (key == "strategy") in >> r.spec.strategy;
    else if (key == "pct_depth") in >> r.spec.pct_depth;
    else if (key == "horizon_us") in >> r.spec.horizon;
    else if (key == "quiet_us") in >> r.spec.quiet;
    else if (key == "invariant") {
      std::getline(in >> std::ws, r.invariant);
      if (r.invariant == "-") r.invariant.clear();
    } else if (key == "trace_hash") in >> r.trace_hash;
    else if (key == "event_index") in >> r.event_index;
    else return std::nullopt;
  }
  if (!r.spec.plan) r.spec.plan = FaultPlan{};
  return r;
}

namespace {
std::string json_escape(const std::string& s) {
  std::string o;
  for (char c : s) {
    switch (c) {
      case '"': o += "\\\""; break;
      case '\\': o += "\\\\"; break;
      case '\n': o += "\\n"; break;
      default:
        if (static_cast<unsigned char>(c) < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof buf, "\\u%04x", c);
          o += buf;
        } else {
          o += c;
        }
    }
  }
  return o;
}
}  // namespace

std::string trace_to_json(const RunSpec& spec, const Outcome& out) {
  std::ostringstream o;
  o << "{\"format\":\"replayforge-trace-v1\",\"seed\":" << spec.seed << ",\"servers\":" << spec.servers
    << ",\"clients\":" << spec.clients << ",\"bugs\":" << spec.bugs << ",\"strategy\":\"" << spec.strategy
    << "\",\"horizon_us\":" << spec.horizon << ",\"quiet_us\":" << spec.quiet << ",\"events\":" << out.result.events
    << ",\"trace_hash\":\"" << std::hex << out.result.trace_hash << std::dec << "\"";
  if (out.result.violation) {
    const auto& v = *out.result.violation;
    o << ",\"violation\":{\"invariant\":\"" << json_escape(v.invariant) << "\",\"detail\":\"" << json_escape(v.detail)
      << "\",\"event_index\":" << v.event_index << ",\"at_us\":" << v.at << "}";
  }
  o << ",\"faults\":[";
  for (std::size_t i = 0; i < out.plan.events.size(); ++i)
    o << (i ? "," : "") << "{\"at_us\":" << out.plan.events[i].at << ",\"desc\":\"" << json_escape(describe(out.plan.events[i]))
      << "\"}";
  o << "],\"trace\":[";
  for (std::size_t i = 0; i < out.trace.size(); ++i) {
    const auto& t = out.trace[i];
    o << (i ? ",\n" : "\n") << "{\"i\":" << t.index << ",\"t\":" << t.at << ",\"k\":\"" << to_string(t.kind)
      << "\",\"n\":" << (t.node == kNoNode ? -1 : static_cast<long long>(t.node))
      << ",\"f\":" << (t.from == kNoNode ? -1 : static_cast<long long>(t.from));
    if (t.kind == EvKind::Deliver) o << ",\"s\":" << t.sent;
    o << ",\"d\":\"" << json_escape(t.desc) << "\"}";
  }
  o << "]}\n";
  return o.str();
}

}  // namespace rf
