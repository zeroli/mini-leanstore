#pragma once
// BufferFrame：缓冲池中的一个槽位 = 元信息头 + 一个 Page。
//
// 缓冲池是一个预先分配好的 BufferFrame 数组，帧的内存永不释放。这一点对 OLC 至关重要：
// 乐观读者可能拿着一个已经被换出、甚至被复用的帧指针继续读取，只要内存合法，
// 读到的垃圾数据会在 recheck() 时被版本号校验拦截。
#include <atomic>

#include "buffer/swip.hpp"
#include "storage/page.hpp"
#include "sync/hybrid_latch.hpp"

namespace leanstore {

enum class FrameState : u8 {
  FREE,  // 空闲，在空闲链表中
  HOT,   // 在用，父节点中的 swip 是指向它的指针
  COOL,  // 冷却中：父节点 swip 已改回 PID，但页面仍在内存，可被无 IO 地“救回”
};

struct BufferFrame {
  struct Header {
    HybridLatch latch;  // 保护本帧页面内容（也保护本页内的子 swip）
    std::atomic<FrameState> state{FrameState::FREE};
    PID pid = INVALID_PID;
    bool dirty = false;  // 自上次写回后是否被修改
  } header;

  alignas(512) Page page;

  bool isDirty() const { return header.dirty; }
  // 修改页面时调用（调用者必须持有排他锁）。
  void markDirty(u64 gsn) {
    header.dirty = true;
    if (gsn > page.gsn) page.gsn = gsn;
  }
};

}  // namespace leanstore
