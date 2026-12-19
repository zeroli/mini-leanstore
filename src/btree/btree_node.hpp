#pragma once
// BTreeNode：B+ 树节点的槽式页面（slotted page）布局，直接覆盖在 Page::data 上。
//
//  0               32
//  +---------------+-----------------------+---------- 空闲 ----------+-------------------+
//  | 头部 Header   | Slot[0] Slot[1] ...    |                          | 堆：条目与栅栏键   |
//  +---------------+-----------------------+--------------------------+-------------------+
//                                   slot 数组向右增长 →          ← dataOffset 堆向左增长
//
// 每个条目在堆中存放为 [payload][key]，按 8 字节对齐（内部节点的 payload 是 8 字节的 Swip，
// 对齐后可以直接当作 Swip& 原地读写——缓冲管理器混写/反混写时就是原地修改它）。
//
// 栅栏键（fence keys）：每个节点记录自己负责的键区间 (lowerFence, upperFence]，
// 无穷用标志位表示。LeanStore 用栅栏键做前缀压缩与“找父节点”（按 upperFence 从根往下找），
// 本项目用它来实现 findParent 与范围扫描的“跳到下一个叶子”。
//
// 内部节点语义：slot i 的 key 为 k_i，子节点 c_i 包含 (k_{i-1}, k_i] 内的键；
// header.upper 是最右子节点，包含 > k_last 的键。
#include <cstring>
#include <string>
#include <string_view>

#include "buffer/swip.hpp"
#include "storage/page.hpp"

namespace leanstore {

constexpr u32 MAX_KEY_SIZE = 256;
constexpr u32 MAX_VALUE_SIZE = 1024;

// 一个栅栏键：inf=true 表示 ±∞。
struct Fence {
  bool inf = true;
  std::string_view key;
  static Fence infinity() { return Fence{}; }
  static Fence of(std::string_view k) { return Fence{false, k}; }
};

struct BTreeNode {
  struct Slot {
    u16 offset;
    u16 keyLen;
    u16 payloadLen;
    u16 pad;
  };

  static constexpr u32 NODE_SIZE = PAGE_SIZE - 16;  // == sizeof(Page::data)
  static constexpr u32 HEADER_SIZE = 32;

  // ---- 头部（32 字节）----
  u8 isLeaf;
  u8 lowerInf;
  u8 upperInf;
  u8 pad0;
  u16 count;
  u16 spaceUsed;  // 堆中已用字节（含栅栏键），用于判断压缩后能否放下
  u16 dataOffset;
  u16 lowerOff, lowerLen;
  u16 upperOff, upperLen;
  u16 pad1[3];
  Swip upper;  // 内部节点的最右子节点

  static BTreeNode* fromPage(Page& p) { return reinterpret_cast<BTreeNode*>(p.data); }
  static u32 align8(u32 x) { return (x + 7) & ~7u; }
  static u32 entrySize(u32 keyLen, u32 payloadLen) { return align8(keyLen + payloadLen); }
  static u32 spaceNeeded(u32 keyLen, u32 payloadLen) { return entrySize(keyLen, payloadLen) + sizeof(Slot); }

  u8* ptr() { return reinterpret_cast<u8*>(this); }
  const u8* ptr() const { return reinterpret_cast<const u8*>(this); }
  Slot* slots() { return reinterpret_cast<Slot*>(ptr() + HEADER_SIZE); }
  const Slot* slots() const { return reinterpret_cast<const Slot*>(ptr() + HEADER_SIZE); }

  void init(bool leaf, Fence lower, Fence upperFence);

  // ---- 访问 ----
  std::string_view key(u16 i) const {
    const Slot& s = slots()[i];
    return {reinterpret_cast<const char*>(ptr() + s.offset + s.payloadLen), s.keyLen};
  }
  u8* payload(u16 i) { return ptr() + slots()[i].offset; }
  std::string_view value(u16 i) const {
    const Slot& s = slots()[i];
    return {reinterpret_cast<const char*>(ptr() + s.offset), s.payloadLen};
  }
  Swip& child(u16 i) { return *reinterpret_cast<Swip*>(payload(i)); }
  // i == count 表示最右子节点 upper。
  Swip& childAt(u16 i) { return i == count ? upper : child(i); }

  Fence lowerFence() const {
    return lowerInf ? Fence::infinity() : Fence::of({reinterpret_cast<const char*>(ptr() + lowerOff), lowerLen});
  }
  Fence upperFence() const {
    return upperInf ? Fence::infinity() : Fence::of({reinterpret_cast<const char*>(ptr() + upperOff), upperLen});
  }

  // ---- 查找 ----
  // 第一个 key >= k 的位置（found 表示是否相等）。
  u16 lowerBound(std::string_view k, bool* found = nullptr) const;
  // 第一个 key > k 的位置。
  u16 upperBound(std::string_view k) const;

  // ---- 空间 ----
  u32 freeSpace() const { return dataOffset - (HEADER_SIZE + count * sizeof(Slot)); }
  u32 freeSpaceAfterCompaction() const { return NODE_SIZE - HEADER_SIZE - count * sizeof(Slot) - spaceUsed; }
  bool hasSpaceFor(u32 keyLen, u32 payloadLen) const {
    return spaceNeeded(keyLen, payloadLen) <= freeSpaceAfterCompaction();
  }

  // ---- 修改（调用者持有排他锁）----
  // 按序插入；调用前必须保证 hasSpaceFor。键已存在时行为未定义（上层先查找）。
  void insert(std::string_view k, const void* payload, u32 payloadLen);
  void insertChild(std::string_view k, Swip child) { insert(k, &child, sizeof(Swip)); }
  void removeSlot(u16 i);
  void compact();

  // 选择分裂点：按字节数大致对半，保证两边都能容纳新的栅栏键。
  u16 findSeparatorSlot() const;
  std::string separatorKey(u16 sepSlot) const { return std::string(key(sepSlot)); }
  // 把本节点分裂为 left（新节点）与 this（原地变为右半）。
  // 叶子：left = [0, sep]，right = (sep, count)；
  // 内部：left = [0, sep)，left.upper = child(sep)，right = (sep, count)，right.upper = 原 upper。
  // 父节点应插入 (key(sep) -> left)，原父 swip 仍指向 this（右半）。
  void split(BTreeNode& left, u16 sepSlot);

 private:
  u16 storeBytes(const void* a, u32 alen, const void* b, u32 blen);
  void copyEntryFrom(const BTreeNode& src, u16 i);
};

static_assert(sizeof(BTreeNode) == BTreeNode::HEADER_SIZE, "头部大小必须为 32 字节");

}  // namespace leanstore
