#include "storage/page_file.hpp"

#include <stdexcept>

namespace leanstore {

PageFile::PageFile(const std::string& path, bool truncate) : path_(path) {
  auto mode = std::ios::in | std::ios::out | std::ios::binary;
  if (truncate) mode |= std::ios::trunc;
  file_.open(path_, mode);
  if (!file_.is_open()) {
    // 文件不存在时 in|out 模式会失败，先创建再打开。
    std::ofstream create(path_, std::ios::binary);
    create.close();
    file_.open(path_, std::ios::in | std::ios::out | std::ios::binary);
  }
  if (!file_.is_open()) throw std::runtime_error("无法打开数据文件: " + path_);
}

PageFile::~PageFile() {
  if (file_.is_open()) file_.flush();
}

u64 PageFile::numPages() {
  std::lock_guard<std::mutex> lk(mutex_);
  file_.clear();
  file_.seekg(0, std::ios::end);
  return static_cast<u64>(file_.tellg()) / PAGE_SIZE;
}

void PageFile::readPage(PID pid, Page& out) {
  std::lock_guard<std::mutex> lk(mutex_);
  reads_++;
  file_.clear();
  file_.seekg(0, std::ios::end);
  u64 size = static_cast<u64>(file_.tellg());
  if ((pid + 1) * PAGE_SIZE > size) {
    out.clear();
    return;
  }
  file_.seekg(static_cast<std::streamoff>(pid * PAGE_SIZE));
  file_.read(reinterpret_cast<char*>(&out), PAGE_SIZE);
  if (!file_) throw std::runtime_error("读页失败");
}

void PageFile::writePage(PID pid, const Page& in) {
  std::lock_guard<std::mutex> lk(mutex_);
  writes_++;
  file_.clear();
  file_.seekp(static_cast<std::streamoff>(pid * PAGE_SIZE));
  file_.write(reinterpret_cast<const char*>(&in), PAGE_SIZE);
  if (!file_) throw std::runtime_error("写页失败");
}

void PageFile::sync() {
  std::lock_guard<std::mutex> lk(mutex_);
  file_.flush();
}

}  // namespace leanstore
