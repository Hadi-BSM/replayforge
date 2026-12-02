// A Raft-replicated key-value store, written only against rf::Env.
// It is the first system under test. Planted bugs are switched on with a
// bitmask so the benchmark can measure what the framework catches.
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "rf/sim.h"

namespace raft {

using rf::Env;
using rf::FsyncToken;
using rf::MsgPtr;
using rf::NodeId;
using rf::Time;
using rf::TimerId;

// ---------------------------------------------------------------- planted bugs
enum Bug : std::uint32_t {
  kNone = 0,
  kVoteNoLogCheck = 1u << 1,       // grant votes without the "log at least as up-to-date" check
  kVoteBeforeFsync = 1u << 2,      // reply to RequestVote before votedFor is durable
  kFigure8Commit = 1u << 3,        // commit old-term entries by counting replicas (Raft paper, Fig. 8)
  kKeepStaleSuffix = 1u << 4,      // on a log conflict, replace one entry but keep the stale tail
  kLeaderKeepsRole = 1u << 5,      // a leader adopts a higher term without stepping down
  kApplyUncommitted = 1u << 6,     // followers apply entries before they are committed
  kAckBeforeFsync = 1u << 7,       // count/ack log entries before they are durable
  kStaleLocalRead = 1u << 8,       // leader serves reads from local state, not through the log
  kNoChecksum = 1u << 9,           // skip CRC checks when recovering the log from disk
};
struct BugInfo { std::uint32_t id; Bug bug; const char* name; const char* expected; };
inline const std::vector<BugInfo>& all_bugs() {
  static const std::vector<BugInfo> v = {
      {1, kVoteNoLogCheck, "vote-no-log-check", "leader completeness"},
      {2, kVoteBeforeFsync, "vote-before-fsync", "election safety"},
      {3, kFigure8Commit, "figure8-commit", "state machine safety"},
      {4, kKeepStaleSuffix, "keep-stale-suffix", "state machine safety"},
      {5, kLeaderKeepsRole, "leader-keeps-role", "election safety"},
      {6, kApplyUncommitted, "apply-uncommitted", "state machine safety"},
      {7, kAckBeforeFsync, "ack-before-fsync", "durability / linearizability"},
      {8, kStaleLocalRead, "stale-local-read", "linearizability"},
      {9, kNoChecksum, "no-checksum", "state machine safety"},
  };
  return v;
}

// ---------------------------------------------------------------- data
struct Op {
  enum Kind : std::uint8_t { Noop, Put, Get } kind = Noop;
  std::string key, value;
  NodeId client = rf::kNoNode;
  std::uint64_t seq = 0;
  bool operator==(const Op&) const = default;
};
struct Entry {
  std::uint64_t term = 0;
  Op op;
  bool operator==(const Entry&) const = default;
};
std::uint64_t hash_entry(const Entry& e);
std::string describe(const Op& op);

// ---------------------------------------------------------------- messages
struct RequestVote final : rf::Message {
  std::uint64_t term, last_index, last_term;
  std::uint64_t hash() const override;
  std::string describe() const override;
};
struct VoteReply final : rf::Message {
  std::uint64_t term;
  bool granted;
  std::uint64_t hash() const override;
  std::string describe() const override;
};
struct AppendEntries final : rf::Message {
  std::uint64_t term, prev_index, prev_term, leader_commit;
  std::vector<Entry> entries;
  std::uint64_t hash() const override;
  std::string describe() const override;
};
struct AppendReply final : rf::Message {
  std::uint64_t term;
  bool success;
  std::uint64_t match;  // on success: last index now matching; on failure: suggested next index
  std::uint64_t hash() const override;
  std::string describe() const override;
};
struct ClientRequest final : rf::Message {
  Op op;
  std::uint64_t hash() const override;
  std::string describe() const override;
};
struct ClientReply final : rf::Message {
  std::uint64_t seq;
  bool ok;
  std::string value;
  NodeId leader_hint;
  std::uint64_t hash() const override;
  std::string describe() const override;
};

// ---------------------------------------------------------------- observer
// Cluster-wide recorder owned by the test harness. It survives node crashes,
// so invariants can be checked across the whole history of the run.
struct HistoryOp {
  NodeId client;
  Op::Kind kind;
  std::string key;
  std::string value;     // put: written value; get: value read (when ok)
  Time invoke = 0;
  Time complete = 0;     // only meaningful when ok
  bool ok = false;       // false = indeterminate (timed out); may or may not have happened
};

struct Observer {
  // invariants flag the first violation they see
  std::optional<rf::Violation> violation;
  std::map<std::uint64_t, NodeId> leader_of_term;              // election safety
  std::map<std::uint64_t, Entry> applied_at;                   // state machine safety
  std::map<std::uint64_t, std::uint64_t> committed_term_at;    // leader completeness
  std::vector<HistoryOp> history;                              // linearizability
  std::uint64_t ok_in_quiet = 0;                               // liveness

  void on_leader(NodeId n, std::uint64_t term, const std::vector<Entry>& log);
  void on_commit(NodeId n, std::uint64_t index, std::uint64_t term);
  void on_apply(NodeId n, std::uint64_t index, const Entry& e);
  void flag(std::string invariant, std::string detail);
};

// ---------------------------------------------------------------- processes
struct ClusterConfig {
  std::uint32_t servers = 3;
  std::uint32_t clients = 2;
  std::uint32_t ops_per_client = 50;   // before the quiet period
  std::uint32_t probes_per_client = 3; // during the quiet period (liveness)
  std::uint32_t bugs = kNone;
  bool leader_noop = true;             // append a no-op when elected (standard; masks Figure 8)
  Time election_min = 150 * rf::kMs, election_max = 300 * rf::kMs;
  Time heartbeat = 50 * rf::kMs;
  Time quiet_start = 0;                // set by the harness
};

rf::ProcessFactory make_factory(const ClusterConfig& cfg, Observer* obs);

}  // namespace raft
