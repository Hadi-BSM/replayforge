#include "rf/raft.h"

#include <algorithm>
#include <cstring>
#include <sstream>

#include "rf/crc32c.h"

namespace raft {

namespace {

std::uint64_t mixh(std::uint64_t h, std::uint64_t v) {
  h ^= v + 0x9E3779B97F4A7C15ULL + (h << 6) + (h >> 2);
  return h * 0x100000001B3ULL;
}
std::uint64_t hstr(std::uint64_t h, const std::string& s) {
  for (unsigned char c : s) h = (h ^ c) * 0x100000001B3ULL;
  return mixh(h, s.size());
}

// --- tiny binary codec for the on-disk format ---
void put_u64(std::string& out, std::uint64_t v) {
  for (int i = 0; i < 8; ++i) out.push_back(static_cast<char>((v >> (8 * i)) & 0xFF));
}
void put_u32(std::string& out, std::uint32_t v) {
  for (int i = 0; i < 4; ++i) out.push_back(static_cast<char>((v >> (8 * i)) & 0xFF));
}
void put_str(std::string& out, const std::string& s) {
  put_u32(out, static_cast<std::uint32_t>(s.size()));
  out += s;
}
struct Reader {
  std::string_view s;
  std::size_t pos = 0;
  bool ok = true;
  std::uint64_t u64() {
    if (pos + 8 > s.size()) { ok = false; return 0; }
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= static_cast<std::uint64_t>(static_cast<unsigned char>(s[pos + i])) << (8 * i);
    pos += 8;
    return v;
  }
  std::uint32_t u32() {
    if (pos + 4 > s.size()) { ok = false; return 0; }
    std::uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= static_cast<std::uint32_t>(static_cast<unsigned char>(s[pos + i])) << (8 * i);
    pos += 4;
    return v;
  }
  std::string str() {
    const auto n = u32();
    if (!ok || pos + n > s.size()) { ok = false; return {}; }
    std::string v(s.substr(pos, n));
    pos += n;
    return v;
  }
};

std::string encode_entry(const Entry& e) {
  std::string body;
  put_u64(body, e.term);
  body.push_back(static_cast<char>(e.op.kind));
  put_u32(body, e.op.client);
  put_u64(body, e.op.seq);
  put_str(body, e.op.key);
  put_str(body, e.op.value);
  std::string rec;
  put_u32(rec, static_cast<std::uint32_t>(body.size()));
  put_u32(rec, rf::crc32c(body));
  return rec + body;
}

}  // namespace

std::uint64_t hash_entry(const Entry& e) {
  std::uint64_t h = mixh(1, e.term);
  h = mixh(h, e.op.kind);
  h = hstr(h, e.op.key);
  h = hstr(h, e.op.value);
  h = mixh(h, e.op.client);
  return mixh(h, e.op.seq);
}

std::string describe(const Op& op) {
  switch (op.kind) {
    case Op::Noop: return "noop";
    case Op::Put: return "put " + op.key + "=" + op.value;
    case Op::Get: return "get " + op.key;
  }
  return "?";
}

// ---------------------------------------------------------------- messages
std::uint64_t RequestVote::hash() const { return mixh(mixh(mixh(11, term), last_index), last_term); }
std::string RequestVote::describe() const {
  return "RequestVote t" + std::to_string(term) + " last=" + std::to_string(last_index) + "@t" + std::to_string(last_term);
}
std::uint64_t VoteReply::hash() const { return mixh(mixh(12, term), granted); }
std::string VoteReply::describe() const {
  return std::string("VoteReply t") + std::to_string(term) + (granted ? " granted" : " denied");
}
std::uint64_t AppendEntries::hash() const {
  std::uint64_t h = mixh(mixh(mixh(mixh(13, term), prev_index), prev_term), leader_commit);
  for (const auto& e : entries) h = mixh(h, hash_entry(e));
  return h;
}
std::string AppendEntries::describe() const {
  std::string s = "AppendEntries t" + std::to_string(term) + " prev=" + std::to_string(prev_index) + "@t" +
                  std::to_string(prev_term) + " n=" + std::to_string(entries.size()) +
                  " commit=" + std::to_string(leader_commit);
  return s;
}
std::uint64_t AppendReply::hash() const { return mixh(mixh(mixh(14, term), success), match); }
std::string AppendReply::describe() const {
  return std::string("AppendReply t") + std::to_string(term) + (success ? " ok match=" : " fail next=") +
         std::to_string(match);
}
std::uint64_t ClientRequest::hash() const { return mixh(15, hash_entry(Entry{0, op})); }
std::string ClientRequest::describe() const {
  return "Request c" + std::to_string(op.client) + "#" + std::to_string(op.seq) + " " + raft::describe(op);
}
std::uint64_t ClientReply::hash() const { return hstr(mixh(mixh(mixh(16, seq), ok), leader_hint), value); }
std::string ClientReply::describe() const {
  if (ok) return "Reply #" + std::to_string(seq) + " ok value=" + (value.empty() ? "(none)" : value);
  return "Reply #" + std::to_string(seq) + " not-leader" +
         (leader_hint == rf::kNoNode ? std::string() : " hint=n" + std::to_string(leader_hint));
}

// ---------------------------------------------------------------- observer
void Observer::flag(std::string invariant, std::string detail) {
  if (!violation) violation = rf::Violation{std::move(invariant), std::move(detail), 0, 0};
}

void Observer::on_leader(NodeId n, std::uint64_t term, const std::vector<Entry>& log) {
  auto [it, inserted] = leader_of_term.emplace(term, n);
  if (!inserted && it->second != n)
    flag("election safety", "n" + std::to_string(it->second) + " and n" + std::to_string(n) +
                                " are both leader in term " + std::to_string(term));
  for (const auto& [index, t] : committed_term_at) {
    if (index > log.size() || log[index - 1].term != t) {
      flag("leader completeness", "new leader n" + std::to_string(n) + " (term " + std::to_string(term) +
                                      ") is missing committed entry " + std::to_string(index) + "@t" + std::to_string(t));
      break;
    }
  }
}

void Observer::on_commit(NodeId, std::uint64_t index, std::uint64_t term) {
  auto [it, inserted] = committed_term_at.emplace(index, term);
  if (!inserted && it->second != term)
    flag("state machine safety", "index " + std::to_string(index) + " committed with term " +
                                     std::to_string(it->second) + " and term " + std::to_string(term));
}

void Observer::on_apply(NodeId n, std::uint64_t index, const Entry& e) {
  auto [it, inserted] = applied_at.emplace(index, e);
  if (!inserted && !(it->second == e))
    flag("state machine safety", "n" + std::to_string(n) + " applied '" + describe(e.op) + "'@t" +
                                     std::to_string(e.term) + " at index " + std::to_string(index) +
                                     " but another node applied '" + describe(it->second.op) + "'@t" +
                                     std::to_string(it->second.term));
}

// ---------------------------------------------------------------- Raft server
class RaftNode final : public rf::Process {
 public:
  RaftNode(const ClusterConfig& cfg, Observer* obs) : cfg_(cfg), obs_(obs) {}

