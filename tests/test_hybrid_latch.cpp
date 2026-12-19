#include <thread>
#include <vector>

#include "sync/hybrid_latch.hpp"
#include "test_framework.hpp"

using namespace leanstore;

TEST(exclusive_bumps_version_twice) {
  HybridLatch l;
  u64 v0 = l.version();
  l.lockExclusive();
  CHECK(HybridLatch::isLocked(l.version()));
  l.unlockExclusive();
  CHECK_EQ(l.version(), v0 + 2);
}

TEST(optimistic_detects_write) {
  HybridLatch l;
  Guard g = Guard::optimistic(l);
  g.recheck();  // 无写者：通过
  { Guard w = Guard::exclusive(l); }
  bool restarted = false;
  try {
    g.recheck();
  } catch (OLCRestart&) {
    restarted = true;
  }
  CHECK(restarted);
}

TEST(optimistic_on_locked_throws) {
  HybridLatch l;
  Guard w = Guard::exclusive(l);
  bool restarted = false;
  try {
    Guard g = Guard::optimistic(l);
  } catch (OLCRestart&) {
    restarted = true;
  }
  CHECK(restarted);
}

TEST(upgrade_and_downgrade) {
  HybridLatch l;
  Guard g = Guard::optimistic(l);
  g.toExclusive();
  CHECK(g.state() == GuardState::EXCLUSIVE);
  CHECK(!l.tryLockExclusive());  // 自己已持有，try 失败而不是死锁
  g.toOptimistic();
  CHECK(g.state() == GuardState::OPTIMISTIC);
  g.recheck();  // 守卫记录了解锁后的新版本号
}

TEST(upgrade_fails_after_concurrent_write) {
  HybridLatch l;
  Guard g = Guard::optimistic(l);
  { Guard w = Guard::exclusive(l); }
  bool restarted = false;
  try {
    g.toExclusive();
  } catch (OLCRestart&) {
    restarted = true;
  }
  CHECK(restarted);
}

TEST(shared_blocks_try_exclusive) {
  HybridLatch l;
  u64 v = l.version();
  {
    Guard s = Guard::shared(l);
    CHECK(!l.tryLockExclusive());
    CHECK_EQ(l.version(), v);  // 回滚后版本号不变
  }
  CHECK(l.tryLockExclusive());
  l.unlockExclusive();
}

TEST(concurrent_counter_with_optimistic_readers) {
  HybridLatch l;
  u64 a = 0, b = 0;  // 不变式：a == b（只有在写锁内才修改）
  std::vector<std::thread> ts;
  std::atomic<bool> bad{false};
  for (int t = 0; t < 4; t++) {
    ts.emplace_back([&] {
      for (int i = 0; i < 20000; i++) {
        Guard w = Guard::exclusive(l);
        a++;
        b++;
      }
    });
    ts.emplace_back([&] {
      for (int i = 0; i < 20000; i++) {
        for (;;) {
          try {
            Guard g = Guard::optimistic(l);
            u64 x = reinterpret_cast<volatile u64&>(a);
            u64 y = reinterpret_cast<volatile u64&>(b);
            g.recheck();
            if (x != y) bad = true;
            break;
          } catch (OLCRestart&) {
          }
        }
      }
    });
  }
  for (auto& t : ts) t.join();
  CHECK(!bad);
  CHECK_EQ(a, 80000u);
}

TEST_MAIN
