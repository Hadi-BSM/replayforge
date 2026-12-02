// Scheduling strategies decide which of several events that are ready at the
// same virtual time runs first. Network delays are whole milliseconds, so such
// ties are common, and their order is exactly where ordering bugs hide.
#pragma once
#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "rf/rng.h"
#include "rf/types.h"

namespace rf {

struct Strategy {
  virtual ~Strategy() = default;
  // `ready` is non-empty and sorted by sequence number. Return an index into it.
  virtual std::size_t choose(const std::vector<const Event*>& ready) = 0;
  virtual std::string name() const = 0;
};

// Run ties in scheduling order. Fully predictable baseline.
struct FifoStrategy final : Strategy {
  std::size_t choose(const std::vector<const Event*>&) override { return 0; }
  std::string name() const override { return "fifo"; }
};

// Run a uniformly random ready event.
struct RandomStrategy final : Strategy {
  explicit RandomStrategy(Rng rng) : rng_(rng) {}
  std::size_t choose(const std::vector<const Event*>& ready) override {
    return static_cast<std::size_t>(rng_.uniform(0, ready.size() - 1));
  }
  std::string name() const override { return "random"; }
  Rng rng_;
};

// Probabilistic Concurrency Testing (Burckhardt, Kothari, Musuvathi, Nagarakatte,
// ASPLOS 2010), adapted: the "threads" are nodes, and a scheduling step is a
// choice among same-time ready events. Each node gets a random priority; the
// highest-priority node's earliest ready event runs; at d-1 random steps the
// running node's priority drops below everyone else's.
//
// The paper's probability bound is proven for threads in shared memory. This
// mapping onto message ordering is our adaptation, so its benefit is measured
// in the benchmark rather than assumed.
struct PctStrategy final : Strategy {
  PctStrategy(Rng rng, std::uint32_t nodes, std::uint32_t depth, std::uint64_t expected_steps)
      : prio_(nodes) {
    // Initial priorities: a random permutation of [depth, depth + nodes).
    for (std::uint32_t i = 0; i < nodes; ++i) prio_[i] = depth + i;
    for (std::uint32_t i = nodes; i > 1; --i)
      std::swap(prio_[i - 1], prio_[rng.uniform(0, i - 1)]);
    for (std::uint32_t i = 1; i < depth; ++i) change_points_.push_back(rng.uniform(1, expected_steps));
    std::sort(change_points_.begin(), change_points_.end());
  }

  std::size_t choose(const std::vector<const Event*>& ready) override {
    std::size_t best = 0;
    for (std::size_t i = 1; i < ready.size(); ++i)
      if (priority(ready[i]->node) > priority(ready[best]->node)) best = i;
    ++step_;
    while (next_change_ < change_points_.size() && change_points_[next_change_] <= step_) {
      const NodeId n = ready[best]->node;
      if (n < prio_.size()) prio_[n] = static_cast<std::uint32_t>(next_change_);  // below all initial priorities
      ++next_change_;
    }
    return best;
  }
  std::string name() const override { return "pct"; }

 private:
  std::uint32_t priority(NodeId n) const { return n < prio_.size() ? prio_[n] : 0; }
  std::vector<std::uint32_t> prio_;
  std::vector<std::uint64_t> change_points_;
  std::size_t next_change_ = 0;
  std::uint64_t step_ = 0;
};

}  // namespace rf