  void on_start(Env& env) override {
    recover(env);
    become_follower(env, term_, "start");
  }

  void on_timer(Env& env, TimerId id) override {
    if (id == election_timer_) {
      election_timer_ = 0;
      if (role_ != Leader) start_election(env);
    } else if (id == heartbeat_timer_) {
      heartbeat_timer_ = 0;
      if (role_ == Leader) {
        broadcast_append(env);
        heartbeat_timer_ = env.set_timer(cfg_.heartbeat);
      }
    }
  }

  void on_fsync(Env& env, FsyncToken tok) override {
    // Run every deferred action whose fsyncs have all completed, in order.
    for (auto& p : pending_) p.waiting.erase(tok);
    std::vector<std::function<void(Env&)>> ready;
    auto it = pending_.begin();
    while (it != pending_.end() && it->waiting.empty()) {
      ready.push_back(std::move(it->fn));
      it = pending_.erase(it);
    }
    for (auto& fn : ready) fn(env);
  }

  void on_message(Env& env, NodeId from, const MsgPtr& m) override {
    if (auto* rv = dynamic_cast<const RequestVote*>(m.get())) return handle(env, from, *rv);
    if (auto* vr = dynamic_cast<const VoteReply*>(m.get())) return handle(env, from, *vr);
    if (auto* ae = dynamic_cast<const AppendEntries*>(m.get())) return handle(env, from, *ae);
    if (auto* ar = dynamic_cast<const AppendReply*>(m.get())) return handle(env, from, *ar);
    if (auto* cr = dynamic_cast<const ClientRequest*>(m.get())) return handle(env, from, *cr);
  }

