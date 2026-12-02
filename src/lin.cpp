#include "rf/lin.h"

#include <algorithm>
#include <limits>
#include <unordered_set>

namespace rf {

namespace {

struct Search {
  std::vector<LinOp> ops;
  std::vector<Time> ret;
  std::vector<std::uint64_t> bits;
  std::size_t required = 0;      // number of ok ops still to linearize
  std::unordered_set<std::string> seen;
  std::uint64_t budget = 0;
  std::uint64_t states = 0;
  bool out_of_budget = false;

  bool linearized(std::size_t i) const { return (bits[i / 64] >> (i % 64)) & 1; }
  void set(std::size_t i, bool v) {
    if (v) bits[i / 64] |= (1ULL << (i % 64));
    else bits[i / 64] &= ~(1ULL << (i % 64));
  }

  bool dfs(const std::string& state) {
    if (required == 0) return true;
    if (++states > budget) { out_of_budget = true; return false; }
    std::string key(reinterpret_cast<const char*>(bits.data()), bits.size() * 8);
    key.push_back('\0');
    key += state;
    if (!seen.insert(std::move(key)).second) return false;

    // The two smallest return times among pending ops.
    constexpr Time kInf = std::numeric_limits<Time>::max();
    Time m1 = kInf, m2 = kInf;
    std::size_t arg1 = ops.size();
    for (std::size_t i = 0; i < ops.size(); ++i) {
      if (linearized(i)) continue;
      if (ret[i] < m1) { m2 = m1; m1 = ret[i]; arg1 = i; }
      else if (ret[i] < m2) m2 = ret[i];
    }
    for (std::size_t i = 0; i < ops.size(); ++i) {
      if (linearized(i)) continue;
      const Time bound = (i == arg1) ? m2 : m1;
      if (ops[i].invoke > bound) break;  // sorted by invoke: nothing later can go first
      const LinOp& op = ops[i];
      if (!op.is_put && op.value != state) continue;
      set(i, true);
      if (op.ok) --required;
      const bool found = dfs(op.is_put ? op.value : state);
      if (op.ok) ++required;
      set(i, false);
      if (found) return true;
      if (out_of_budget) return false;
    }
    return false;
  }
};

}  // namespace

LinResult check_register(const std::vector<LinOp>& in, const std::string& initial, std::uint64_t state_budget,
                         std::uint64_t* states_out) {
  Search s;
  for (const auto& op : in)
    if (op.ok || op.is_put) s.ops.push_back(op);  // indeterminate gets constrain nothing
  std::stable_sort(s.ops.begin(), s.ops.end(), [](const LinOp& a, const LinOp& b) { return a.invoke < b.invoke; });
  for (const auto& op : s.ops) {
    s.ret.push_back(op.ok ? op.complete : std::numeric_limits<Time>::max());
    if (op.ok) ++s.required;
  }
  s.bits.assign((s.ops.size() + 63) / 64 + 1, 0);
  s.budget = state_budget;
  const bool ok = s.dfs(initial);
  if (states_out) *states_out += s.states;
  if (ok) return LinResult::Linearizable;
  return s.out_of_budget ? LinResult::Unknown : LinResult::NotLinearizable;
}

}  // namespace rf
