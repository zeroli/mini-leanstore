# 04 · BufferManager：混写、冷却阶段与换出

代码：`src/buffer/buffer_manager.{hpp,cpp}`，测试：`tests/test_buffer_manager.cpp`。

## 没有全局页表

传统缓冲池：`PID → 帧` 的哈希表，每次访问都要查。LeanStore：

* **热页**只能通过父节点中的热 swip（指针）到达，访问时零查表；
* 只有**冷却中**的页登记在 `coolingTable_`（PID → FIFO 位置）里。

## resolveSwip：访问子页

```
拷贝 swip；校验父节点版本
├─ 热：直接返回 BufferFrame*                         （快路径，绝大多数情况）
└─ 冷：
   阶段 1（不持有父节点锁）加 mutex_
       ├─ 已在冷却表中：什么都不用做                  （救回，无 IO）
       └─ 否则：取空闲帧（可能触发换出），读盘，
                以 COOL 状态登记到冷却表              （IO）
   阶段 2：父节点升级为排他锁（失败则重启）
       加 mutex_，从冷却表摘下（若已被换出则重启），状态改为 HOT
       swip.setHot(bf)                                （混写）
       父节点降级回乐观锁
```

为什么要分两阶段？第一版实现在持有父节点排他锁时分配帧。结果当父节点的子节点占满
缓冲池时，换出算法要反混写这些子节点就必须锁父节点——而父节点正被自己锁着，
于是无页可换（单元测试 `concurrent_readers_with_eviction` 复现了这个问题）。
把新读入的页先放进冷却阶段，就让“分配/IO”与“修改父节点”解耦了。

加锁顺序固定为 **父节点排他锁 → mutex_**。持有 `mutex_` 的换出代码对任何帧都只做
try-lock，不会等待，因此不存在死锁环。

## 冷却阶段（Cooling Stage）替换策略

LRU 需要在每次访问时更新链表——这在多核下代价很高。LeanStore 的做法：

1. **随机挑选**一个 HOT 帧（`tryCool_locked`）。
   * 若它还有热子节点，改为尝试该子节点（保证只冷却“叶子式”的页，
     从而磁盘上的页永远不会包含指针，且“热页的父节点必然是热的”）；
   * 通过 `findParent` 回调找到父 swip，在父节点版本未变的前提下 try-lock 父节点；
   * 把父 swip 改回 PID（反混写），帧状态改为 COOL，放入冷却 FIFO 尾部。
2. **从 FIFO 头部**（最早进入冷却的页）回收：若脏则写回，然后放回空闲链表。
3. 在冷却期间如果页又被访问，`resolveSwip` 会在冷却表里找到它并救回。

于是“热页的访问”完全没有额外开销，而真正被频繁访问的页会在冷却阶段被救回——
这是一个近似 LRU 的二次机会算法，开销只在换出路径上。

本项目中换出由 `allocFrame_locked` 在空闲链表为空时同步触发；冷却 FIFO 维持约 10% 的帧。
原版 LeanStore 有后台 page provider 线程预先维持空闲帧，且对缓冲池分区。

## 与数据结构的协作：BufferManagedDT

```cpp
struct BufferManagedDT {
  virtual void iterateChildSwips(Page&, const std::function<void(Swip&)>&) = 0;
  virtual ParentSwipHandler findParent(BufferFrame&) = 0;  // {parent, swip*, parentVersion}
};
```

页头中的 `dt_id` 指明页面属于哪个数据结构。缓冲管理器本身不懂 B+ 树。

## 写回时反混写副本

写回热的内部节点（检查点/关闭时）不能把内存指针写进磁盘。`writeFrame` 拷贝一份页面，
用 `iterateChildSwips` 把副本里的热 swip 替换为子页的 PID 后再写。

## 为什么旧指针仍然安全

线程 A 乐观地拿到子帧指针 C 后，C 可能被换出并复用为另一个页。但：

* 帧内存永不释放，读 C 不会崩溃；
* 复用时帧被排他加锁，版本号改变；反混写时父节点版本号也改变；
* A 在锁耦合中“拿到子节点乐观锁后再校验父节点”，必然发现变化并重启。

## 测试

* 全部在内存时没有 IO；
* 16 帧装 200 页：大量换出与写回，重读全部正确；
* 反复访问时冷却阶段确实救回了页面；
* 写回磁盘的根页中 swip 均为 PID；
* 4 线程并发随机读 + 换出。