 private:
  enum Role { Follower, Candidate, Leader };
  bool bug(Bug b) const { return (cfg_.bugs & b) != 0; }
  std::uint64_t last_index() const { return log_.size(); }
  std::uint64_t term_at(std::uint64_t i) const { return i == 0 || i > log_.size() ? 0 : log_[i - 1].term; }
  std::uint64_t majority() const { return cfg_.servers / 2 + 1; }

  // ---------------------------------------------------------------- persistence
  struct Pending {
    std::set<FsyncToken> waiting;
    std::function<void(Env&)> fn;
  };
  // Run `fn` once all `toks` have completed. With no tokens, run it now.
  // Deferred actions run in the order they were registered, so replies are
  // never reordered relative to each other.
  void after(Env& env, std::set<FsyncToken> toks, std::function<void(Env&)> fn) {
    if (toks.empty() && pending_.empty()) return fn(env);
    pending_.push_back({std::move(toks), std::move(fn)});
  }

  FsyncToken persist_meta(Env& env) {
    std::string body;
    put_u64(body, term_);
    put_u64(body, voted_for_);
    std::string rec;
    put_u32(rec, rf::crc32c(body));
    env.disk().overwrite("meta", rec + body);
    return env.fsync("meta");
  }

  // Append entries [from, last] to the on-disk log.
  FsyncToken persist_log_from(Env& env, std::uint64_t from) {
    for (std::uint64_t i = from; i <= last_index(); ++i) {
      offsets_.push_back(env.disk().read("log").size());
      env.disk().append("log", encode_entry(log_[i - 1]));
    }
    return env.fsync("log");
  }

  void truncate_log(Env& env, std::uint64_t keep) {  // keep entries [1, keep]
    if (keep >= last_index()) return;
    log_.resize(keep);
    env.disk().truncate("log", offsets_[keep]);
    offsets_.resize(keep);
    durable_ = std::min(durable_, keep);
  }

  void recover(Env& env) {
    Reader m{env.disk().read("meta")};
    const auto crc = m.u32();
    const std::size_t body_at = m.pos;
    const auto t = m.u64();
    const auto v = m.u64();
    const bool meta_ok = m.ok && (bug(kNoChecksum) || crc == rf::crc32c(m.s.substr(body_at, 16)));
    term_ = meta_ok ? t : 0;
    voted_for_ = meta_ok ? v : rf::kNoNode;

    const std::string data = env.disk().read("log");
    std::size_t pos = 0;
    while (pos + 8 <= data.size()) {
      Reader r{data, pos};
      const auto len = r.u32();
      const auto rcrc = r.u32();
      if (pos + 8 + len > data.size()) break;  // torn record
      const std::string_view body(data.data() + pos + 8, len);
      if (!bug(kNoChecksum) && rcrc != rf::crc32c(body)) break;  // torn or corrupt
      Reader b{body};
      Entry e;
      e.term = b.u64();
      if (b.pos + 1 > body.size()) break;
      e.op.kind = static_cast<Op::Kind>(static_cast<unsigned char>(body[b.pos]) % 3);
      b.pos += 1;
      e.op.client = b.u32();
      e.op.seq = b.u64();
      e.op.key = b.str();
      e.op.value = b.str();
      if (!b.ok) break;
      offsets_.push_back(pos);
      log_.push_back(std::move(e));
      pos += 8 + len;
    }
    if (pos < data.size()) {  // drop the torn / corrupt tail
      env.disk().truncate("log", pos);
      fsync_quietly(env, "log");
    }
    durable_ = last_index();
    env.note("recovered term=" + std::to_string(term_) + " log=" + std::to_string(last_index()));
  }
  void fsync_quietly(Env& env, const std::string& f) { (void)env.fsync(f); }

