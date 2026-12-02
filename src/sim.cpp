#include "rf/sim.h"

#include <algorithm>
#include <cmath>

namespace rf {

namespace {
constexpr std::uint64_t kHealAllId = ~0ULL;

inline std::uint64_t mix(std::uint64_t h, std::uint64_t v) {
  h ^= v + 0x9E3779B97F4A7C15ULL + (h << 6) + (h >> 2);
  return h * 0x100000001B3ULL;
}
}  // namespace

// ----------------------------------------------------------------------------
// Env

Time Env::now() const { return sim_.now_; }
Rng& Env::rng() { return sim_.nodes_[id_].rng; }
Disk& Env::disk() { return sim_.nodes_[id_].disk; }

void Env::send(NodeId to, MsgPtr msg) {
  auto& s = sim_;
  if (to >= s.nodes_.size()) return;
  if (s.blocked(id_, to)) {
    if (s.cfg_.record_trace)
      s.trace_.push_back({s.events_, s.now_, EvKind::Note, id_, to, "dropped by partition: " + msg->describe()});
    return;
  }
  if (s.net_rng_.chance(s.drop_rate_)) {
    if (s.cfg_.record_trace)
      s.trace_.push_back({s.events_, s.now_, EvKind::Note, id_, to, "dropped by network: " + msg->describe()});
    return;
  }
  const int copies = s.net_rng_.chance(s.dup_rate_) ? 2 : 1;
  for (int c = 0; c < copies; ++c) {
    const Time delay = static_cast<Time>(s.net_rng_.uniform(static_cast<std::uint64_t>(s.cfg_.net.min_delay / kMs),
                                                           static_cast<std::uint64_t>(s.cfg_.net.max_delay / kMs))) * kMs;
    Event e;
    e.at = s.now_ + delay;
    e.kind = EvKind::Deliver;
    e.node = to;
    e.from = id_;
    e.sent = s.now_;
    e.msg = msg;
    s.schedule(std::move(e));
  }
}

TimerId Env::set_timer(Time delay) {
  auto& s = sim_;
  auto& n = s.nodes_[id_];
  // Clock drift scales timer durations. Times are rounded to whole ms so
  // that ties with message deliveries happen and the strategy matters.
  Time d = static_cast<Time>(std::llround(static_cast<double>(delay) * n.drift / kMs)) * kMs;
  if (d < kMs) d = kMs;
  const TimerId id = s.next_timer_++;
  Event e;
  e.at = s.now_ + d;
  e.kind = EvKind::Timer;
  e.node = id_;
  e.epoch = n.epoch;
  e.id = id;
  s.schedule(std::move(e));
  return id;
}

void Env::cancel_timer(TimerId id) { sim_.nodes_[id_].cancelled.insert(id); }

FsyncToken Env::fsync(const std::string& file) {
  auto& s = sim_;
  auto& n = s.nodes_[id_];
  const FsyncToken tok = s.next_fsync_++;
  n.fsyncs[tok] = {file, n.disk.pending_ops(file)};
  Event e;
  e.at = s.now_ + static_cast<Time>(s.disk_rng_.uniform(1, 5)) * kMs;
  e.kind = EvKind::FsyncDone;
  e.node = id_;
  e.epoch = n.epoch;
  e.id = tok;
  s.schedule(std::move(e));
  return tok;
}

void Env::note(const std::string& text) {
  auto& s = sim_;
  if (s.cfg_.record_trace) s.trace_.push_back({s.events_, s.now_, EvKind::Note, id_, kNoNode, text});
}

// ----------------------------------------------------------------------------
// Simulator

Simulator::Simulator(SimConfig cfg, ProcessFactory factory, FaultPlan plan, Strategy* strategy,
                     Checker* checker)
    : cfg_(cfg),
      factory_(std::move(factory)),
      plan_(std::move(plan)),
      strategy_(strategy),
      checker_(checker),
      net_rng_(Rng(cfg.seed).fork(1)),
      disk_rng_(Rng(cfg.seed).fork(2)) {
  const std::uint32_t total = cfg_.servers + cfg_.clients;
  nodes_.resize(total);
  Rng root(cfg_.seed);
  for (NodeId i = 0; i < total; ++i) {
    nodes_[i].rng = root.fork(100 + i);
    nodes_[i].env = std::make_unique<Env>(*this, i);
    nodes_[i].proc = factory_(i);
  }
  blocked_.assign(total, std::vector<bool>(total, false));
}

void Simulator::schedule(Event e) {
  e.seq = seq_++;
  const auto key = std::make_pair(e.at, e.seq);
  queue_.emplace(key, std::move(e));
}

bool Simulator::blocked(NodeId from, NodeId to) const { return blocked_[from][to]; }

void Simulator::mix_hash(const Event& e) {
  std::uint64_t h = hash_;
  h = mix(h, static_cast<std::uint64_t>(e.at));
  h = mix(h, static_cast<std::uint64_t>(e.kind));
  h = mix(h, e.node);
  h = mix(h, e.from);
  if (e.kind == EvKind::Timer || e.kind == EvKind::Fault) h = mix(h, e.id);
  if (e.msg) h = mix(h, e.msg->hash());
  hash_ = h;
}

void Simulator::record(const Event& e, std::string desc) {
  if (!cfg_.record_trace) return;
  trace_.push_back({events_, e.at, e.kind, e.node, e.from, std::move(desc), e.sent});
}

void Simulator::crash(NodeId n, bool torn, bool corrupt) {
  auto& st = nodes_[n];
  if (!st.alive) return;
  st.alive = false;
  ++st.epoch;
  const std::string lost = st.disk.crash(disk_rng_, torn, corrupt);
  st.proc.reset();
  st.cancelled.clear();
  st.fsyncs.clear();
  if (cfg_.record_trace && !lost.empty())
    trace_.push_back({events_, now_, EvKind::Note, n, kNoNode, "disk after crash: " + lost});
}

void Simulator::restart(NodeId n) {
  auto& st = nodes_[n];
  if (st.alive) return;
  st.alive = true;
  st.proc = factory_(n);
  // Start synchronously: no message or timer may reach a process before its
  // start-up (recovery) code has run.
  if (cfg_.record_trace) trace_.push_back({events_, now_, EvKind::Start, n, kNoNode, "restart"});
  st.proc->on_start(*st.env);
}

void Simulator::heal_all() {
  drop_rate_ = 0.0;
  dup_rate_ = 0.0;
  for (auto& row : blocked_) std::fill(row.begin(), row.end(), false);
  for (NodeId i = 0; i < cfg_.servers; ++i) {
    nodes_[i].drift = 1.0;
    restart(i);
  }
  healed_ = true;
}

void Simulator::apply_fault(const FaultEvent& f) {
  if (in_quiet_period()) return;  // nothing breaks during the quiet period
  switch (f.kind) {
    case FaultEvent::Crash:
      if (f.a < cfg_.servers) crash(f.a, f.b & 1, f.b & 2);
      break;
    case FaultEvent::Restart:
      if (f.a < cfg_.servers) restart(f.a);
      break;
    case FaultEvent::Partition:
      for (NodeId i = 0; i < cfg_.servers; ++i)
        for (NodeId j = 0; j < cfg_.servers; ++j)
          blocked_[i][j] = (((f.a >> i) & 1u) != ((f.a >> j) & 1u));
      break;
    case FaultEvent::OneWay:
      if (f.a < cfg_.servers && f.b < cfg_.servers) blocked_[f.a][f.b] = true;
      break;
    case FaultEvent::Heal:
      for (auto& row : blocked_) std::fill(row.begin(), row.end(), false);
      break;
    case FaultEvent::SetDrop: drop_rate_ = f.x; break;
    case FaultEvent::SetDup: dup_rate_ = f.x; break;
    case FaultEvent::ClockDrift:
      if (f.a < cfg_.servers) nodes_[f.a].drift = f.x;
      break;
  }
}

void Simulator::dispatch(const Event& e) {
  if (e.kind == EvKind::Fault) {
    if (e.id == kHealAllId) {
      record(e, "quiet period: heal everything, restart crashed nodes");
      heal_all();
    } else {
      const auto& f = plan_.events[e.id];
      record(e, describe(f));
      apply_fault(f);
    }
    return;
  }
  auto& st = nodes_[e.node];
  if (!st.alive) return;
  auto& ex = st;
  switch (e.kind) {
    case EvKind::Start:
      if (e.epoch != st.epoch) return;
      record(e, "start");
      st.proc->on_start(*st.env);
      break;
    case EvKind::Deliver:
      record(e, e.msg->describe());
      st.proc->on_message(*st.env, e.from, e.msg);
      break;
    case EvKind::Timer:
      if (e.epoch != st.epoch) return;
      if (ex.cancelled.erase(e.id)) return;
      record(e, "timer");
      st.proc->on_timer(*st.env, e.id);
      break;
    case EvKind::FsyncDone: {
      if (e.epoch != st.epoch) return;
      auto it = ex.fsyncs.find(e.id);
      if (it == ex.fsyncs.end()) return;
      // Ops already made durable by an earlier fsync shift the count down.
      st.disk.make_durable(it->second.first, it->second.second);
      for (auto& [tok, fs] : ex.fsyncs)
        if (tok != e.id && fs.first == it->second.first)
          fs.second = fs.second > it->second.second ? fs.second - it->second.second : 0;
      ex.fsyncs.erase(it);
      record(e, "fsync done");
      st.proc->on_fsync(*st.env, e.id);
      break;
    }
    default: break;
  }
}

RunResult Simulator::run() {
  RunResult res;
  for (NodeId i = 0; i < nodes_.size(); ++i) {
    Event e;
    e.at = 0;
    e.kind = EvKind::Start;
    e.node = i;
    schedule(std::move(e));
  }
  for (std::size_t i = 0; i < plan_.events.size(); ++i) {
    Event e;
    e.at = plan_.events[i].at;
    e.kind = EvKind::Fault;
    e.id = i;
    schedule(std::move(e));
  }
  {
    Event e;
    e.at = cfg_.horizon - cfg_.quiet;
    e.kind = EvKind::Fault;
    e.id = kHealAllId;
    schedule(std::move(e));
  }

  std::vector<const Event*> ready;
  std::vector<decltype(queue_)::iterator> its;
  while (!queue_.empty() && events_ < cfg_.max_events) {
    const Time t = queue_.begin()->first.first;
    if (t > cfg_.horizon) break;
    ready.clear();
    its.clear();
    for (auto it = queue_.begin(); it != queue_.end() && it->first.first == t && ready.size() < 64; ++it) {
      ready.push_back(&it->second);
      its.push_back(it);
    }
    std::size_t pick = ready.size() == 1 ? 0 : strategy_->choose(ready);
    if (pick >= ready.size()) pick = 0;
    Event e = std::move(its[pick]->second);
    queue_.erase(its[pick]);
    now_ = e.at;
    mix_hash(e);
    dispatch(e);
    ++events_;
    if (checker_) {
      if (auto v = checker_->after_event(*this)) {
        v->event_index = events_;
        v->at = now_;
        res.violation = v;
        break;
      }
    }
  }
  if (!res.violation && checker_) {
    now_ = std::max(now_, cfg_.horizon);
    if (auto v = checker_->at_end(*this)) {
      v->event_index = events_;
      v->at = now_;
      res.violation = v;
    }
  }
  res.events = events_;
  res.end_time = now_;
  res.trace_hash = hash_;
  return res;
}

}  // namespace rf
