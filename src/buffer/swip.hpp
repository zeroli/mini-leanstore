#pragma once
// Swip：LeanStore 指针混写（pointer swizzling）的核心表示。
//
// 一个 Swip 是 8 字节，存放在父节点的页面里，指向子页面，有两种状态：
//   * 热（HOT，已混写 swizzled）：值就是 BufferFrame* 指针，访问子页无需任何查表；
//   * 冷（COLD，未混写 unswizzled）：最高位为 1，低 63 位是磁盘页号 PID。
// 用户态指针的最高位必然为 0，因此一个比特即可区分两种状态。
//
// 原版 LeanStore 还有“COOL”状态编码在 swip 里；本项目把“冷却中”记录在 BufferFrame 的状态
// 和冷却哈希表里，swip 本身只有热/冷两种，更易理解。
#include "common/types.hpp"

namespace leanstore {

struct BufferFrame;

struct Swip {
  static constexpr u64 COLD_BIT = u64(1) << 63;

  u64 raw = COLD_BIT | INVALID_PID;

  Swip() = default;
  explicit Swip(BufferFrame* bf) { setHot(bf); }
  static Swip fromPid(PID pid) {
    Swip s;
    s.setCold(pid);
    return s;
  }
  static Swip fromRaw(u64 r) {
    Swip s;
    s.raw = r;
    return s;
  }

  bool isHot() const { return (raw & COLD_BIT) == 0; }
  bool isCold() const { return !isHot(); }

  BufferFrame* bf() const { return reinterpret_cast<BufferFrame*>(raw); }
  PID pid() const { return raw & ~COLD_BIT; }

  void setHot(BufferFrame* bf) { raw = reinterpret_cast<u64>(bf); }
  void setCold(PID pid) { raw = pid | COLD_BIT; }

  bool operator==(const Swip& o) const { return raw == o.raw; }
};

static_assert(sizeof(Swip) == 8, "Swip 必须是 8 字节，直接嵌入页面");

}  // namespace leanstore
