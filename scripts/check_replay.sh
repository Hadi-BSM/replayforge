#!/usr/bin/env bash
# Every seed run twice must give the same trace hash.
set -euo pipefail
rf="${1:-build/rf}"
for seed in $(seq 1 200); do
  a=$("$rf" run --seed "$seed" | head -1 | sed 's/.*hash=//')
  b=$("$rf" run --seed "$seed" | head -1 | sed 's/.*hash=//')
  [[ "$a" == "$b" ]] || { echo "seed $seed: $a != $b"; exit 1; }
done
echo "replay determinism: 200 seeds ok"
