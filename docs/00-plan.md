# 00 · 总体计划与架构设计

## 目标

LeanStore（TUM, ICDE 2018 及后续论文）是一个面向“内存够用时像内存数据库一样快、内存不够时
又能优雅地换出到 SSD”的存储引擎。它的核心思想：

1. **指针混写（Pointer Swizzling）**：B+ 树内部节点里存放的子节点引用（Swip）
   要么是“热”的——直接是内存中 `BufferFrame*` 指针；要么是“冷”的——磁盘页号 PID。
   访问热页不需要查哈希表，没有全局页表瓶颈。
2. **乐观锁耦合（Optimistic Lock Coupling, OLC）+ 混合锁（Hybrid Latch）**：读操作
   不写共享内存，只读版本号；结束时校验版本号，若被修改则重启。写操作才加排他锁。
3. **冷却阶段（Cooling Stage）的替换策略**：随机挑选热页，“反混写”后放入冷却 FIFO。
   若在冷却期间又被访问则直接救回（无需 IO）；FIFO 头部最老的页才真正被写回/换出。
   这样无需在每次访问时维护 LRU 链表。
4. **按页 GSN 的 WAL 与恢复**：每页记录最后一次修改的全局序列号（GSN），
   写回脏页前保证 WAL 已落盘；恢复时按 GSN 判断是否需要重做。

本项目用 C++17 实现一个可学习的迷你版本，代码量控制在可通读的范围，并配有中文注释与文档。

## 架构分层

```
            +---------------------------------------------+
  API 层    |  LeanStore（门面：打开/关闭/崩溃恢复/多棵树） |
            +---------------------------------------------+
  数据结构  |  BTree（OLC 查询/插入/删除/扫描/分裂）        |
            |  BTreeNode（槽式页面布局 + 栅栏键）           |
            +---------------------------------------------+
  缓冲管理  |  BufferManager（混写/反混写/冷却/换出）       |
            |  BufferFrame + Swip                          |
            |  BufferManagedDT 接口（找父节点/遍历子节点）  |
            +---------------------------------------------+
  同步原语  |  HybridLatch + Guard（乐观/共享/排他）        |
            +---------------------------------------------+
  持久化    |  PageFile（页读写）   WalManager（日志/恢复） |
            +---------------------------------------------+
```

目录布局：

```
src/common   基础类型
src/storage  Page、PageFile
src/sync     HybridLatch、Guard
src/buffer   Swip、BufferFrame、BufferManager
src/btree    BTreeNode、BTree
src/wal      WalManager
src/leanstore.hpp/.cpp  门面
tests/       单元测试（自带极简测试框架）
tools/       基准程序
docs/        每一步的设计文档
```

## 分步计划（每步一个 commit + 一个 tag）

| 步骤 | tag | 内容 |
|---|---|---|
| 0 | step-00 | 工程骨架、CMake、测试框架、总体计划（本文） |
| 1 | step-01 | `Page` 与 `PageFile`：定长页的磁盘读写 |
| 2 | step-02 | `HybridLatch` 与 `Guard`：乐观/共享/排他三态锁 |
| 3 | step-03 | `Swip` 与 `BufferFrame`：指针混写的数据表示 |
| 4 | step-04 | `BufferManager`：按需加载、混写、冷却阶段与换出 |
| 5 | step-05 | `BTreeNode`：槽式页面、栅栏键、分裂 |
| 6 | step-06 | `BTree`：OLC 查找、插入、节点分裂、与缓冲管理器协作（找父节点） |
| 7 | step-07 | `BTree`：删除与范围扫描 |
| 8 | step-08 | `WalManager` + `LeanStore` 门面：WAL、检查点、崩溃恢复 |
| 9 | step-09 | 多线程压力测试、基准程序与总结 |

## 与原版 LeanStore 的主要简化

* 用 C++ 异常 `OLCRestart` 代替 `jumpmu` 实现重启。
* IO 同步进行，且在缓冲管理器全局互斥锁内完成（原版有 IO 帧、分区、异步页提供线程）。
* 换出在分配空闲帧时同步触发（原版有后台 page provider 线程）。
* B+ 树不做前缀压缩/heads 优化，不做节点合并（原版有 XMerge）。
* WAL 记录整页后像（full page image），而非原版的增量日志 + 每 worker 日志。
* 无事务/MVCC（后续 LeanStore 版本的特性）。

## 测试

`tests/test_framework.hpp` 是一个几十行的测试框架（`TEST`/`CHECK`/`TEST_MAIN`），
`tests/test_*.cpp` 每个文件编译为一个可执行文件并注册到 ctest。
