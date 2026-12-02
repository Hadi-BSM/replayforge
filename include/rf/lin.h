// Linearizability checking for a key-value store, one register per key.
//
// The search follows Wing & Gong (1993) with the memoisation used by Lowe
// (2017) and by tools like Porcupine: try to linearize, one by one, any
// pending operation that could have happened first, and cache every
// (set of linearized ops, register value) state already explored. The history
// is split per key first (linearizability is compositional), which keeps each
// search small.
//
// Operations that timed out (ok == false) are indeterminate: a timed-out put
// may take effect at any point after its invocation, or never; a timed-out
// get constrains nothing and is dropped.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "rf/types.h"

namespace rf {

struct LinOp {
  bool is_put = false;
  std::string value;    // put: value written; get: value observed
  Time invoke = 0;
  Time complete = 0;
  bool ok = true;       // false: indeterminate (complete treated as +infinity)
};

enum class LinResult { Linearizable, NotLinearizable, Unknown };

struct LinReport {
  LinResult result = LinResult::Linearizable;
  std::string key;          // first key that failed
  std::uint64_t states = 0; // states explored, summed over keys
};

// Check one register. `initial` is the value before any operation.
LinResult check_register(const std::vector<LinOp>& ops, const std::string& initial, std::uint64_t state_budget,
                         std::uint64_t* states_out = nullptr);

}  // namespace rf
