# Design notes

One section per milestone of the original spec, with the decisions made and where the build differs from the plan.

## M1 Deterministic runtime

- **Callbacks, not coroutines.** The spec planned C++20 coroutines and named a callback runtime as the fallback if they cost too much. Raft is naturally a set of handlers (message, timer, fsync completed), so the actor-style `Process` interface was simpler and removed a class of lifetime bugs around suspended frames on crash. Each handler runs to completion, so every scheduling point is still explicit.
- **Event order is `(virtual time, sequence number)`.** Ties are never decided by heap internals. When several events share a time, the active `Strategy` picks one.
- **Whole-millisecond delays.** Network delays and timers are rounded to 1 ms. That makes same-time ties common, which is where ordering bugs live and what gives the strategies something to choose.
- **Own RNG and distributions.** `std::uniform_int_distribution` is allowed to differ between libstdc++, libc++ and MSVC. xoshiro256\*\* plus rejection sampling is fully specified. A golden-hash test pins exact traces for three seeds.
- **One RNG stream per node, plus separate streams for the network, disk, fault plan and strategy.** Changing what one node does does not shift anyone else's random choices, which is what makes minimisation stable: removing a fault does not reshuffle every later message delay.
- **Restart runs recovery synchronously.** Found the hard way: a restarted process could receive a message before its recovery ran.
- **Enforced, not documented:** `scripts/check_determinism.sh` fails the build if the simulator or Raft code mentions wall clocks, threads, `rand`, `getenv`, unordered containers or `<random>` distributions.

## M2 Raft key-value store

- Raft as in the paper: elections, log replication, commit only current-term entries by counting, a no-op on election.
- `currentTerm` and `votedFor` live in a `meta` file, log entries in an append-only `log` file. Every record carries a CRC32C.
- **Nothing is acknowledged before it is durable.** Votes, AppendEntries successes and the leader's own count of its log wait for fsync completion. Deferred actions run in registration order, so replies are never reordered.
- Reads go through the log (linearizable without leases). Client sessions `(client, seq)` make retries exactly-once.
- No snapshots or membership changes.

## M3 Faults

- A fault plan is a sorted list of plain records, generated from the seed and serialisable as text. Faults are data so that the minimiser can delete them.
- Disk: page-cache model. A crash drops non-durable writes; the first one may be torn: either only a prefix reached the media, or the size was updated and the rest is zeros (as with ext4 `data=writeback`). The zero-fill case is what makes the "no checksum" bug observable.
- **Media corruption is off by default.** Bit flips in already-synced data break Raft's storage assumption. With it on, about 2.4% of correct-build runs lose committed data, matching Alagappan et al. (FAST '18). It is kept as `--corruption` to show that result.
- The last 3 s of every run are a quiet period: all faults heal and crashed nodes restart, so liveness can be checked.

## M4 Invariants and replay

- The checker is omniscient: nodes report leadership, commits and applies to a cluster-wide `Observer` that survives crashes. Election safety, leader completeness and state machine safety are checked after every event, so a violation is reported at the event that caused it.
- Linearizability: Wing & Gong search with memoisation on (linearized set, register value), one register per key. Timed-out writes may take effect at any time after invocation or never; timed-out reads are dropped. Searches that exceed a budget are reported as unknown, never as a pass or fail.
- Bounded liveness: at least one client operation must complete in the quiet period. It is reported separately from safety.
- Replay is re-execution: a repro file stores only the seed, configuration and fault plan, plus the expected trace hash and violation index to detect divergence.

## M5 Exploration and minimisation

- Seeds run in parallel threads. Each run owns its whole world, so parallelism cannot affect determinism. The reported first failure is always the lowest failing seed.
- PCT: random node priorities, d − 1 random priority-change points, applied to choices among same-time events. This is an adaptation of the published algorithm; the benchmark measures it against random.
- Minimisation: ddmin over fault events, then fewer client operations and clients, then a final pass that removes single faults until none can go. A test checks that results are 1-minimal.

## M6 Benchmark and viewer

- Planted bugs are runtime flags, so one build runs every row of the benchmark with the same seed list.
- The viewer is one static HTML file with no build step: it draws only the visible time window, so long traces stay responsive. It uses vanilla JavaScript instead of the React and TypeScript in the spec, because it has no dependencies and works from GitHub Pages as is.

## Future work

- Protocol-aware recovery (CTRL from the FAST '18 paper), so the store survives single-node corruption.
- Dynamic partial-order reduction to skip equivalent orderings.
- Snapshots and membership changes, which is where many real Raft bugs live.
