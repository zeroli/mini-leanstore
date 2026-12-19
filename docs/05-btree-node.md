# 05 · BTreeNode：槽式页面与栅栏键

代码：`src/btree/btree_node.{hpp,cpp}`，测试：`tests/test_btree_node.cpp`。

## 布局

节点直接覆盖在 `Page::data`（4080 字节）上，不需要任何序列化——这是磁盘页式 B+ 树的经典做法，
LeanStore 也是如此：页面在内存中的格式就是磁盘格式（唯一的区别是热 swip 是指针，写回时需反混写）。

```
+-------- 32B 头部 --------+--- Slot 数组 →        ← 堆 ---+
| isLeaf count spaceUsed   | {offset,keyLen,payloadLen}... | [payload|key] [payload|key] 栅栏键 |
| dataOffset 栅栏键位置    |                               |
| upper(Swip)              |                               |
+--------------------------+-------------------------------+
```

* Slot 数组按键有序，二分查找；条目内容在堆中无序存放。
* 条目按 `[payload][key]` 存放并 8 字节对齐：内部节点的 payload 是 `Swip`，对齐后可原地当
  `Swip&` 使用，缓冲管理器的混写/反混写就是直接改这 8 个字节。
* 删除只移动 slot 数组，堆中留下空洞；`spaceUsed` 记录真实使用量，插入时若连续空闲不够
  但压缩后够，就先 `compact()` 重建堆。

## 栅栏键

每个节点保存 `(lowerFence, upperFence]`，用于：

1. **找父节点**（步骤 6）：从根出发按子节点的 `upperFence` 往下找，必然精确命中指向它的 swip；
2. **范围扫描**（步骤 7）：扫完一个叶子后，用它的 `upperFence` 作为下一次查找的起点，
   因而不需要叶子兄弟指针（兄弟指针会给换出带来多个“父引用”，破坏“每页只有一个 swip 指向”的不变式）。

原版 LeanStore 还利用栅栏键的公共前缀做前缀压缩，并在 slot 中保存 4 字节 key head
加速比较，本项目省略。

## 分裂

`findSeparatorSlot()` 按字节数而不是条目数对半选择分隔点，保证两半各自都能放下新的栅栏键。
`split(left, sep)` 的约定沿用 LeanStore：

* **新分配的节点作为左半**，原节点原地变为右半；
* 父节点只需插入一个 `(sepKey → left)`，原来指向本节点的 swip 不用改。

| | 左半 | 右半 |
|---|---|---|
| 叶子 | `[0, sep]` | `(sep, count)` |
| 内部 | `[0, sep)`，`upper = child(sep)` | `(sep, count)`，`upper = 原 upper` |

## 限制

`MAX_KEY_SIZE = 256`，`MAX_VALUE_SIZE = 1024`，保证任意节点分裂后都能容纳一个最大条目。
