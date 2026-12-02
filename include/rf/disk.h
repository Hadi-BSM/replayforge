// A page-cache disk model.
//
// Writes land in a volatile view immediately (reads see them), but only become
// durable once an fsync issued *after* them completes. A crash throws away
// every non-durable write, optionally keeping a torn prefix of the first one
// and optionally flipping a bit in durable data (media corruption).
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "rf/rng.h"

namespace rf {

class Disk {
 public:
  struct Op {
    enum Kind { Append, Truncate, Overwrite } kind;
    std::string data;
    std::uint64_t size = 0;
  };

  void append(const std::string& file, const std::string& bytes) {
    auto& f = files_[file];
    f.current += bytes;
    f.unsynced.push_back({Op::Append, bytes, 0});
  }
  void truncate(const std::string& file, std::uint64_t size) {
    auto& f = files_[file];
    if (size < f.current.size()) f.current.resize(size);
    f.unsynced.push_back({Op::Truncate, {}, size});
  }
  void overwrite(const std::string& file, const std::string& bytes) {
    auto& f = files_[file];
    f.current = bytes;
    f.unsynced.push_back({Op::Overwrite, bytes, 0});
  }
  // What the process sees (includes non-durable writes, like a page cache).
  const std::string& read(const std::string& file) {
    return files_[file].current;
  }

  // Number of pending ops an fsync issued now would cover.
  std::size_t pending_ops(const std::string& file) { return files_[file].unsynced.size(); }

  // Make the first `n` pending ops of `file` durable (fsync completion).
  void make_durable(const std::string& file, std::size_t n) {
    auto& f = files_[file];
    n = std::min(n, f.unsynced.size());
    for (std::size_t i = 0; i < n; ++i) apply(f.durable, f.unsynced[i]);
    f.unsynced.erase(f.unsynced.begin(), f.unsynced.begin() + static_cast<std::ptrdiff_t>(n));
  }

  // Power loss. Returns a short description of what was lost, for the trace.
  std::string crash(Rng& rng, bool torn, bool corrupt) {
    std::string what;
    for (auto& [name, f] : files_) {
      if (!f.unsynced.empty()) {
        what += name + ":lost " + std::to_string(f.unsynced.size()) + " ops ";
        const Op& first = f.unsynced.front();
        if (torn && first.kind == Op::Append && first.data.size() > 1) {
          // Either only a prefix reached the media, or the file size was
          // updated but the rest of the block is still zeros (as with
          // ext4 data=writeback). Both leave a record that looks plausible
          // to code that does not check a checksum.
          const auto keep = rng.uniform(1, first.data.size() - 1);
          f.durable += first.data.substr(0, keep);
          if (rng.chance(0.5)) {
            f.durable.append(first.data.size() - keep, '\0');
            what += "(torn " + std::to_string(keep) + "B + zero fill) ";
          } else {
            what += "(torn " + std::to_string(keep) + "B) ";
          }
        }
      }
      if (corrupt && !f.durable.empty()) {
        const auto byte = rng.uniform(0, f.durable.size() - 1);
        const auto bit = rng.uniform(0, 7);
        f.durable[byte] = static_cast<char>(f.durable[byte] ^ (1 << bit));
        what += name + ":bitflip@" + std::to_string(byte) + " ";
      }
      f.unsynced.clear();
      f.current = f.durable;
    }
    return what;
  }

 private:
  struct File {
    std::string durable;
    std::string current;
    std::vector<Op> unsynced;
  };
  static void apply(std::string& s, const Op& op) {
    switch (op.kind) {
      case Op::Append: s += op.data; break;
      case Op::Truncate: if (op.size < s.size()) s.resize(op.size); break;
      case Op::Overwrite: s = op.data; break;
    }
  }
  std::map<std::string, File> files_;  // ordered map: deterministic iteration
};

}  // namespace rf
