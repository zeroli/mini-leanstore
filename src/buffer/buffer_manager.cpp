#include "buffer/buffer_manager.hpp"

#include <stdexcept>

namespace leanstore {

BufferManager::BufferManager(PageFile& file, u64 numFrames, PID firstFreePid)
    : file_(file),
      numFrames_(numFrames),
      // 多分配 GUARD_FRAMES 个永不使用的帧：乐观读可能读到撕裂的偏移/长度（最大 64KB），
      // 读取会越过最后一个帧，填充区保证这些“注定被 recheck 丢弃”的读取仍落在合法内存里。
      frames_(new BufferFrame[numFrames + GUARD_FRAMES]),
      nextPid_(firstFreePid) {
  if (numFrames < 4) throw std::invalid_argument("缓冲池至少需要 4 个帧");
  free_.reserve(numFrames);
  for (u64 i = numFrames; i-- > 0;) free_.push_back(&frames_[i]);
}

void BufferManager::registerDataStructure(u32 dtId, BufferManagedDT* dt) {
  std::lock_guard<std::mutex> lk(mutex_);
  if (dts_.size() <= dtId) dts_.resize(dtId + 1, nullptr);
  dts_[dtId] = dt;
}

u64 BufferManager::freeFrames() {
  std::lock_guard<std::mutex> lk(mutex_);
  return free_.size();
}

BufferStats BufferManager::stats() {
  std::lock_guard<std::mutex> lk(mutex_);
  return stats_;
}

BufferFrame& BufferManager::allocatePage(u32 dtId) {
  std::lock_guard<std::mutex> lk(mutex_);
  BufferFrame& bf = allocFrame_locked();
  bf.page.clear();
  bf.page.dt_id = dtId;
  bf.page.magic = PAGE_MAGIC;
  bf.header.pid = nextPid_.fetch_add(1);
  bf.header.dirty = true;
  bf.header.state = FrameState::HOT;
  return bf;
}

void BufferManager::reclaimPage(BufferFrame& bf) {
  std::lock_guard<std::mutex> lk(mutex_);
  bf.header.state = FrameState::FREE;
  bf.header.pid = INVALID_PID;
  bf.header.dirty = false;
  bf.header.latch.unlockExclusive();
  free_.push_back(&bf);
}

BufferFrame& BufferManager::resolveSwip(Guard& parent, Swip& swip) {
  // 快路径：先拷贝 swip 再校验父节点版本，保证读到的值不是撕裂的。
  Swip s = Swip::fromRaw(reinterpret_cast<volatile u64&>(swip.raw));
  parent.recheck();
  if (s.isHot()) return *s.bf();

  // 慢路径分两阶段：
  // 阶段 1（不持有父节点锁）：确保页面在内存中。若不在冷却表里，就分配帧、读盘，
  //   并把它作为 COOL 页登记到冷却表。此时可能触发换出——父节点没有被我们锁住，
  //   所以它的其它子节点也能被正常冷却（否则当父节点的子节点占满缓冲池时会无页可换）。
  PID pid = s.pid();
  {
    std::lock_guard<std::mutex> lk(mutex_);
    // 必须在持有 mutex_ 后重新校验父节点：否则另一个线程可能已经把该页载入并混写（不再在冷却表中），
    // 我们会从磁盘再读一份过期副本放进冷却表——同一 PID 出现两个帧，之后的更新就会丢失。
    // 混写需要父节点排他锁，因此校验通过就说明该页确实不在内存或仍在冷却表中。
    parent.recheck();
    if (coolingTable_.count(pid)) {
      stats_.rescued++;  // 冷却阶段命中：页面还在内存，无需 IO —— 这就是“第二次机会”
    } else {
      BufferFrame& bf = allocFrame_locked();
      file_.readPage(pid, bf.page);
      bf.header.pid = pid;
      bf.header.dirty = false;
      bf.header.state = FrameState::COOL;
      coolingTable_[pid] = coolingFifo_.insert(coolingFifo_.end(), &bf);
      stats_.reads++;
      bf.header.latch.unlockExclusive();
    }
  }
  // 阶段 2：升级父节点为排他锁（版本校验保证 swip 仍是这个 PID），再把页面从冷却表摘下并混写。
  // 顺序固定为“父节点排他锁 -> mutex_”；持有 mutex_ 的换出流程对任何帧都只 try-lock，因此不会死锁。
  parent.toExclusive();
  BufferFrame* bf = nullptr;
  {
    std::lock_guard<std::mutex> lk(mutex_);
    auto it = coolingTable_.find(pid);
    if (it == coolingTable_.end()) throw OLCRestart{};  // 两阶段之间被换出了，重试
    bf = *it->second;
    coolingFifo_.erase(it->second);
    coolingTable_.erase(it);
    bf->header.state = FrameState::HOT;
  }
  swip.setHot(bf);
  parent.toOptimistic();
  return *bf;
}

BufferFrame& BufferManager::loadRoot(PID pid) {
  std::lock_guard<std::mutex> lk(mutex_);
  auto it = coolingTable_.find(pid);
  if (it != coolingTable_.end()) throw std::logic_error("根页不应处于冷却状态");
  BufferFrame& bf = allocFrame_locked();
  file_.readPage(pid, bf.page);
  bf.header.pid = pid;
  bf.header.dirty = false;
  bf.header.state = FrameState::HOT;
  stats_.reads++;
  bf.header.latch.unlockExclusive();
  return bf;
}

// 取一个空闲帧并排他锁住。加锁会推进版本号，使持有该帧旧版本的乐观读者全部失效。
BufferFrame& BufferManager::allocFrame_locked() {
  for (int attempt = 0; attempt < 100000; attempt++) {
    if (free_.empty()) evict_locked();
    if (!free_.empty()) {
      BufferFrame* bf = free_.back();
      free_.pop_back();
      bf->header.latch.lockExclusive();
      return *bf;
    }
    std::this_thread::yield();
  }
  throw std::runtime_error("缓冲池耗尽：没有可换出的页");
}

// 换出：先补充冷却 FIFO（目标约 10% 的帧），再从 FIFO 头部（最老）回收若干帧。
void BufferManager::evict_locked() {
  u64 coolTarget = std::max<u64>(1, numFrames_ / 10);
  u64 batch = std::max<u64>(1, numFrames_ / 32);
  for (u64 tries = 0; coolingFifo_.size() < coolTarget + batch && tries < numFrames_ * 2; tries++) {
    BufferFrame* bf = &frames_[rng_() % numFrames_];
    tryCool_locked(bf);
  }
  for (u64 i = 0; i < batch; i++)
    if (!evictOne_locked()) break;
}

// 尝试把 bf 放入冷却阶段。若 bf 还有热子节点，则转而尝试该子节点（叶子先被冷却）。
bool BufferManager::tryCool_locked(BufferFrame* bf) {
  BufferFrame* cand = bf;
  for (int depth = 0; depth < 64; depth++) {
    if (cand->header.state.load() != FrameState::HOT) return false;
    HybridLatch& latch = cand->header.latch;
    if (!latch.tryLockExclusive()) return false;
    if (cand->header.state.load() != FrameState::HOT || cand->page.dt_id >= dts_.size() ||
        dts_[cand->page.dt_id] == nullptr) {
      latch.unlockExclusive();
      return false;
    }
    BufferManagedDT* dt = dts_[cand->page.dt_id];
    BufferFrame* hotChild = nullptr;
    dt->iterateChildSwips(cand->page, [&](Swip& s) {
      if (!hotChild && s.isHot()) hotChild = s.bf();
    });
    if (hotChild) {
      latch.unlockExclusive();
      cand = hotChild;
      continue;
    }
    ParentSwipHandler ph;
    try {
      ph = dt->findParent(*cand);
    } catch (OLCRestart&) {
      latch.unlockExclusive();
      return false;
    }
    if (!ph.parent) {  // 根页常驻内存
      latch.unlockExclusive();
      return false;
    }
    // 只有父节点版本号与 findParent 时一致，ph.swip 指向的位置才可信。
    if (!ph.parent->header.latch.tryLockExclusiveAt(ph.parentVersion)) {
      latch.unlockExclusive();
      return false;
    }
    if (!(ph.swip->isHot() && ph.swip->bf() == cand)) {
      ph.parent->header.latch.unlockExclusive();
      latch.unlockExclusive();
      return false;
    }
    ph.swip->setCold(cand->header.pid);  // 反混写
    ph.parent->header.latch.unlockExclusive();
    cand->header.state = FrameState::COOL;
    coolingTable_[cand->header.pid] = coolingFifo_.insert(coolingFifo_.end(), cand);
    stats_.cooled++;
    latch.unlockExclusive();
    return true;
  }
  return false;
}

bool BufferManager::evictOne_locked() {
  for (size_t n = coolingFifo_.size(); n > 0; n--) {
    BufferFrame* bf = coolingFifo_.front();
    if (!bf->header.latch.tryLockExclusive()) {
      coolingFifo_.splice(coolingFifo_.end(), coolingFifo_, coolingFifo_.begin());
      continue;
    }
    if (bf->isDirty()) writeFrame(*bf);
    coolingTable_.erase(bf->header.pid);
    coolingFifo_.pop_front();
    bf->header.state = FrameState::FREE;
    bf->header.pid = INVALID_PID;
    bf->header.latch.unlockExclusive();
    free_.push_back(bf);
    stats_.evicted++;
    return true;
  }
  return false;
}

// 写回一个帧：在副本上把热 swip 反混写为 PID（磁盘上绝不能出现内存指针）。
void BufferManager::writeFrame(BufferFrame& bf) {
  Page copy = bf.page;
  if (copy.dt_id < dts_.size() && dts_[copy.dt_id]) {
    dts_[copy.dt_id]->iterateChildSwips(copy, [](Swip& s) {
      if (s.isHot()) s.setCold(s.bf()->header.pid);
    });
  }
  if (beforeWrite_) beforeWrite_(copy.gsn);
  file_.writePage(bf.header.pid, copy);
  bf.header.dirty = false;
  stats_.writes++;
}

void BufferManager::writeBackAll() {
  std::lock_guard<std::mutex> lk(mutex_);
  for (u64 i = 0; i < numFrames_; i++) {
    BufferFrame& bf = frames_[i];
    if (bf.header.state.load() == FrameState::FREE || !bf.isDirty()) continue;
    bf.header.latch.lockExclusive();
    writeFrame(bf);
    bf.header.latch.unlockExclusive();
  }
  file_.sync();
}

}  // namespace leanstore
