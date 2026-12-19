#pragma once
// 基础类型定义：整个项目共享的整数别名、页大小、页号(PID)以及乐观锁重启异常。
#include <cstddef>
#include <cstdint>

namespace leanstore {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using s64 = std::int64_t;

// 页号（Page ID）：页在数据文件中的下标，偏移量 = pid * PAGE_SIZE。
using PID = u64;

// 与 LeanStore 一样使用固定大小的页。这里取 4KB，便于在测试里制造大量页分裂与换出。
constexpr u64 PAGE_SIZE = 4096;

// pid 0 保留给元数据页（meta page），数据页从 1 开始分配。
constexpr PID META_PID = 0;
constexpr PID INVALID_PID = ~PID(0);

// 乐观锁（OLC）校验失败时抛出，调用方捕获后从头重试整个操作。
// LeanStore 原版使用 setjmp/longjmp 风格的 jumpmu，这里用 C++ 异常代替，语义相同。
struct OLCRestart {};

const char* versionString();

}  // namespace leanstore