  // ---------------------------------------------------------------- roles
  void reset_election_timer(Env& env) {
    if (election_timer_) env.cancel_timer(election_timer_);
    election_timer_ = env.set_timer(static_cast<Time>(
        env.rng().uniform(static_cast<std::uint64_t>(cfg_.election_min / rf::kMs),
                          static_cast<std::uint64_t>(cfg_.election_max / rf::kMs))) * rf::kMs);
  }

  // Adopt `term` (if higher) and become a follower. Returns true if meta changed.
  bool become_follower(Env& env, std::uint64_t term, const char* why) {
    bool changed = false;
    if (term > term_) {
      term_ = term;
      voted_for_ = rf::kNoNode;
      changed = true;
      if (role_ == Leader && bug(kLeaderKeepsRole)) {
        env.note("leader saw higher term " + std::to_string(term) + " and kept its role (bug)");
        obs_->on_leader(env.id(), term_, log_);  // it now acts as leader of this term
        return changed;
      }
    }
    if (role_ != Follower) env.note(std::string("-> follower (") + why + ")");
    role_ = Follower;
    if (heartbeat_timer_) { env.cancel_timer(heartbeat_timer_); heartbeat_timer_ = 0; }
    // Seeing a higher term is not a reason to postpone our own election:
    // only a granted vote or a message from the current leader resets the
    // timer. (Resetting here let stale candidates livelock the cluster; the
    // framework found it as a liveness violation.)
    if (!election_timer_) reset_election_timer(env);
    return changed;
  }

  void start_election(Env& env) {
    ++term_;
    role_ = Candidate;
    voted_for_ = env.id();
    votes_ = {env.id()};
    leader_ = rf::kNoNode;
    env.note("-> candidate t" + std::to_string(term_));
    reset_election_timer(env);
    const std::uint64_t term = term_;
    const FsyncToken t = persist_meta(env);
    after(env, {t}, [this, term](Env& e) {
      if (role_ != Candidate || term_ != term) return;
      for (NodeId p = 0; p < cfg_.servers; ++p) {
        if (p == e.id()) continue;
        auto rv = std::make_shared<RequestVote>();
        rv->term = term;
        rv->last_index = last_index();
        rv->last_term = term_at(last_index());
        e.send(p, rv);
      }
      if (votes_.size() >= majority()) become_leader(e);
    });
  }

  void become_leader(Env& env) {
    role_ = Leader;
    leader_ = env.id();
    env.note("-> LEADER t" + std::to_string(term_));
    if (election_timer_) { env.cancel_timer(election_timer_); election_timer_ = 0; }
    next_.assign(cfg_.servers, last_index() + 1);
    match_.assign(cfg_.servers, 0);
    obs_->on_leader(env.id(), term_, log_);
    // A no-op in the new term lets earlier entries commit safely.
    if (cfg_.leader_noop) append_local(env, Entry{term_, Op{}});
    broadcast_append(env);
    heartbeat_timer_ = env.set_timer(cfg_.heartbeat);
  }

  void append_local(Env& env, Entry e) {
    log_.push_back(std::move(e));
    const std::uint64_t idx = last_index();
    const FsyncToken t = persist_log_from(env, idx);
    if (bug(kAckBeforeFsync)) {
      durable_ = std::max(durable_, idx);
      return;
    }
    const std::uint64_t term = log_.back().term;
    after(env, {t}, [this, idx, term](Env& e2) {
      if (term_at(idx) == term) durable_ = std::max(durable_, idx);
      if (role_ == Leader) advance_commit(e2);
    });
  }

  // ---------------------------------------------------------------- replication
  void send_append(Env& env, NodeId p) {
    auto ae = std::make_shared<AppendEntries>();
    ae->term = term_;
    ae->prev_index = next_[p] - 1;
    ae->prev_term = term_at(ae->prev_index);
    ae->leader_commit = commit_;
    for (std::uint64_t i = next_[p]; i <= last_index() && ae->entries.size() < 32; ++i) ae->entries.push_back(log_[i - 1]);
    env.send(p, ae);
  }
  void broadcast_append(Env& env) {
    for (NodeId p = 0; p < cfg_.servers; ++p)
      if (p != env.id()) send_append(env, p);
  }

