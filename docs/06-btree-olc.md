# 06 · BTree：OLC 查找、插入与分裂

代码：`src/btree/btree.{hpp,cpp}`，测试：`tests/test_btree.cpp`。

## 结构

```
 metaLatch_ ── root_ (Swip, 始终是热的)
                  │
             [ 内部节点 ]  k1 k2 ... | upper
             /    |     \
        [叶子] [叶子] ... [叶子]
```

* 根节点由 `metaLatch_` 保护的 `root_` 指向，根分裂时排他锁住 `metaLatch_` 替换根。
* 根常驻内存：`findParent(root)` 返回空，缓冲管理器就不会换出它。

## 乐观下降（descend）

```
pg = optimistic(metaLatch_); bf = root; g = optimistic(bf); pg.recheck()
loop:
    读 isLeaf，recheck                      // 依据读到的数据做决定前先校验
    idx = lowerBound(key); recheck
    child = bm.resolveSwip(g, childAt(idx))  // 可能触发 IO/混写
    cg = optimistic(child); g.recheck()      // 锁耦合：拿到子锁后再校验父锁
    pg = g; g = cg
```

整个过程不写任何共享内存（除非需要混写）。任何一步校验失败都抛 `OLCRestart`，
`lookup/insert` 的最外层 `for(;;) try {...} catch (OLCRestart&)` 从根重来。

乐观读可能读到撕裂的 `count/offset`，因而读取可能越界最多 64KB；
`BufferManager` 在帧数组末尾多分配了 17 个“护栏帧”，保证这些注定被丢弃的读仍落在合法内存中。

## 插入

1. 乐观下降到叶子，只把**叶子**升级为排他锁（父节点保持乐观、随即放弃）；
2. 键存在且等长：原地覆盖；否则若空间足够（考虑删除旧值释放的空间），删除旧值再插入；
3. 空间不足：释放所有锁，调用 `trySplit(leaf, key)`，然后重试插入。

## 分裂（trySplit）

```
重新下降，在 target 处停下（若 target 已不在路径上则直接返回）
乐观读取：分隔点 sep、sepKey、父节点是否放得下 sepKey
父节点放不下 → 释放锁，递归 trySplit(parent)，返回（由调用者重试）
在只持有乐观锁时分配新页 left（根分裂还要分配 newRoot）
父节点、target 升级为排他锁（失败则重启，新页通过 RAII 归还缓冲池）
target.split(left)；父节点插入 (sepKey → left)
```

### 一个真实踩到的坑：持锁分配

第一版在持有父节点排他锁后才调用 `allocatePage`。测试 `small_pool_forces_eviction`
（64 帧）中，根节点下挂着 63 个叶子，缓冲池被它们占满；分配触发换出，换出必须锁住根才能
反混写叶子——但根正被分裂线程锁着，于是没有任何页能被换出，缓冲池“耗尽”。

修复：**先分配，后升级**。由于升级时的版本校验能保证之前乐观读到的一切依然有效，
这个顺序调整是安全的；升级失败时 `NewPage` 析构调用 `reclaimPage` 归还帧。
（步骤 4 中 `resolveSwip` 的两阶段设计也是同一个原理。）

## 与缓冲管理器的协作

* `iterateChildSwips`：内部节点的所有 `child(i)` 和 `upper`。
* `findParent(bf)`：取 `bf` 的 `upperFence`，从根往下按 `lowerBound(fence)` 走
  （fence 为 +∞ 时走 `upper`），直到某个 swip 指向 `bf`。返回父帧、swip 地址与父节点版本号；
  缓冲管理器随后用 `tryLockExclusiveAt(version)` 锁父节点，版本不符就放弃——保证 swip 地址
  没有因为并发分裂而失效。

## 测试

空树、2 万顺序插入、随机插入 + 变长覆盖、最大值分裂、64 帧小缓冲池（换出 + 重读）、
写回后重新打开、4 线程交错键并发插入 + 查找（同时发生换出）。
