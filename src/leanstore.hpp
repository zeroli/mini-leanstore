#pragma once
// LeanStore：对外的门面，把 PageFile、BufferManager、WalManager 与多棵 BTree 组装在一起。
//
// 文件：<path>.db 数据文件（pid 0 为元数据页），<path>.wal 预写日志。
//
// 打开流程（恢复）：
//   1. 读取元数据页；
//   2. 重放 WAL 中的完整批次：日志 GSN > 磁盘页 GSN 时用日志中的后像覆盖磁盘页；
//   3. 重新读取元数据页（它也可能被重做），确定各树的根、下一个 PID、GSN 起点；
//   4. 检查点：同步数据文件、清空 WAL。
// 关闭流程：写回全部脏页 + 元数据页，清空 WAL（干净关闭后无需恢复）。
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "btree/btree.hpp"
#include "buffer/buffer_manager.hpp"
#include "storage/page_file.hpp"
#include "wal/wal_manager.hpp"

namespace leanstore {

constexpr u32 MAX_TREES = 64;

struct StoreOptions {
  u64 bufferFrames = 1024;  // 缓冲池大小（页数）
  bool createNew = false;   // true：清空已有文件，新建数据库
};

class LeanStore {
 public:
  LeanStore(const std::string& path, StoreOptions opts);
  ~LeanStore();
  LeanStore(const LeanStore&) = delete;
  LeanStore& operator=(const LeanStore&) = delete;

  // 获取（不存在则创建）编号为 id 的 B+ 树。
  BTree& tree(u32 id);
  bool hasTree(u32 id);

  // 检查点：写回所有脏页与元数据页并清空 WAL。调用期间不能有并发操作。
  void checkpoint();
  // 模拟进程崩溃：之后析构时不做检查点，内存中的脏页全部丢失（WAL 已经刷到 OS）。
  void simulateCrash() { crashed_ = true; }

  BufferManager& bufferManager() { return *bm_; }
  WalManager& wal() { return *wal_; }
  const ReplayStats& recoveryStats() const { return recovery_; }

 private:
  struct Meta {
    u64 magic;
    u64 nextPid;
    u64 gsn;
    PID roots[MAX_TREES];
  };
  Meta& meta() { return *reinterpret_cast<Meta*>(metaPage_.data); }
  void recover();
  // 调用者持有 metaMutex_：更新 meta 并把后像追加到 batch。
  void appendMeta_locked(std::vector<WalRecord>& batch);

  std::string dbPath_, walPath_;
  std::unique_ptr<PageFile> file_;
  std::unique_ptr<WalManager> wal_;
  std::unique_ptr<BufferManager> bm_;
  std::vector<std::unique_ptr<BTree>> trees_;
  std::mutex metaMutex_;
  Page metaPage_;
  ReplayStats recovery_;
  bool crashed_ = false;
};

}  // namespace leanstore