  void advance_commit(Env& env) {
    for (std::uint64_t n = last_index(); n > commit_; --n) {
      if (!bug(kFigure8Commit) && term_at(n) != term_) break;  // only count current-term entries
      std::uint64_t count = durable_ >= n ? 1 : 0;
      for (NodeId p = 0; p < cfg_.servers; ++p)
        if (p != env.id() && match_[p] >= n) ++count;
      if (count >= majority()) {
        for (std::uint64_t i = commit_ + 1; i <= n; ++i) obs_->on_commit(env.id(), i, term_at(i));
        commit_ = n;
        apply(env, commit_);
        break;
      }
    }
  }

  void apply(Env& env, std::uint64_t upto) {
    while (applied_ < upto && applied_ < last_index()) {
      ++applied_;
      const Entry& e = log_[applied_ - 1];
      obs_->on_apply(env.id(), applied_, e);
      std::string result;
      const Op& op = e.op;
      if (op.kind != Op::Noop) {
        auto& sess = sessions_[op.client];
        if (op.seq > sess.first) {
          if (op.kind == Op::Put) kv_[op.key] = op.value;
          result = kv_[op.key];
          sess = {op.seq, result};
        } else {
          result = sess.second;
        }
      }
      auto it = waiting_.find(applied_);
      if (it != waiting_.end()) {
        if (role_ == Leader && it->second.first == op.client && it->second.second == op.seq) {
          auto rep = std::make_shared<ClientReply>();
          rep->seq = op.seq;
          rep->ok = true;
          rep->value = result;
          rep->leader_hint = env.id();
          env.send(op.client, rep);
        }
        waiting_.erase(it);
      }
    }
  }

  // ---------------------------------------------------------------- handlers
  void handle(Env& env, NodeId from, const RequestVote& rv) {
    bool changed = false;
    if (rv.term > term_) changed = become_follower(env, rv.term, "higher term in RequestVote");
    const bool up_to_date = rv.last_term > term_at(last_index()) ||
                            (rv.last_term == term_at(last_index()) && rv.last_index >= last_index());
    bool grant = rv.term == term_ && (voted_for_ == rf::kNoNode || voted_for_ == from) &&
                 (up_to_date || bug(kVoteNoLogCheck));
    if (grant && role_ == Leader) grant = false;
    if (grant) {
      if (voted_for_ != from) changed = true;
      voted_for_ = from;
      reset_election_timer(env);
    }
    auto rep = std::make_shared<VoteReply>();
    rep->term = term_;
    rep->granted = grant;
    if (!changed || bug(kVoteBeforeFsync)) {
      if (changed) (void)persist_meta(env);
      env.send(from, rep);
      return;
    }
    const FsyncToken t = persist_meta(env);
    after(env, {t}, [from, rep](Env& e) { e.send(from, rep); });
  }

  void handle(Env& env, NodeId from, const VoteReply& vr) {
    if (vr.term > term_) {
      if (become_follower(env, vr.term, "higher term in VoteReply")) (void)persist_meta(env);
      return;
    }
    if (role_ != Candidate || vr.term != term_ || !vr.granted) return;
    votes_.insert(from);
    if (votes_.size() >= majority()) become_leader(env);
  }

