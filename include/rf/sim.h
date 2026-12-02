// The deterministic simulator: virtual time, a seeded network, a page-cache
// disk model, crash/restart, and a pluggable scheduling strategy.
//
// Everything runs on one OS thread. A run is fully determined by
// (SimConfig, FaultPlan, Strategy, process code). The system under test only
// ever sees the Env interface below, never the OS.
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "rf/disk.h"
#include "rf/faults.h"
#include "rf/rng.h"
#include "rf/strategy.h"
#include "rf/types.h"

namespace rf {

class Simulator;

// Base class for every message. hash() feeds the trace hash, describe()
// feeds the human-readable trace and the viewer.
struct Message {
  virtual ~Message() = default;
  virtual std::uint64_t hash() const = 0;
  virtual std::string describe() const = 0;
};

// The only door between the system under test and the world.
class Env {
 public:
  Env(Simulator& sim, NodeId id) : sim_(sim), id_(id) {}
  NodeId id() const { return id_; }
  Time now() const;
  Rng& rng();
  void send(NodeId to, MsgPtr msg);
  TimerId set_timer(Time delay);      // fires on_timer(id) after `delay` (subject to clock drift)
  void cancel_timer(TimerId id);
  Disk& disk();
  FsyncToken fsync(const std::string& file);  // completes later via on_fsync(token)
  void note(const std::string& text);         // free-form line in the trace (role changes etc.)

 private:
  Simulator& sim_;
  NodeId id_;
};

// A process is one node's code. It is destroyed on crash and rebuilt by the
// factory on restart; only what is durable on its disk survives.
struct Process {
  virtual ~Process() = default;
  virtual void on_start(Env& env) = 0;
  virtual void on_message(Env& env, NodeId from, const MsgPtr& msg) = 0;
  virtual void on_timer(Env& env, TimerId id) = 0;
  virtual void on_fsync(Env& /*env*/, FsyncToken /*token*/) {}
};
using ProcessFactory = std::function<std::unique_ptr<Process>(NodeId)>;

struct NetConfig {
  Time min_delay = 1 * kMs;
  Time max_delay = 10 * kMs;
};

struct SimConfig {
  std::uint64_t seed = 1;
  std::uint32_t servers = 3;       // nodes [0, servers) can be crashed / partitioned
  std::uint32_t clients = 2;       // nodes [servers, servers+clients) are workload drivers
  Time horizon = 10 * kSec;        // end of run
  Time quiet = 3 * kSec;           // last `quiet` of the run: all faults healed
  NetConfig net;
  bool record_trace = false;
  std::uint64_t max_events = 5'000'000;
};

struct Violation {
  std::string invariant;
  std::string detail;
  std::uint64_t event_index = 0;
  Time at = 0;
};

struct TraceRecord {
  std::uint64_t index;
  Time at;
  EvKind kind;
  NodeId node;
  NodeId from;
  std::string desc;
  Time sent = 0;  // deliveries: when the message was sent
};

// Invariant checkers plug in here. after_event runs after every event.
struct Checker {
  virtual ~Checker() = default;
  virtual std::optional<Violation> after_event(Simulator& sim) = 0;
  virtual std::optional<Violation> at_end(Simulator& sim) = 0;
};

struct RunResult {
  std::optional<Violation> violation;
  std::uint64_t events = 0;
  Time end_time = 0;
  std::uint64_t trace_hash = 0;
};

class Simulator {
 public:
  Simulator(SimConfig cfg, ProcessFactory factory, FaultPlan plan, Strategy* strategy,
            Checker* checker = nullptr);

  RunResult run();

  // --- introspection for checkers (omniscient view) ---
  const SimConfig& config() const { return cfg_; }
  Time now() const { return now_; }
  std::uint64_t events_run() const { return events_; }
  bool alive(NodeId n) const { return nodes_[n].alive; }
  Process* process(NodeId n) { return nodes_[n].proc.get(); }
  std::uint32_t node_count() const { return static_cast<std::uint32_t>(nodes_.size()); }
  const std::vector<TraceRecord>& trace() const { return trace_; }
  bool in_quiet_period() const { return now_ >= cfg_.horizon - cfg_.quiet; }

 private:
  friend class Env;
  struct NodeState {
    std::unique_ptr<Process> proc;
    std::unique_ptr<Env> env;
    Rng rng;
    Disk disk;
    bool alive = true;
    std::uint64_t epoch = 0;     // bumped on crash; stale timers/fsyncs are ignored
    double drift = 1.0;          // timer rate factor
    std::set<TimerId> cancelled;
    std::map<FsyncToken, std::pair<std::string, std::size_t>> fsyncs;  // token -> (file, ops covered)
  };

  void schedule(Event e);
  void dispatch(const Event& e);
  void apply_fault(const FaultEvent& f);
  void heal_all();
  void crash(NodeId n, bool torn, bool corrupt);
  void restart(NodeId n);
  bool blocked(NodeId from, NodeId to) const;
  void mix_hash(const Event& e);
  void record(const Event& e, std::string desc);

  SimConfig cfg_;
  ProcessFactory factory_;
  FaultPlan plan_;
  Strategy* strategy_;
  Checker* checker_;
  Rng net_rng_;
  Rng disk_rng_;
  std::vector<NodeState> nodes_;
  std::map<std::pair<Time, std::uint64_t>, Event> queue_;
  std::uint64_t seq_ = 0;
  std::uint64_t events_ = 0;
  std::uint64_t next_timer_ = 1;
  std::uint64_t next_fsync_ = 1;
  Time now_ = 0;
  std::uint64_t hash_ = 1469598103934665603ULL;
  // network fault state
  double drop_rate_ = 0.0;
  double dup_rate_ = 0.0;
  std::vector<std::vector<bool>> blocked_;
  std::vector<TraceRecord> trace_;
  bool healed_ = false;
};

}  // namespace rf
