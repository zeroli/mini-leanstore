// 多线程压力测试：通过 LeanStore 门面在小缓冲池上并发执行增删查扫，
// 同时触发分裂、冷却、换出与 WAL；最后崩溃并恢复，验证最终状态。
#include <atomic>
#include <cstdlib>
#include <cstdio>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "leanstore.hpp"
#include "test_framework.hpp"

using namespace leanstore;

namespace {
std::string key(u32 t, u32 i) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "t%02u-%08u", t, i);
  return buf;
}
}  // namespace

TEST(concurrent_mixed_ops_then_crash_recover) {
  const u32 T = std::getenv("ST_T") ? std::atoi(std::getenv("ST_T")) : 4, N = 3000;
  // 每个线程只写自己的键区间，因此每个线程的最终状态可以单独确定；
  // 读和扫描则跨越所有线程的数据，制造真实的并发冲突。
  std::vector<std::vector<int>> finalVal(T, std::vector<int>(N, -1));
  std::atomic<bool> bad{false}, badScan{false};
  {
    LeanStore db("t_stress", StoreOptions{std::getenv("ST_F") ? (u64)std::atoi(std::getenv("ST_F")) : 32, true});
    BTree& tree = db.tree(0);
    std::vector<std::thread> ths;
    for (u32 t = 0; t < T; t++) {
      ths.emplace_back([&, t] {
        std::mt19937 rng(t + 7);
        std::string v;
        for (u32 op = 0; op < 12000; op++) {
          u32 i = rng() % N;
          u32 r = rng() % 10;
          if (r < 5) {
            tree.insert(key(t, i), std::to_string(op));
            finalVal[t][i] = static_cast<int>(op);
          } else if (r < 7) {
            tree.remove(key(t, i));
            finalVal[t][i] = -1;
          } else if (r < 9) {
            bool f = tree.lookup(key(t, i), v);
            if (f != (finalVal[t][i] >= 0) || (f && v != std::to_string(finalVal[t][i]))) { bad = true; std::printf("lookup %d %s exp %d\n", f, v.c_str(), finalVal[t][i]); }
          } else {
            std::string last;
            int cnt = 0;
            tree.scanAsc(key(rng() % T, i), [&](std::string_view k, std::string_view) {
              if (!last.empty() && std::string(k) <= last) { badScan = true; std::printf("scan %s after %s\n", std::string(k).c_str(), last.c_str()); }  // 扫描必须严格有序
              last = std::string(k);
              return ++cnt < 50;
            });
          }
        }
      });
    }
    for (auto& th : ths) th.join();
    CHECK(!bad);
    CHECK(!badScan);
    CHECK(db.bufferManager().stats().evicted > 0);
    {
      std::string v;
      for (u32 t = 0; t < T; t++)
        for (u32 i = 0; i < N; i++) {
          bool f = tree.lookup(key(t, i), v);
          CHECK_EQ(f, finalVal[t][i] >= 0);
          if (f) CHECK(v == std::to_string(finalVal[t][i]));
        }
    }
    db.simulateCrash();
  }
  LeanStore db("t_stress", StoreOptions{32, false});
  std::string v;
  for (u32 t = 0; t < T; t++)
    for (u32 i = 0; i < N; i++) {
      bool f = db.tree(0).lookup(key(t, i), v);
      CHECK_EQ(f, finalVal[t][i] >= 0);
      if (f) CHECK(v == std::to_string(finalVal[t][i]));
    }
}

TEST_MAIN