  void handle(Env& env, NodeId from, const AppendEntries& ae) {
    auto rep = std::make_shared<AppendReply>();
    if (ae.term < term_) {
      rep->term = term_;
      rep->success = false;
      rep->match = 0;
      env.send(from, rep);
      return;
    }
    bool meta_changed = false;
    if (ae.term > term_ || role_ != Follower) meta_changed = become_follower(env, ae.term, "AppendEntries");
    if (role_ == Leader) return;  // only reachable with kLeaderKeepsRole
    leader_ = from;
    reset_election_timer(env);
    std::set<FsyncToken> toks;
    if (meta_changed) toks.insert(persist_meta(env));
    rep->term = term_;

    if (ae.prev_index > last_index() || term_at(ae.prev_index) != ae.prev_term) {
      rep->success = false;
      rep->match = std::max<std::uint64_t>(1, std::min(ae.prev_index, last_index() + 1));
      after(env, toks, [from, rep](Env& e) { e.send(from, rep); });
      return;
    }

    std::uint64_t idx = ae.prev_index;
    std::uint64_t first_new = 0;
    for (const Entry& e : ae.entries) {
      ++idx;
      if (idx <= last_index()) {
        if (term_at(idx) == e.term) continue;
        if (bug(kKeepStaleSuffix)) {
          // Replace just this entry and keep the stale tail after it.
          std::vector<Entry> tail(log_.begin() + static_cast<std::ptrdiff_t>(idx), log_.end());
          truncate_log(env, idx - 1);
          log_.push_back(e);
          for (auto& t : tail) log_.push_back(t);
          first_new = first_new ? first_new : idx;
          break;
        }
        truncate_log(env, idx - 1);
      }
      log_.push_back(e);
      if (!first_new) first_new = idx;
    }
    if (first_new) toks.insert(persist_log_from(env, first_new));
    const std::uint64_t match = ae.prev_index + ae.entries.size();

    if (ae.leader_commit > commit_) commit_ = std::min(ae.leader_commit, match);
    apply(env, bug(kApplyUncommitted) ? last_index() : commit_);

    rep->success = true;
    rep->match = match;
    if (bug(kAckBeforeFsync)) {
      env.send(from, rep);
      return;
    }
    after(env, toks, [from, rep](Env& e) { e.send(from, rep); });
  }

  void handle(Env& env, NodeId from, const AppendReply& ar) {
    if (ar.term > term_) {
      if (become_follower(env, ar.term, "higher term in AppendReply")) (void)persist_meta(env);
      return;
    }
    if (role_ != Leader || ar.term != term_) return;
    if (ar.success) {
      match_[from] = std::max(match_[from], ar.match);
      next_[from] = std::max(next_[from], ar.match + 1);
      advance_commit(env);
      if (next_[from] <= last_index()) send_append(env, from);
    } else {
      next_[from] = std::max<std::uint64_t>(1, std::min(next_[from] - 1, ar.match));
      send_append(env, from);
    }
  }

  void handle(Env& env, NodeId from, const ClientRequest& cr) {
    auto reply_not_leader = [&] {
      auto rep = std::make_shared<ClientReply>();
      rep->seq = cr.op.seq;
      rep->ok = false;
      rep->leader_hint = leader_;
      env.send(from, rep);
    };
    if (role_ != Leader) return reply_not_leader();
    if (cr.op.kind == Op::Get && bug(kStaleLocalRead)) {
      auto rep = std::make_shared<ClientReply>();
      rep->seq = cr.op.seq;
      rep->ok = true;
      rep->value = kv_[cr.op.key];
      rep->leader_hint = env.id();
      env.send(from, rep);
      return;
    }
    // Retry of something already applied: answer from the session table.
    auto s = sessions_.find(cr.op.client);
    if (s != sessions_.end() && cr.op.seq <= s->second.first) {
      if (cr.op.seq == s->second.first) {
        auto rep = std::make_shared<ClientReply>();
        rep->seq = cr.op.seq;
        rep->ok = true;
        rep->value = s->second.second;
        rep->leader_hint = env.id();
        env.send(from, rep);
      }
      return;
    }
    // Retry of something already in the log: just wait for it.
    for (const auto& [idx, cs] : waiting_)
      if (cs.first == cr.op.client && cs.second == cr.op.seq) return;
    append_local(env, Entry{term_, cr.op});
    waiting_[last_index()] = {cr.op.client, cr.op.seq};
    broadcast_append(env);
  }

  const ClusterConfig& cfg_;
  Observer* obs_;
  // persistent (mirrored on disk)
  std::uint64_t term_ = 0;
  NodeId voted_for_ = rf::kNoNode;
  std::vector<Entry> log_;
  std::vector<std::uint64_t> offsets_;   // byte offset of each log entry in "log"
  // volatile
  Role role_ = Follower;
  NodeId leader_ = rf::kNoNode;
  std::uint64_t commit_ = 0, applied_ = 0, durable_ = 0;
  std::set<NodeId> votes_;
  std::vector<std::uint64_t> next_, match_;
  TimerId election_timer_ = 0, heartbeat_timer_ = 0;
  std::vector<Pending> pending_;
  std::map<std::string, std::string> kv_;
  std::map<NodeId, std::pair<std::uint64_t, std::string>> sessions_;  // client -> (last seq, result)
  std::map<std::uint64_t, std::pair<NodeId, std::uint64_t>> waiting_; // index -> (client, seq)
};

// ---------------------------------------------------------------- client
class KvClient final : public rf::Process {
 public:
  KvClient(const ClusterConfig& cfg, Observer* obs) : cfg_(cfg), obs_(obs) {}

