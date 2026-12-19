#pragma once
// BTree：基于乐观锁耦合（OLC）的 B+ 树，页面由 BufferManager 管理。
//
// 并发协议（与 LeanStore 一致）：
//   * 下降时对每个节点只取乐观锁；拿到子节点乐观锁后校验父节点版本（锁耦合），任何校验失败都抛出
//     OLCRestart，由最外层循环从根重试。
//   * 修改叶子时只把叶子升级为排他锁；空间不足时释放所有锁，单独执行一次“分裂”操作
//     （重新下降，把父节点与目标节点都升级为排他锁后分裂），然后重试插入。
//   * 根节点由 metaLatch_ 保护的 root_ swip 指向，根常驻内存（findParent 返回空即不可换出）。
//
// 作为 BufferManagedDT，B+ 树向缓冲管理器提供 iterateChildSwips 与 findParent（按 upperFence 查找）。
#include <functional>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

#include "btree/btree_node.hpp"
#include "buffer/buffer_manager.hpp"
#include "wal/wal_manager.hpp"

namespace leanstore {

class BTree : public BufferManagedDT {
 public:
  // 新建一棵空树（根为空叶子）。
  BTree(BufferManager& bm, u32 dtId);
  // 打开已存在的树。
  BTree(BufferManager& bm, u32 dtId, PID rootPid);

  bool lookup(std::string_view key, std::string& valueOut);
  // 插入或覆盖（upsert）。
  void insert(std::string_view key, std::string_view value);
  // 删除键，返回是否存在。不做节点合并（见文档）。
  bool remove(std::string_view key);
  // 从 start 开始（含）按升序扫描，回调返回 false 时停止。
  // 每个叶子在乐观锁下整体拷贝出来，校验通过后才调用回调，因此回调里可以做任意操作（包括写本树）。
  void scanAsc(std::string_view start,
               const std::function<bool(std::string_view key, std::string_view value)>& fn);

  PID rootPid();
  u32 height();
  u32 dtId() const { return dtId_; }

  // 根变化时的回调：把更新后的元数据页追加到同一个 WAL 批次中。
  using RootHook = std::function<void(u32 dtId, PID newRoot, std::vector<WalRecord>& batch)>;
  // 启用 WAL。未调用时（单元测试）B+ 树只在内存中标脏，不写日志。
  void enableWal(WalManager* wal, RootHook hook) {
    wal_ = wal;
    rootHook_ = std::move(hook);
  }
  // 把（新建树的）根页后像追加到 batch，用于记录树的创建。
  void appendRootImage(std::vector<WalRecord>& batch);

  void iterateChildSwips(Page& page, const std::function<void(Swip&)>& fn) override;
  ParentSwipHandler findParent(BufferFrame& bf) override;

 protected:
  // 新分配页面的 RAII 持有者：commit() 后解锁并保留；否则（例如因 OLCRestart 提前退出）归还缓冲池。
  struct NewPage {
    BufferManager& bm;
    BufferFrame* bf;
    NewPage(BufferManager& m, BufferFrame* f) : bm(m), bf(f) {}
    NewPage(BufferManager& m, BufferFrame& f) : bm(m), bf(&f) {}
    NewPage(const NewPage&) = delete;
    ~NewPage() {
      if (bf) bm.reclaimPage(*bf);
    }
    void commit() {
      if (bf) bf->header.latch.unlockExclusive();
      bf = nullptr;
    }
  };

  static BTreeNode* node(BufferFrame* bf) { return BTreeNode::fromPage(bf->page); }

  // 从根下降到包含 key 的叶子（或在 stopAt 处停止）。
  // strict=true 时寻找“第一个 > key 的键”所在叶子（范围扫描跳到下一个叶子时使用）。
  // 返回后：g 守护当前节点 bf，pg 守护其父节点（若当前是根，pg 守护 metaLatch_，parentBf 为空）。
  void descend(std::string_view key, bool strict, Guard& pg, Guard& g, BufferFrame*& bf,
               BufferFrame*& parentBf, BufferFrame* stopAt = nullptr);

  // 分裂 target（若它仍在 key 的路径上）。可能递归分裂父节点。
  void trySplit(BufferFrame* target, std::string_view key);

  // 修改页面后、释放排他锁前调用：推进 GSN、标记脏，并把这些页面的后像作为一个原子批次写入 WAL。
  // rootChanged 时通过 rootHook_ 把元数据页也放进同一批次。
  void logChanges(std::initializer_list<BufferFrame*> frames, bool rootChanged);

  BufferManager& bm_;
  u32 dtId_;
  HybridLatch metaLatch_;
  Swip root_;
  WalManager* wal_ = nullptr;
  RootHook rootHook_;
};

}  // namespace leanstore
