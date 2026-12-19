#pragma once
// BufferManager：LeanStore 的缓冲管理器。
//
// 与传统缓冲池最大的区别：没有“PID -> 帧”的全局页表。热页只能经由父节点中的指针（swip）到达；
// 只有“冷却中”的页才登记在一个小哈希表（coolingTable_）里，以便被无 IO 地救回。
//
// 主要流程：
//   resolveSwip   —— 解析子 swip：热则直接返回；冷则从冷却表救回或从磁盘加载，然后混写父 swip；
//   allocatePage  —— 分配新页（新 PID），空闲帧不足时触发换出；
//   evict（内部） —— 冷却阶段：随机挑热页反混写放入冷却 FIFO；再从 FIFO 头部写回并回收帧。
//
// 换出需要修改父节点，因此缓冲管理器通过 BufferManagedDT 接口回调数据结构：
//   iterateChildSwips —— 遍历一个页中的子 swip（只换出“没有热子节点”的页，并在写回前反混写副本）；
//   findParent        —— 找到指向某页的父 swip。
#include <atomic>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <random>
#include <unordered_map>
#include <vector>

#include "buffer/buffer_frame.hpp"
#include "storage/page_file.hpp"

namespace leanstore {

struct ParentSwipHandler {
  BufferFrame* parent = nullptr;  // nullptr 表示没有父节点（根，不可换出）
  Swip* swip = nullptr;           // 父节点中指向子页的 swip
  u64 parentVersion = 0;          // 找父节点时乐观读到的父节点版本号
};

class BufferManagedDT {
 public:
  virtual ~BufferManagedDT() = default;
  // page 可能是缓冲帧内的页面，也可能是写回前的副本。
  virtual void iterateChildSwips(Page& page, const std::function<void(Swip&)>& fn) = 0;
  // 调用时 bf 已被调用者排他锁住；实现不得再对 bf 加锁。可抛出 OLCRestart。
  virtual ParentSwipHandler findParent(BufferFrame& bf) = 0;
};

struct BufferStats {
  u64 reads = 0;     // 从磁盘读入的页数
  u64 writes = 0;    // 写回磁盘的页数
  u64 cooled = 0;    // 进入冷却阶段的次数
  u64 rescued = 0;   // 在冷却阶段被救回的次数（避免了一次 IO）
  u64 evicted = 0;   // 真正被换出的次数
};

class BufferManager {
 public:
  BufferManager(PageFile& file, u64 numFrames, PID firstFreePid = 1);

  void registerDataStructure(u32 dtId, BufferManagedDT* dt);

  // 分配一个新页：返回的帧已被排他锁住、状态 HOT、标记为脏。调用者负责解锁。
  BufferFrame& allocatePage(u32 dtId);
  // 归还一个刚由 allocatePage 分配、尚未链接进数据结构的帧（调用者仍持有其排他锁）。
  // 其 PID 不再复用（磁盘上留下一个空洞，学习项目可以接受）。
  void reclaimPage(BufferFrame& bf);

  // 解析 parent 守护的页面中的 swip。parent 必须处于乐观或排他状态；
  // 若需要混写，会临时把 parent 升级为排他锁（结束后恢复为乐观），失败抛 OLCRestart。
  BufferFrame& resolveSwip(Guard& parent, Swip& swip);

  // 加载一个没有父节点的页（例如 B+ 树根），返回 HOT 且未加锁的帧。
  BufferFrame& loadRoot(PID pid);

  // 把所有脏页写回磁盘。仅在没有并发操作时调用（检查点/关闭）。
  void writeBackAll();

  // 写回脏页前的回调（WAL 规则：先刷日志到页 GSN，再写数据页），步骤 8 使用。
  void setBeforeWriteHook(std::function<void(u64 gsn)> hook) { beforeWrite_ = std::move(hook); }

  PID nextPid() const { return nextPid_.load(); }
  void setNextPid(PID p) { nextPid_.store(p); }
  u64 numFrames() const { return numFrames_; }
  u64 freeFrames();
  BufferStats stats();

 private:
  static constexpr u64 GUARD_FRAMES = 17;
  BufferFrame& allocFrame_locked();
  void evict_locked();
  bool tryCool_locked(BufferFrame* bf);
  bool evictOne_locked();
  void writeFrame(BufferFrame& bf);

  PageFile& file_;
  u64 numFrames_;
  std::unique_ptr<BufferFrame[]> frames_;
  std::mutex mutex_;  // 保护空闲链表、冷却 FIFO/哈希表与 IO
  std::vector<BufferFrame*> free_;
  std::list<BufferFrame*> coolingFifo_;
  std::unordered_map<PID, std::list<BufferFrame*>::iterator> coolingTable_;
  std::vector<BufferManagedDT*> dts_;
  std::atomic<PID> nextPid_;
  std::mt19937_64 rng_{42};
  BufferStats stats_;
  std::function<void(u64)> beforeWrite_;
};

}  // namespace leanstore
