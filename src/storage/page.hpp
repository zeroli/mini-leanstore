#pragma once
// Page：磁盘与内存中统一的定长页格式。
//
// 每页前 16 字节是页头：
//   gsn   —— 最后一次修改该页的全局序列号（Global Sequence Number），WAL 恢复时用来判断是否需要重做；
//   dt_id —— 该页属于哪个数据结构（Data Structure，例如某棵 B+ 树），缓冲管理器换出时据此回调；
//   magic —— 用于识别“从未写过的页”（全 0）。
// 其余字节由上层数据结构自由解释。
#include <cstring>

#include "common/types.hpp"

namespace leanstore {

constexpr u32 PAGE_MAGIC = 0x4C53504Bu;  // "LSPK"

struct alignas(512) Page {
  u64 gsn = 0;
  u32 dt_id = 0;
  u32 magic = 0;
  u8 data[PAGE_SIZE - 16];

  void clear() { std::memset(static_cast<void*>(this), 0, sizeof(Page)); }
};

static_assert(sizeof(Page) == PAGE_SIZE, "Page 必须正好一个页大小");

}  // namespace leanstore
