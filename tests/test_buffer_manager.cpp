// 用一个两层“数组树”测试缓冲管理器：根页存放 N 个子 swip，每个叶子页存一个整数。
#include <cstring>
#include <thread>
#include <vector>

#include "buffer/buffer_manager.hpp"
#include "test_framework.hpp"

using namespace leanstore;

namespace {

constexpr u64 KIND_ROOT = 1, KIND_LEAF = 2;

struct ArrayTree : BufferManagedDT {
  BufferFrame* root = nullptr;
  static u64& kind(Page& p) { return *reinterpret_cast<u64*>(p.data); }
  static u64& count(Page& p) { return *reinterpret_cast<u64*>(p.data + 8); }
  static Swip* swips(Page& p) { return reinterpret_cast<Swip*>(p.data + 16); }
  static u64& value(Page& p) { return *reinterpret_cast<u64*>(p.data + 8); }

  void iterateChildSwips(Page& p, const std::function<void(Swip&)>& fn) override {
    if (kind(p) != KIND_ROOT) return;
    for (u64 i = 0; i < count(p); i++) fn(swips(p)[i]);
  }
  ParentSwipHandler findParent(BufferFrame& bf) override {
    if (&bf == root) return {};
    Guard g = Guard::optimistic(root->header.latch);
    for (u64 i = 0; i < count(root->page); i++) {
      Swip& s = swips(root->page)[i];
      if (s.isHot() && s.bf() == &bf) {
        g.recheck();
        return {root, &s, g.version()};
      }
    }
    g.recheck();
    throw OLCRestart{};
  }

  u64 read(BufferManager& bm, u64 i) {
    for (;;) {
      try {
        Guard g = Guard::optimistic(root->header.latch);
        BufferFrame& c = bm.resolveSwip(g, swips(root->page)[i]);
        Guard cg = Guard::optimistic(c.header.latch);
        g.recheck();  // 锁耦合：拿到子节点锁后校验父节点，确保 c 仍是该 swip 指向的页
        u64 v = value(c.page);
        cg.recheck();
        return v;
      } catch (OLCRestart&) {
        std::this_thread::yield();
      }
    }
  }
};

struct Fixture {
  PageFile file{"t_bm.db", true};
  BufferManager bm;
  ArrayTree tree;
  explicit Fixture(u64 frames, u64 n) : bm(file, frames) {
    bm.registerDataStructure(0, &tree);
    BufferFrame& r = bm.allocatePage(0);
    ArrayTree::kind(r.page) = KIND_ROOT;
    tree.root = &r;
    r.header.latch.unlockExclusive();
    for (u64 i = 0; i < n; i++) {
      BufferFrame& c = bm.allocatePage(0);
      ArrayTree::kind(c.page) = KIND_LEAF;
      ArrayTree::value(c.page) = i * 10;
      Guard rg = Guard::exclusive(r.header.latch);
      ArrayTree::swips(r.page)[i] = Swip(&c);
      ArrayTree::count(r.page) = i + 1;
      r.markDirty(0);
      c.header.latch.unlockExclusive();
    }
  }
};

}  // namespace

TEST(all_in_memory_no_io) {
  Fixture f(64, 20);
  for (u64 i = 0; i < 20; i++) CHECK_EQ(f.tree.read(f.bm, i), i * 10);
  CHECK_EQ(f.bm.stats().reads, 0u);
  CHECK_EQ(f.bm.stats().evicted, 0u);
}

TEST(eviction_and_reload) {
  Fixture f(16, 200);  // 200 个叶子，只有 16 个帧：必然发生大量换出
  auto s = f.bm.stats();
  CHECK(s.evicted > 150);
  CHECK(s.writes > 150);  // 新页是脏的，换出时必须写回
  for (u64 i = 0; i < 200; i++) CHECK_EQ(f.tree.read(f.bm, i), i * 10);
  CHECK(f.bm.stats().reads > 150);
  // 根节点始终驻留（findParent 返回空），所以总能被访问
  CHECK(f.tree.root->header.state.load() == FrameState::HOT);
}

TEST(cooling_stage_rescues) {
  Fixture f(16, 200);
  // 反复访问冷却中的页：有一部分会命中冷却表而不是触发 IO
  for (int r = 0; r < 5; r++)
    for (u64 i = 0; i < 200; i++) f.tree.read(f.bm, i);
  CHECK(f.bm.stats().cooled > 0);
  CHECK(f.bm.stats().rescued > 0);
}

TEST(unswizzled_on_disk) {
  Fixture f(16, 30);
  f.bm.writeBackAll();
  Page p;
  f.file.readPage(f.tree.root->header.pid, p);
  for (u64 i = 0; i < 30; i++) CHECK(ArrayTree::swips(p)[i].isCold());  // 磁盘上只有 PID
}

TEST(concurrent_readers_with_eviction) {
  Fixture f(16, 300);
  std::atomic<bool> bad{false};
  std::vector<std::thread> ts;
  for (int t = 0; t < 4; t++)
    ts.emplace_back([&, t] {
      std::mt19937 rng(t);
      for (int k = 0; k < 3000; k++) {
        u64 i = rng() % 300;
        if (f.tree.read(f.bm, i) != i * 10) bad = true;
      }
    });
  for (auto& t : ts) t.join();
  CHECK(!bad);
}

TEST_MAIN
