#!/usr/bin/env bash
# Fails if code that must be deterministic uses a source of nondeterminism.
# The simulator core and the system under test may only talk to rf::Env.
set -euo pipefail
cd "$(dirname "$0")/.."
files="src/sim.cpp src/raft.cpp include/rf/sim.h include/rf/raft.h include/rf/disk.h include/rf/faults.h include/rf/strategy.h include/rf/rng.h"
banned='system_clock|steady_clock|high_resolution_clock|std::thread|sleep_for|sleep_until|[^_a-z]rand\(|random_device|getenv|unordered_map|unordered_set|std::uniform_|std::mt19937|time\(nullptr\)'
if grep -nE "$banned" $files | grep -vE "^[^:]+:[0-9]+:\s*//"; then
  echo "error: nondeterministic API used in deterministic code (see above)" >&2
  exit 1
fi
echo "determinism lint: ok"
