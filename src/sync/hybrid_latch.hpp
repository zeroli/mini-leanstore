#pragma once
// HybridLatch：LeanStore 的混合锁，同时支持三种模式：
//   * 乐观（Optimistic）：读者只读取版本号，不写共享内存；读完后再校验版本号未变。
//   * 共享（Shared）：传统读锁，持有期间禁止写者进入（用于需要稳定读取的场景）。
//   * 排他（Exclusive）：写锁，加锁时版本号变为奇数，解锁时再 +1 变回偶数。
// 因此版本号“偶数=未被写锁定”，并且每次写操作结束后版本号一定改变，乐观读者据此发现冲突。
//
// 本实现全部基于原子变量（没有 std::mutex），因此 try 系列操作对“自己已持有的锁”也是安全的
// —— 这一点在缓冲管理器换出页面时很重要（见步骤 4）。
#include <atomic>
#include <thread>

#include "common/types.hpp"

namespace leanstore {

class HybridLatch {
 public:
  u64 version() const { return version_.load(std::memory_order_acquire); }
  static bool isLocked(u64 v) { return (v & 1) != 0; }

  void lockExclusive() {
    for (;;) {
      u64 v = version();
      if (!isLocked(v) && version_.compare_exchange_weak(v, v + 1)) break;
      std::this_thread::yield();
    }
    waitReaders();
  }

  // 仅当当前版本号恰好等于 expected 时才上排他锁 —— 乐观锁“升级”为排他锁就是用它实现的：
  // 若版本号已变，说明之前乐观读到的内容可能已失效。
  bool tryLockExclusiveAt(u64 expected) {
    if (isLocked(expected)) return false;
    if (!version_.compare_exchange_strong(expected, expected + 1)) return false;
    if (readers_.load() != 0) {
      // 有共享读者：回滚。版本号恢复原值，期间没有发生任何修改，乐观读者不受影响。
      version_.store(expected, std::memory_order_release);
      return false;
    }
    return true;
  }

  bool tryLockExclusive() { return tryLockExclusiveAt(version()); }

  void unlockExclusive() { version_.fetch_add(1, std::memory_order_release); }

  void lockShared() {
    for (;;) {
      if (!isLocked(version())) {
        readers_.fetch_add(1);
        if (!isLocked(version())) return;
        readers_.fetch_sub(1);
      }
      std::this_thread::yield();
    }
  }

  void unlockShared() { readers_.fetch_sub(1, std::memory_order_release); }

 private:
  void waitReaders() {
    while (readers_.load() != 0) std::this_thread::yield();
  }

  std::atomic<u64> version_{0};
  std::atomic<u32> readers_{0};
};

enum class GuardState { UNLOCKED, OPTIMISTIC, SHARED, EXCLUSIVE };

// Guard：RAII 风格的锁守卫，记录持有的模式与乐观读到的版本号。
// 乐观模式下读取共享数据后必须调用 recheck()，校验失败抛出 OLCRestart。
class Guard {
 public:
  Guard() = default;
  ~Guard() { unlock(); }
  Guard(const Guard&) = delete;
  Guard& operator=(const Guard&) = delete;
  Guard(Guard&& o) noexcept { take(o); }
  Guard& operator=(Guard&& o) noexcept {
    if (this != &o) {
      unlock();
      take(o);
    }
    return *this;
  }

  // 乐观加锁：若此刻被写锁持有则直接抛出 OLCRestart（不自旋），由最外层重试循环负责等待。
  // 不阻塞可以避免“持有 A 等 B、持有 B 等 A”的死锁。
  static Guard optimistic(HybridLatch& l) {
    Guard g;
    g.latch_ = &l;
    g.version_ = l.version();
    if (HybridLatch::isLocked(g.version_)) throw OLCRestart{};
    g.state_ = GuardState::OPTIMISTIC;
    return g;
  }
  static Guard shared(HybridLatch& l) {
    Guard g;
    g.latch_ = &l;
    l.lockShared();
    g.version_ = l.version();
    g.state_ = GuardState::SHARED;
    return g;
  }
  static Guard exclusive(HybridLatch& l) {
    Guard g;
    g.latch_ = &l;
    l.lockExclusive();
    g.version_ = l.version();
    g.state_ = GuardState::EXCLUSIVE;
    return g;
  }
  // 接管一个已经被当前线程排他锁住的锁（例如 BufferManager::allocatePage 返回的帧）。
  static Guard adoptExclusive(HybridLatch& l) {
    Guard g;
    g.latch_ = &l;
    g.version_ = l.version();
    g.state_ = GuardState::EXCLUSIVE;
    return g;
  }

  // 乐观模式：校验版本号；共享/排他模式下数据必然稳定，直接返回。
  void recheck() const {
    if (state_ == GuardState::OPTIMISTIC && latch_->version() != version_) throw OLCRestart{};
  }

  // 乐观 -> 排他。版本号已变则抛出 OLCRestart。
  void toExclusive() {
    if (state_ == GuardState::EXCLUSIVE) return;
    if (state_ != GuardState::OPTIMISTIC) throw OLCRestart{};
    if (!latch_->tryLockExclusiveAt(version_)) throw OLCRestart{};
    version_ += 1;
    state_ = GuardState::EXCLUSIVE;
  }

  // 排他/共享 -> 乐观。排他解锁后版本号 +1，守卫记录新版本号，之后仍可继续乐观读取。
  void toOptimistic() {
    if (state_ == GuardState::EXCLUSIVE) {
      latch_->unlockExclusive();
      version_ += 1;
    } else if (state_ == GuardState::SHARED) {
      latch_->unlockShared();
    } else {
      return;
    }
    state_ = GuardState::OPTIMISTIC;
  }

  void unlock() {
    if (state_ == GuardState::EXCLUSIVE) latch_->unlockExclusive();
    if (state_ == GuardState::SHARED) latch_->unlockShared();
    state_ = GuardState::UNLOCKED;
  }

  GuardState state() const { return state_; }
  u64 version() const { return version_; }
  HybridLatch* latch() const { return latch_; }

 private:
  void take(Guard& o) {
    latch_ = o.latch_;
    version_ = o.version_;
    state_ = o.state_;
    o.state_ = GuardState::UNLOCKED;
  }

  HybridLatch* latch_ = nullptr;
  u64 version_ = 0;
  GuardState state_ = GuardState::UNLOCKED;
};

}  // namespace leanstore
