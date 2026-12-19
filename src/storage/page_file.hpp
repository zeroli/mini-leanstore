#pragma once
// PageFile：把一个普通文件看作 Page 数组，提供按 PID 的随机读写。
//
// LeanStore 原版直接对块设备/文件使用 O_DIRECT + pread/pwrite（或 io_uring/libaio）。
// 这里为了跨平台使用 std::fstream，并用一把互斥锁保护文件指针，足以满足学习用途。
#include <fstream>
#include <mutex>
#include <string>

#include "storage/page.hpp"

namespace leanstore {

class PageFile {
 public:
  // truncate=true 时清空已有文件（新建数据库）；否则保留原有内容（重新打开/恢复）。
  PageFile(const std::string& path, bool truncate);
  ~PageFile();
  PageFile(const PageFile&) = delete;
  PageFile& operator=(const PageFile&) = delete;

  // 读取 pid 号页。若该页超出文件末尾（从未写过），返回全 0 页。
  void readPage(PID pid, Page& out);
  void writePage(PID pid, const Page& in);
  // 把用户态缓冲刷到操作系统（学习项目不调用 fsync，进程级“崩溃”测试足够）。
  void sync();
  // 当前文件包含多少个完整页。
  u64 numPages();

  u64 readCount() const { return reads_; }
  u64 writeCount() const { return writes_; }

 private:
  std::string path_;
  std::fstream file_;
  std::mutex mutex_;
  u64 reads_ = 0;
  u64 writes_ = 0;
};

}  // namespace leanstore