  void on_start(Env& env) override {
    guess_ = static_cast<NodeId>(env.rng().uniform(0, cfg_.servers - 1));
    think(env);
  }

  void on_timer(Env& env, TimerId id) override {
    if (id == think_timer_) {
      think_timer_ = 0;
      start_op(env);
    } else if (id == timeout_timer_) {
      timeout_timer_ = 0;
      if (!in_flight_) return;
      if (++attempts_ >= 8) {  // give up: the op is indeterminate
        obs_->history[hist_].ok = false;
        in_flight_ = false;
        think(env);
        return;
      }
      guess_ = (guess_ + 1) % cfg_.servers;
      send(env);
    }
  }

  void on_message(Env& env, NodeId, const MsgPtr& m) override {
    auto* rep = dynamic_cast<const ClientReply*>(m.get());
    if (!rep || !in_flight_ || rep->seq != op_.seq) return;
    if (!rep->ok) {
      guess_ = rep->leader_hint < cfg_.servers ? rep->leader_hint : (guess_ + 1) % cfg_.servers;
      return;  // the request timer will resend
    }
    auto& h = obs_->history[hist_];
    h.ok = true;
    h.complete = env.now();
    if (h.kind == Op::Get) h.value = rep->value;
    if (env.now() >= cfg_.quiet_start) ++obs_->ok_in_quiet;
    in_flight_ = false;
    if (timeout_timer_) { env.cancel_timer(timeout_timer_); timeout_timer_ = 0; }
    think(env);
  }

 private:
  void think(Env& env) {
    think_timer_ = env.set_timer(static_cast<Time>(env.rng().uniform(20, 150)) * rf::kMs);
  }
  void start_op(Env& env) {
    const bool quiet = env.now() >= cfg_.quiet_start;
    if (!quiet && done_ >= cfg_.ops_per_client) return think_until_quiet(env);
    if (quiet && probes_ >= cfg_.probes_per_client) return;
    quiet ? ++probes_ : ++done_;
    static const char* keys[] = {"x", "y", "z"};
    op_ = Op{};
    op_.client = env.id();
    op_.seq = ++seq_;
    op_.key = keys[env.rng().uniform(0, 2)];
    if (!quiet && env.rng().chance(0.6)) {
      op_.kind = Op::Put;
      op_.value = "c" + std::to_string(env.id()) + "." + std::to_string(op_.seq);
    } else {
      op_.kind = Op::Get;
    }
    hist_ = obs_->history.size();
    obs_->history.push_back({env.id(), op_.kind, op_.key, op_.value, env.now(), 0, false});
    in_flight_ = true;
    attempts_ = 0;
    send(env);
  }
  void think_until_quiet(Env& env) {
    if (env.now() < cfg_.quiet_start)
      think_timer_ = env.set_timer(std::max<Time>(rf::kMs, cfg_.quiet_start - env.now()));
  }
  void send(Env& env) {
    auto req = std::make_shared<ClientRequest>();
    req->op = op_;
    env.send(guess_, req);
    if (timeout_timer_) env.cancel_timer(timeout_timer_);
    timeout_timer_ = env.set_timer(150 * rf::kMs);
  }

  const ClusterConfig& cfg_;
  Observer* obs_;
  Op op_;
  NodeId guess_ = 0;
  std::uint64_t seq_ = 0;
  std::uint32_t done_ = 0, probes_ = 0, attempts_ = 0;
  bool in_flight_ = false;
  std::size_t hist_ = 0;
  TimerId think_timer_ = 0, timeout_timer_ = 0;
};

rf::ProcessFactory make_factory(const ClusterConfig& cfg, Observer* obs) {
  return [&cfg, obs](NodeId id) -> std::unique_ptr<rf::Process> {
    if (id < cfg.servers) return std::make_unique<RaftNode>(cfg, obs);
    return std::make_unique<KvClient>(cfg, obs);
  };
}

}  // namespace raft
