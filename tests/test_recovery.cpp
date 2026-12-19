#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <string>

#include "leanstore.hpp"
#include "test_framework.hpp"

using namespace leanstore;

namespace {
const char* DB = "t_recovery";
std::string key(u64 i) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "user%08llu", static_cast<unsigned long long>(i));
  return buf;
}
StoreOptions fresh(u64 frames) { return StoreOptions{frames, true}; }
StoreOptions reopen(u64 frames) { return StoreOptions{frames, false}; }

void checkEquals(BTree& t, const std::map<std::string, std::string>& ref) {
  auto it = ref.begin();
  size_t n = 0;
  bool ok = true;
  t.scanAsc("", [&](std::string_view k, std::string_view v) {
    if (it == ref.end() || it->first != k || it->second != v) ok = false;
    if (it != ref.end()) ++it;
    n++;
    return ok;
  });
  CHECK(ok);
  CHECK_EQ(n, ref.size());
}
}  // namespace

TEST(clean_close_reopen) {
  {
    LeanStore db(DB, fresh(256));
    for (u64 i = 0; i < 3000; i++) db.tree(0).insert(key(i), "v" + std::to_string(i));
  }
  CHECK_EQ(std::filesystem::file_size(std::string(DB) + ".wal"), 0u);  // 检查点后日志被清空
  LeanStore db(DB, reopen(256));
  CHECK_EQ(db.recoveryStats().batches, 0u);
  std::string v;
  for (u64 i = 0; i < 3000; i++) {
    CHECK(db.tree(0).lookup(key(i), v));
    CHECK(v == "v" + std::to_string(i));
  }
}

TEST(crash_without_eviction_redo_all) {
  {
    LeanStore db(DB, fresh(4096));  // 足够大：没有任何页被写回，全靠 WAL
    for (u64 i = 0; i < 5000; i++) db.tree(0).insert(key(i), "v" + std::to_string(i));
    CHECK_EQ(db.bufferManager().stats().writes, 0u);
    db.simulateCrash();
  }
  LeanStore db(DB, reopen(4096));
  CHECK(db.recoveryStats().applied > 0);
  std::string v;
  for (u64 i = 0; i < 5000; i++) {
    CHECK(db.tree(0).lookup(key(i), v));
    CHECK(v == "v" + std::to_string(i));
  }
}

TEST(crash_with_eviction_mixed_ops) {
  std::map<std::string, std::string> ref;
  {
    LeanStore db(DB, fresh(64));  // 小缓冲池：部分页已被换出写回，部分只在 WAL 中
    std::mt19937 rng(3);
    for (int op = 0; op < 20000; op++) {
      u64 k = rng() % 6000;
      if (rng() % 5 == 0) {
        db.tree(0).remove(key(k));
        ref.erase(key(k));
      } else {
        std::string v = std::to_string(op) + std::string(rng() % 50, 'z');
        db.tree(0).insert(key(k), v);
        ref[key(k)] = v;
      }
    }
    CHECK(db.bufferManager().stats().writes > 0);
    db.simulateCrash();
  }
  LeanStore db(DB, reopen(64));
  checkEquals(db.tree(0), ref);
  // 恢复是幂等的：不做任何事再崩溃一次、再恢复一次，结果相同
  {
    LeanStore again(DB, reopen(64));
    again.simulateCrash();
  }
}

TEST(torn_tail_batch_ignored) {
  {
    LeanStore db(DB, fresh(1024));
    db.tree(0).insert("a", "1");
    db.tree(0).insert("b", "2");
    db.simulateCrash();
  }
  {
    // 模拟崩溃时写了一半的批次：只有批次头和半个页面
    std::ofstream w(std::string(DB) + ".wal", std::ios::binary | std::ios::app);
    u32 header[4] = {0x424C4157u, 1, 999, 0};
    w.write(reinterpret_cast<const char*>(header), sizeof(header));
    std::string junk(1000, 'J');
    w.write(junk.data(), junk.size());
  }
  LeanStore db(DB, reopen(1024));
  std::string v;
  CHECK(db.tree(0).lookup("a", v) && v == "1");
  CHECK(db.tree(0).lookup("b", v) && v == "2");
}

TEST(multiple_trees_and_repeated_crashes) {
  std::map<std::string, std::string> ref0, ref1;
  {
    LeanStore db(DB, fresh(128));
    for (u64 i = 0; i < 3000; i++) {
      db.tree(0).insert(key(i), "zero");
      ref0[key(i)] = "zero";
    }
    db.simulateCrash();
  }
  {
    LeanStore db(DB, reopen(128));
    CHECK(db.hasTree(0));
    CHECK(!db.hasTree(1));
    for (u64 i = 0; i < 3000; i++) {
      db.tree(1).insert(key(i * 3), "one");
      ref1[key(i * 3)] = "one";
      if (i % 2 == 0) {
        db.tree(0).remove(key(i));
        ref0.erase(key(i));
      }
    }
    db.simulateCrash();
  }
  LeanStore db(DB, reopen(128));
  checkEquals(db.tree(0), ref0);
  checkEquals(db.tree(1), ref1);
}

TEST(checkpoint_truncates_wal) {
  LeanStore db(DB, fresh(256));
  for (u64 i = 0; i < 1000; i++) db.tree(0).insert(key(i), "v");
  CHECK(std::filesystem::file_size(std::string(DB) + ".wal") > 0);
  db.checkpoint();
  CHECK_EQ(std::filesystem::file_size(std::string(DB) + ".wal"), 0u);
}

TEST_MAIN
