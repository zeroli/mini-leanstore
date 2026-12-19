#include <map>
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
  std::snprintf(buf, sizeof(buf), "k%08llu", static_cast<unsigned long long>(i));
  return buf;
}
std::vector<std::pair<std::string, std::string>> scanAll(BTree& t, std::string_view start = "") {
  std::vector<std::pair<std::string, std::string>> out;
  t.scanAsc(start, [&](std::string_view k, std::string_view v) {
    out.emplace_back(k, v);
    return true;
  });
  return out;
}
}  // namespace

TEST(remove_basic) {
  PageFile f("t_scan.db", true);
  BufferManager bm(f, 256);
  BTree t(bm, 0);
  for (u64 i = 0; i < 5000; i++) t.insert(key(i), "v" + std::to_string(i));
  for (u64 i = 0; i < 5000; i += 2) CHECK(t.remove(key(i)));
  CHECK(!t.remove(key(0)));
  CHECK(!t.remove("zzz"));
  std::string v;
  for (u64 i = 0; i < 5000; i++) CHECK_EQ(t.lookup(key(i), v), i % 2 == 1);
}

TEST(scan_matches_reference_model) {
  PageFile f("t_scan.db", true);
  BufferManager bm(f, 128);
  BTree t(bm, 0);
  std::map<std::string, std::string> ref;
  std::mt19937 rng(7);
  for (int op = 0; op < 40000; op++) {
    u64 k = rng() % 8000;
    if (rng() % 4 == 0) {
      CHECK_EQ(t.remove(key(k)), ref.erase(key(k)) == 1);
    } else {
      std::string v = std::to_string(op) + std::string(rng() % 64, 'x');
      t.insert(key(k), v);
      ref[key(k)] = v;
    }
  }
  auto all = scanAll(t);
  CHECK_EQ(all.size(), ref.size());
  auto it = ref.begin();
  for (auto& kv : all) {
    CHECK(kv.first == it->first);
    CHECK(kv.second == it->second);
    ++it;
  }
}

TEST(scan_from_middle_and_stop) {
  PageFile f("t_scan.db", true);
  BufferManager bm(f, 256);
  BTree t(bm, 0);
  for (u64 i = 0; i < 3000; i++) t.insert(key(i * 2), "v");
  // 起点不存在：从下一个更大的键开始
  std::vector<std::string> got;
  t.scanAsc(key(1001), [&](std::string_view k, std::string_view) {
    got.emplace_back(k);
    return got.size() < 10;
  });
  CHECK_EQ(got.size(), 10u);
  CHECK(got[0] == key(1002));
  CHECK(got[9] == key(1020));
  CHECK(scanAll(t, "zzz").empty());
}

TEST(scan_over_empty_leaves) {
  PageFile f("t_scan.db", true);
  BufferManager bm(f, 256);
  BTree t(bm, 0);
  for (u64 i = 0; i < 4000; i++) t.insert(key(i), std::string(100, 'a'));
  for (u64 i = 100; i < 3900; i++) t.remove(key(i));  // 中间的叶子全部变空（不合并）
  auto all = scanAll(t);
  CHECK_EQ(all.size(), 200u);
  CHECK(all[99].first == key(99));
  CHECK(all[100].first == key(3900));
}

TEST(concurrent_scan_sees_sorted_keys) {
  PageFile f("t_scan.db", true);
  BufferManager bm(f, 128);
  BTree t(bm, 0);
  for (u64 i = 0; i < 4000; i++) t.insert(key(i * 2), "even");
  std::atomic<bool> stop{false}, bad{false};
  std::thread writer([&] {
    for (u64 i = 0; i < 4000; i++) {
      t.insert(key(i * 2 + 1), "odd");
      if (i % 3 == 0) t.remove(key(i * 2 + 1));
    }
    stop = true;
  });
  int rounds = 0;
  while (!stop || rounds < 3) {
    auto all = scanAll(t);
    u64 evens = 0;
    for (size_t i = 0; i < all.size(); i++) {
      if (i && !(all[i - 1].first < all[i].first)) bad = true;
      if (all[i].second == "even") evens++;
    }
    if (evens != 4000) bad = true;  // 并发写奇数键不影响偶数键的可见性
    rounds++;
  }
  writer.join();
  CHECK(!bad);
}

TEST_MAIN
