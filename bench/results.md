| # | Planted bug | Random: first failing seed | PCT: first failing seed | Caught by | Faults before → after minimising (random) |
|---|---|---|---|---|---|
| 0 | none (correct build) | 0 violations in 100,000 seeds | 0 violations in 100,000 seeds | — | — |
| 1 | vote-no-log-check | seed 1 | seed 1 | leader completeness | 18 → 3 |
| 2 | vote-before-fsync | seed 6,056 | seed 42,824 | election safety | 23 → 9 |
| 3 | figure8-commit | not found in 100,000 | not found in 100,000 | — | — |
| 4 | keep-stale-suffix | seed 2 | seed 2 | state machine safety | 22 → 2 |
| 5 | leader-keeps-role | seed 1 | seed 1 | election safety | 18 → 1 |
| 6 | apply-uncommitted | seed 258 | seed 181 | state machine safety | 21 → 4 |
| 7 | ack-before-fsync | seed 3,597 | seed 2,418 | leader completeness | 19 → 5 |
| 8 | stale-local-read | seed 109 | seed 20 | linearizability | 24 → 1 |
| 9 | no-checksum | seed 50 | seed 50 | state machine safety | 21 → 2 |
| 3b | figure8-commit, no leader no-op | seed 926 | seed 1,708 | leader completeness | 21 → 16 |

Default configuration: 8 of 9 planted bugs found by random search; fault plans shrank from a median of 21 faults to 2.5.
