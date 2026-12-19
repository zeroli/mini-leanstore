# Step 08：WAL 与崩溃恢复（LeanStore 门面）

## 目标
让数据在进程崩溃后不丢失，并提供一个统一入口 `LeanStore`，把 PageFile、BufferManager、多棵 BTree 与 WAL 组装起来。

## 设计
### 日志格式（`src/wal/wal_manager.*`）
一个**批次**表示一次原子修改（例如一次 insert，或一次分裂涉及的 2~3 个页）：

```
Header{ magic='WALB', count, gsn } + count × { pid, Page(4KB 后像) } + Trailer{ 'WEND', count }
```

- 采用**整页后像（physical redo）**：实现最简单，重放幂等。
- 尾部批次不完整（崩溃时写了一半）→ 校验 trailer 失败，直接忽略。
- 每个页头有 `gsn`（Global Sequence Number），每次修改递增。

### 何时写日志
`BTree::logChanges()` 在**仍持有排他锁**时：为每个被修改的帧分配新 gsn，拷贝页面，
把拷贝中的热 swip（指针）还原为 PID，然后 `commit`（写入并 fsync）。
根节点变化时通过 `RootHook` 把新的元数据页（pid 0：nextPid、gsn、roots[]）放入同一批次。

> 真实 LeanStore 使用每线程 WAL、逻辑/差量日志、组提交与远程刷盘（RFA）。本项目为了可读性采用同步整页日志。

### WAL 规则
写回脏页前无需额外等待：日志在修改时已同步落盘，天然满足 "先写日志" 规则。

### 恢复
1. 读取 meta 页；
2. 顺序重放 WAL：若磁盘页 magic 无效或 `disk.gsn < rec.gsn`，则用后像覆盖；
3. `nextPid = max(meta.nextPid, maxPid+1, 文件页数)`，`gsn = max(meta.gsn, maxGsn)`；
4. 恢复后立即做检查点。

### 检查点 / 关闭
`writeBackAll` → 写 meta → sync → 截断 WAL。`simulateCrash()` 让析构跳过检查点，用于测试。

## 已知简化
- 被回收的（分裂重启时未用的）PID 会泄漏；
- 日志同步刷盘，吞吐受限于 fsync。

## 测试（`tests/test_recovery.cpp`）
正常关闭重开、无换出时全靠 WAL 重做、小缓冲池混合增删后崩溃、半截批次被忽略、多棵树多次崩溃、检查点截断日志。
