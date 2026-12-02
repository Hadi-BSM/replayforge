#pragma once
#include <cstdint>
#include <memory>
#include <string>

namespace rf {

using Time = std::int64_t;  // virtual time in microseconds
inline constexpr Time kUs = 1;
inline constexpr Time kMs = 1000;
inline constexpr Time kSec = 1000 * kMs;

using NodeId = std::uint32_t;
using TimerId = std::uint64_t;
using FsyncToken = std::uint64_t;
inline constexpr NodeId kNoNode = 0xFFFFFFFFu;

struct Message;
using MsgPtr = std::shared_ptr<const Message>;

enum class EvKind : std::uint8_t { Start, Deliver, Timer, FsyncDone, Fault, Note };

inline const char* to_string(EvKind k) {
  switch (k) {
    case EvKind::Start: return "start";
    case EvKind::Deliver: return "deliver";
    case EvKind::Timer: return "timer";
    case EvKind::FsyncDone: return "fsync";
    case EvKind::Fault: return "fault";
    case EvKind::Note: return "note";
  }
  return "?";
}

// One scheduled thing. Ordered by (at, seq): ties are broken by the strategy,
// and by sequence number when the strategy is FIFO, never by heap internals.
struct Event {
  Time at = 0;
  std::uint64_t seq = 0;
  EvKind kind = EvKind::Start;
  NodeId node = kNoNode;     // where it happens
  NodeId from = kNoNode;     // sender, for deliveries
  std::uint64_t epoch = 0;   // target node's epoch when scheduled
  std::uint64_t id = 0;      // timer id / fsync token / fault index
  Time sent = 0;             // send time, for deliveries
  MsgPtr msg;
};

}  // namespace rf
