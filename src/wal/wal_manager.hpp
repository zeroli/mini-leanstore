#pragma once
// WalManager：预写日志（Write-Ahead Log）。
//
// 日志单位是“批次”（batch）：一次 B+ 树操作修改的所有页面的后像（after image）作为一个原子单元写入。
//   batch := Header{magic, count, gsn} + count × {pid, Page} + Trailer{magic, count}
// 恢复时只重放带完整 Trailer 的批次——崩溃时写了一半的批次被丢弃，从而一次页分裂（3 个页面 + 元数据页）
// 要么全部重做、要么全部不做。
//
// WAL 规则（与 LeanStore 一致）：
//   1. 修改页面时在持有排他锁期间写日志（日志顺序 = 该页的修改顺序）；
//   2. 写回脏页之前，日志必须先落盘到该页的 GSN（BufferManager 的 beforeWrite 钩子）。
// 重做时比较 GSN：只有日志记录的 GSN > 磁盘页的 GSN 才覆盖，因而重放是幂等的。
//
// 原版 LeanStore 每个工作线程有自己的日志缓冲，记录的是增量（delta）而非整页，用 GSN 而非全局 LSN 排序；
// 本项目为了易懂，使用单一日志文件 + 整页后像。
#include <atomic>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "storage/page.hpp"

namespace leanstore {

struct WalRecord {
  PID pid;
  Page image;
};

struct ReplayStats {
  u64 batches = 0;
  u64 records = 0;
  u64 applied = 0;  // 真正覆盖了磁盘页的记录数
  u64 maxGsn = 0;
  PID maxPid = 0;
};

class WalManager {
 public:
  WalManager(const std::string& path, bool truncate);

  // 分配一个新的 GSN（单调递增）。
  u64 nextGsn() { return gsn_.fetch_add(1) + 1; }
  u64 currentGsn() const { return gsn_.load(); }
  void setGsn(u64 g) { gsn_.store(g); }

  // 原子地追加一个批次并刷到操作系统。
  void commit(const std::vector<WalRecord>& batch);
  // 保证 gsn 之前的日志已持久化（本实现每次 commit 都已 flush，这里只是体现 WAL 规则的接口）。
  void flushUntil(u64 gsn);
  // 检查点之后清空日志。
  void truncate();

  u64 bytesWritten() const { return bytes_; }

  // 读取日志文件中的所有完整批次，对每条记录调用 fn。
  static ReplayStats replay(const std::string& path, const std::function<bool(const WalRecord&)>& fn);

 private:
  std::string path_;
  std::ofstream out_;
  std::mutex mutex_;
  std::atomic<u64> gsn_{0};
  u64 bytes_ = 0;
};

}  // namespace leanstore
