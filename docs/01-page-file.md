# 01 · Page 与 PageFile

## 页格式

LeanStore 把所有数据都组织成定长页。本项目 `PAGE_SIZE = 4096`，页结构见
`src/storage/page.hpp`：

```
+--------+--------+--------+------------------------------+
| gsn(8) | dt(4)  |magic(4)|  data[PAGE_SIZE-16]           |
+--------+--------+--------+------------------------------+
```

* `gsn`：Global Sequence Number。每次修改页时递增并写入页头；WAL 恢复时，
  只有日志记录的 GSN 大于磁盘页的 GSN 才需要重做（步骤 8）。
  LeanStore 用 GSN 而不是传统的 LSN，是因为它的日志是**每个工作线程一份**，
  无法用一个全局 LSN 排序；GSN 是一种 Lamport 时钟，只需在页级别保证有序。
* `dt_id`：该页属于哪个数据结构。缓冲管理器在换出页时需要回调数据结构
  （找父节点、遍历子节点），通过 `dt_id` 找到对应的回调对象（步骤 4）。
* `magic`：区分“写过的页”与“全 0 的空洞”。

`Page` 用 `alignas(512)` 对齐，原版这样做是为了 `O_DIRECT` IO。

## PageFile

`PageFile` 把文件视为 `Page` 数组：`offset = pid * PAGE_SIZE`。

* `readPage(pid)`：超出文件末尾的页返回全 0（新分配但未写回的页）。
* `writePage(pid)`：随机写，必要时扩展文件。
* `sync()`：刷到 OS。

原版 LeanStore 使用 `pread/pwrite` + `O_DIRECT`（后续版本用 `io_uring`），绕过 OS page cache，
因为缓冲管理器自己就是缓存，双重缓存浪费内存。我们使用 `std::fstream` + 互斥锁，以简洁为主。

## 测试

`tests/test_page_file.cpp`：写后读、越界读返回空页、重新打开后内容保留。
