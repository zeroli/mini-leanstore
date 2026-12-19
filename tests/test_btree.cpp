#include <algorithm>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "btree/btree.hpp"
#include "test_framework.hpp"

using namespace leanstore;

namespace {
std::string key(u64 i) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "k%010llu", static_cast<unsigned long long>(i));
  return buf;
}
std::string val(u64 i) { return "value-" + std::to_string(i) + std::string(i % 40, '#'); }
}  // namespace

TEST(empty_tree) {
  PageFile f("t_btree.db", true);
  BufferManager bm(f, 64);
  BTree t(bm, 0);
  std::string v;
  CHECK(!t.lookup("nothing", v));
  CHECK_EQ(t.height(), 1u);
}

TEST(sequential_insert_and_lookup) {
  PageFile f("t_btree.db", true);
  BufferManager bm(f, 1024);
  BTree t(bm, 0);
  for (u64 i = 0; i < 20000; i++) t.insert(key(i), val(i));
  CHECK(t.height() >= 3);
  std::string v;
  for (u64 i = 0; i < 20000; i++) {
    CHECK(t.lookup(key(i), v));
    CHECK(v == val(i));
  }
  CHECK(!t.lookup(key(20000), v));
}

TEST(random_insert_and_upsert) {
  PageFile f("t_btree.db", true);
  BufferManager bm(f, 1024);
  BTree t(bm, 0);
  std::vector<u64> ks(10000);
  for (u64 i = 0; i < ks.size(); i++) ks[i] = i * 7;
  std::shuffle(ks.begin(), ks.end(), std::mt19937(1));
  for (u64 k : ks) t.insert(key(k), val(k));
  for (u64 k : ks) t.insert(key(k), "updated" + std::to_string(k));  // 改变长度的覆盖
  std::string v;
  for (u64 k : ks) {
    CHECK(t.lookup(key(k), v));
    CHECK(v == "updated" + std::to_string(k));
  }
  CHECK(!t.lookup(key(3), v));
}

TEST(large_values_split) {
  PageFile f("t_btree.db", true);
  BufferManager bm(f, 256);
  BTree t(bm, 0);
  for (u64 i = 0; i < 500; i++) t.insert(key(i), std::string(MAX_VALUE_SIZE, char('a' + i % 26)));
  std::string v;
  for (u64 i = 0; i < 500; i++) {
    CHECK(t.lookup(key(i), v));
    CHECK(v.size() == MAX_VALUE_SIZE && v[0] == char('a' + i % 26));
  }
}

TEST(small_pool_forces_eviction) {
  PageFile f("t_btree.db", true);
  BufferManager bm(f, 64);  // 64 帧 ≈ 256KB，数据约 2MB
  BTree t(bm, 0);
  const u64 N = 30000;
  for (u64 i = 0; i < N; i++) t.insert(key(i * 13 % N), val(i));
  CHECK(bm.stats().evicted > 0);
  std::string v;
  for (u64 i = 0; i < N; i++) {
    CHECK(t.lookup(key(i * 13 % N), v));
    CHECK(v == val(i));
  }
  CHECK(bm.stats().reads > 0);
}

TEST(reopen_after_write_back) {
  PID root, next;
  {
    PageFile f("t_btree.db", true);
    BufferManager bm(f, 64);
    BTree t(bm, 0);
    for (u64 i = 0; i < 5000; i++) t.insert(key(i), val(i));
    bm.writeBackAll();
    root = t.rootPid();
    next = bm.nextPid();
  }
  PageFile f("t_btree.db", false);
  BufferManager bm(f, 64, next);
  BTree t(bm, 0, root);
  std::string v;
  for (u64 i = 0; i < 5000; i++) {
    CHECK(t.lookup(key(i), v));
    CHECK(v == val(i));
  }
}

TEST(concurrent_inserts_and_lookups) {
  PageFile f("t_btree.db", true);
  BufferManager bm(f, 128);  // 小缓冲池：并发插入的同时发生换出
  BTree t(bm, 0);
  const int T = 4;
  const u64 PER = 8000;
  std::atomic<bool> bad{false};
  std::vector<std::thread> ts;
  for (int w = 0; w < T; w++)
    ts.emplace_back([&, w] {
      std::string v;
      for (u64 i = 0; i < PER; i++) {
        u64 k = i * T + w;  // 交错的键：线程之间频繁争用同一叶子
        t.insert(key(k), val(k));
        if (!t.lookup(key(k), v) || v != val(k)) bad = true;
      }
    });
  for (auto& th : ts) th.join();
  CHECK(!bad);
  std::string v;
  for (u64 k = 0; k < PER * T; k++) {
    CHECK(t.lookup(key(k), v));
    CHECK(v == val(k));
  }
}

TEST_MAIN
