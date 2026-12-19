#include <string>

#include "btree/btree_node.hpp"
#include "test_framework.hpp"

using namespace leanstore;

namespace {
struct NodeBuf {
  Page page;
  BTreeNode& n() { return *BTreeNode::fromPage(page); }
};
std::string k(int i) {
  char buf[16];
  std::snprintf(buf, sizeof(buf), "key%06d", i);
  return buf;
}
void put(BTreeNode& n, const std::string& key, const std::string& v) { n.insert(key, v.data(), (u32)v.size()); }
}  // namespace

TEST(insert_keeps_sorted) {
  NodeBuf b;
  b.n().init(true, Fence::infinity(), Fence::infinity());
  for (int i : {5, 1, 9, 3, 7}) put(b.n(), k(i), "v" + std::to_string(i));
  CHECK_EQ(b.n().count, 5);
  for (u16 i = 1; i < b.n().count; i++) CHECK(b.n().key(i - 1) < b.n().key(i));
  bool found = false;
  u16 pos = b.n().lowerBound(k(7), &found);
  CHECK(found);
  CHECK(b.n().value(pos) == "v7");
  pos = b.n().lowerBound(k(4), &found);
  CHECK(!found);
  CHECK(b.n().key(pos) == k(5));
  CHECK_EQ(b.n().upperBound(k(5)), pos + 1);
}

TEST(fences_stored) {
  NodeBuf b;
  b.n().init(true, Fence::of("aaa"), Fence::of("zzz"));
  CHECK(!b.n().lowerFence().inf);
  CHECK(b.n().lowerFence().key == "aaa");
  CHECK(b.n().upperFence().key == "zzz");
}

TEST(fill_remove_compact) {
  NodeBuf b;
  BTreeNode& n = b.n();
  n.init(true, Fence::infinity(), Fence::infinity());
  std::string v(100, 'x');
  int i = 0;
  while (n.hasSpaceFor((u32)k(i).size(), (u32)v.size())) put(n, k(i++), v);
  int full = i;
  CHECK(full > 20);
  // 删除一半，空间在压缩后可复用
  for (int j = 0; j < full / 2; j++) n.removeSlot(0);
  CHECK(n.freeSpace() < n.freeSpaceAfterCompaction());
  for (int j = 0; j < full / 2; j++) put(n, k(1000 + j), v);  // 触发 compact
  CHECK_EQ(n.count, (u16)(full - full / 2 + full / 2));
  for (u16 j = 1; j < n.count; j++) CHECK(n.key(j - 1) < n.key(j));
}

TEST(leaf_split) {
  NodeBuf a, l;
  BTreeNode& n = a.n();
  n.init(true, Fence::infinity(), Fence::of("zzz"));
  for (int i = 0; i < 40; i++) put(n, k(i), std::string(50, 'a' + i % 26));
  u16 sep = n.findSeparatorSlot();
  std::string sepKey = n.separatorKey(sep);
  n.split(l.n(), sep);
  CHECK_EQ(l.n().count + n.count, 40);
  CHECK(l.n().key(l.n().count - 1) == sepKey);  // 叶子分裂：分隔键留在左半
  CHECK(n.key(0) > sepKey);
  CHECK(l.n().lowerFence().inf);
  CHECK(l.n().upperFence().key == sepKey);
  CHECK(n.lowerFence().key == sepKey);
  CHECK(n.upperFence().key == "zzz");
}

TEST(inner_split_moves_child_to_upper) {
  NodeBuf a, l;
  BTreeNode& n = a.n();
  n.init(false, Fence::infinity(), Fence::infinity());
  for (int i = 0; i < 10; i++) n.insertChild(k(i), Swip::fromPid(100 + i));
  n.upper = Swip::fromPid(999);
  u16 sep = 4;
  std::string sepKey = n.separatorKey(sep);
  n.split(l.n(), sep);
  CHECK_EQ(l.n().count, 4);
  CHECK_EQ(l.n().upper.pid(), 104u);  // child(sep) 成为左半的最右子节点
  CHECK_EQ(n.count, 5);
  CHECK_EQ(n.child(0).pid(), 105u);
  CHECK_EQ(n.upper.pid(), 999u);
  CHECK(sepKey == k(4));
}

TEST(swip_payload_aligned) {
  NodeBuf b;
  BTreeNode& n = b.n();
  n.init(false, Fence::of("abc"), Fence::infinity());
  n.insertChild("x", Swip::fromPid(1));
  n.insertChild("yyy", Swip::fromPid(2));
  for (u16 i = 0; i < n.count; i++) CHECK_EQ(reinterpret_cast<u64>(&n.child(i)) % 8, 0u);
}

TEST_MAIN
