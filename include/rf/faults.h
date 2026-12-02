// Faults are data, not callbacks: a run's faults are an explicit, sorted,
// serialisable list. That is what lets the minimiser delete them one by one.
#pragma once
#include <algorithm>
#include <cstdint>
#include <sstream>
#include <string>
#include <vector>

#include "rf/rng.h"
#include "rf/types.h"

namespace rf {

struct FaultEvent {
  enum Kind : std::uint8_t {
    Crash,        // a = node; b bit0 = torn write, bit1 = corrupt a durable bit
    Restart,      // a = node
    Partition,    // a = bitmask of servers on side A; everything else on side B
    OneWay,       // messages a -> b are dropped
    Heal,         // remove all partitions
    SetDrop,      // x = message drop probability
    SetDup,       // x = message duplicate probability
    ClockDrift,   // a = node, x = timer rate factor (e.g. 1.05)
  };
  Time at = 0;
  Kind kind = Heal;
  std::uint32_t a = 0;
  std::uint32_t b = 0;
  double x = 0.0;

  bool operator==(const FaultEvent&) const = default;
};

inline const char* to_string(FaultEvent::Kind k) {
  switch (k) {
    case FaultEvent::Crash: return "crash";
    case FaultEvent::Restart: return "restart";
    case FaultEvent::Partition: return "partition";
    case FaultEvent::OneWay: return "oneway";
    case FaultEvent::Heal: return "heal";
    case FaultEvent::SetDrop: return "drop";
    case FaultEvent::SetDup: return "dup";
    case FaultEvent::ClockDrift: return "drift";
  }
  return "?";
}

inline std::string describe(const FaultEvent& f) {
  std::ostringstream o;
  o << to_string(f.kind);
  switch (f.kind) {
    case FaultEvent::Crash:
      o << " n" << f.a << ((f.b & 1) ? " torn" : "") << ((f.b & 2) ? " corrupt" : "");
      break;
    case FaultEvent::Restart: o << " n" << f.a; break;
    case FaultEvent::Partition: {
      o << " {";
      bool first = true;
      for (std::uint32_t i = 0; i < 32; ++i)
        if (f.a & (1u << i)) { o << (first ? "" : ",") << "n" << i; first = false; }
      o << "} | rest";
      break;
    }
    case FaultEvent::OneWay: o << " n" << f.a << "->n" << f.b; break;
    case FaultEvent::Heal: break;
    case FaultEvent::SetDrop:
    case FaultEvent::SetDup: o << " " << f.x; break;
    case FaultEvent::ClockDrift: o << " n" << f.a << " x" << f.x; break;
  }
  return o.str();
}

struct FaultProfile {
  bool crashes = true;
  bool partitions = true;
  bool lossy = true;       // drops and duplicates
  bool disk = true;        // torn writes on crash
  bool corruption = false; // bit flips in already-durable data (outside Raft's fault model; see README)
  bool drift = true;
  int events = 12;         // faults per run (restarts and heals come on top)
};

struct FaultPlan {
  std::vector<FaultEvent> events;  // sorted by time

  void sort() {
    std::stable_sort(events.begin(), events.end(),
                     [](const FaultEvent& l, const FaultEvent& r) { return l.at < r.at; });
  }

  // Draw a plan from a seed. Faults land in [0.2s, horizon - quiet).
  static FaultPlan generate(Rng rng, const FaultProfile& p, std::uint32_t servers, Time horizon,
                            Time quiet) {
    FaultPlan plan;
    const Time lo = 200 * kMs;
    const Time hi = horizon - quiet;
    if (hi <= lo) return plan;
    auto when = [&] { return static_cast<Time>(rng.uniform(lo / kMs, hi / kMs - 1)) * kMs; };
    std::vector<int> kinds;
    if (p.crashes) kinds.insert(kinds.end(), {0, 0, 0});
    if (p.partitions) kinds.insert(kinds.end(), {1, 1, 2});
    if (p.lossy) kinds.insert(kinds.end(), {3, 4});
    if (p.drift) kinds.push_back(5);
    if (kinds.empty()) return plan;
    for (int i = 0; i < p.events; ++i) {
      const Time t = when();
      switch (kinds[rng.uniform(0, kinds.size() - 1)]) {
        case 0: {  // crash, restart later
          FaultEvent c{t, FaultEvent::Crash, static_cast<std::uint32_t>(rng.uniform(0, servers - 1)), 0, 0};
          if (p.disk && rng.chance(0.5)) c.b |= 1;
          if (p.corruption && rng.chance(0.15)) c.b |= 2;
          plan.events.push_back(c);
          const Time down = static_cast<Time>(rng.uniform(20, 1500)) * kMs;
          plan.events.push_back({std::min(t + down, hi), FaultEvent::Restart, c.a, 0, 0});
          break;
        }
        case 1: {  // two-sided partition, healed later
          std::uint32_t mask = 0;
          while (mask == 0 || mask == (1u << servers) - 1)
            mask = static_cast<std::uint32_t>(rng.uniform(1, (1u << servers) - 2));
          plan.events.push_back({t, FaultEvent::Partition, mask, 0, 0});
          const Time len = static_cast<Time>(rng.uniform(100, 2500)) * kMs;
          plan.events.push_back({std::min(t + len, hi), FaultEvent::Heal, 0, 0, 0});
          break;
        }
        case 2: {  // one-way link failure
          const auto a = static_cast<std::uint32_t>(rng.uniform(0, servers - 1));
          auto b = static_cast<std::uint32_t>(rng.uniform(0, servers - 2));
          if (b >= a) ++b;
          plan.events.push_back({t, FaultEvent::OneWay, a, b, 0});
          const Time len = static_cast<Time>(rng.uniform(100, 2500)) * kMs;
          plan.events.push_back({std::min(t + len, hi), FaultEvent::Heal, 0, 0, 0});
          break;
        }
        case 3: plan.events.push_back({t, FaultEvent::SetDrop, 0, 0, static_cast<double>(rng.uniform(0, 30)) / 100.0}); break;
        case 4: plan.events.push_back({t, FaultEvent::SetDup, 0, 0, static_cast<double>(rng.uniform(0, 20)) / 100.0}); break;
        case 5: plan.events.push_back({t, FaultEvent::ClockDrift, static_cast<std::uint32_t>(rng.uniform(0, servers - 1)), 0,
                                       static_cast<double>(rng.uniform(90, 110)) / 100.0}); break;
      }
    }
    plan.sort();
    return plan;
  }

  std::string to_text() const {
    std::ostringstream o;
    o.precision(17);
    for (const auto& f : events)
      o << f.at << ' ' << static_cast<int>(f.kind) << ' ' << f.a << ' ' << f.b << ' ' << f.x << '\n';
    return o.str();
  }

  static FaultPlan from_text(const std::string& s) {
    FaultPlan plan;
    std::istringstream in(s);
    FaultEvent f;
    int kind = 0;
    while (in >> f.at >> kind >> f.a >> f.b >> f.x) {
      f.kind = static_cast<FaultEvent::Kind>(kind);
      plan.events.push_back(f);
    }
    return plan;
  }
};

}  // namespace rf
