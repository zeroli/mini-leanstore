# mini-leanstore

一个用于学习现代存储引擎 LeanStore 内部构造的小型项目（C++17）。

实现：定长页文件、混合锁（乐观锁耦合）、指针混写（Swip）、带冷却阶段的缓冲管理器、
OLC B+ 树（查找/插入/分裂/删除/扫描）、基于 GSN 的 WAL 与崩溃恢复。

* 总体计划：[docs/00-plan.md](docs/00-plan.md)
* 每个 commit 对应 `docs/` 下的一篇设计文档，每一步都打了 `step-XX` 的 git tag。

## 构建

```
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure
```

## 文档目录

| 步骤 | 文档 |
|---|---|
| 0 | [计划](docs/00-plan.md) |
| 1 | [Page 与 PageFile](docs/01-page-file.md) |
| 2 | [HybridLatch 与 Guard](docs/02-hybrid-latch.md) |
| 3 | [Swip 与 BufferFrame](docs/03-swip-buffer-frame.md) |
| 4 | [BufferManager：混写、冷却与换出](docs/04-buffer-manager.md) |
| 5 | [BTreeNode：槽式页面与栅栏键](docs/05-btree-node.md) |
| 6 | [BTree：OLC 查找、插入与分裂](docs/06-btree-olc.md) |
| 7 | [删除与范围扫描](docs/07-remove-scan.md) |
| 8 | [WAL 与崩溃恢复](docs/08-wal-recovery.md) |
| 9 | [并发压力测试、基准与总结](docs/09-stress-bench-summary.md) |
