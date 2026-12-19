#include "wal/wal_manager.hpp"

#include <algorithm>
#include <memory>
#include <stdexcept>

namespace leanstore {

namespace {
constexpr u32 BATCH_MAGIC = 0x424C4157u;    // "WALB"
constexpr u32 TRAILER_MAGIC = 0x444E4557u;  // "WEND"

struct BatchHeader {
  u32 magic;
  u32 count;
  u64 gsn;
};
struct Trailer {
  u32 magic;
  u32 count;
};
}  // namespace

WalManager::WalManager(const std::string& path, bool truncate) : path_(path) {
  out_.open(path_, std::ios::binary | (truncate ? std::ios::trunc : std::ios::app));
  if (!out_.is_open()) throw std::runtime_error("无法打开 WAL: " + path_);
}

void WalManager::commit(const std::vector<WalRecord>& batch) {
  if (batch.empty()) return;
  u64 maxGsn = 0;
  for (auto& r : batch) maxGsn = std::max(maxGsn, r.image.gsn);
  BatchHeader h{BATCH_MAGIC, static_cast<u32>(batch.size()), maxGsn};
  Trailer t{TRAILER_MAGIC, static_cast<u32>(batch.size())};
  std::lock_guard<std::mutex> lk(mutex_);
  out_.write(reinterpret_cast<const char*>(&h), sizeof(h));
  for (auto& r : batch) {
    out_.write(reinterpret_cast<const char*>(&r.pid), sizeof(r.pid));
    out_.write(reinterpret_cast<const char*>(&r.image), sizeof(Page));
  }
  out_.write(reinterpret_cast<const char*>(&t), sizeof(t));
  out_.flush();
  if (!out_) throw std::runtime_error("写 WAL 失败");
  bytes_ += sizeof(h) + batch.size() * (sizeof(PID) + sizeof(Page)) + sizeof(t);
}

void WalManager::flushUntil(u64 /*gsn*/) {
  std::lock_guard<std::mutex> lk(mutex_);
  out_.flush();
}

void WalManager::truncate() {
  std::lock_guard<std::mutex> lk(mutex_);
  out_.close();
  out_.open(path_, std::ios::binary | std::ios::trunc);
}

ReplayStats WalManager::replay(const std::string& path, const std::function<bool(const WalRecord&)>& fn) {
  ReplayStats st;
  std::ifstream in(path, std::ios::binary);
  if (!in.is_open()) return st;
  std::vector<std::unique_ptr<WalRecord>> batch;
  for (;;) {
    BatchHeader h;
    if (!in.read(reinterpret_cast<char*>(&h), sizeof(h)) || h.magic != BATCH_MAGIC) break;
    batch.clear();
    bool ok = true;
    for (u32 i = 0; i < h.count && ok; i++) {
      auto r = std::make_unique<WalRecord>();
      ok = in.read(reinterpret_cast<char*>(&r->pid), sizeof(PID)) &&
           in.read(reinterpret_cast<char*>(&r->image), sizeof(Page));
      if (ok) batch.push_back(std::move(r));
    }
    Trailer t;
    if (!ok || !in.read(reinterpret_cast<char*>(&t), sizeof(t)) || t.magic != TRAILER_MAGIC || t.count != h.count)
      break;  // 不完整的尾部批次：崩溃时写了一半，丢弃
    st.batches++;
    for (auto& r : batch) {
      st.records++;
      st.maxGsn = std::max(st.maxGsn, r->image.gsn);
      st.maxPid = std::max(st.maxPid, r->pid);
      if (fn(*r)) st.applied++;
    }
  }
  return st;
}

}  // namespace leanstore
