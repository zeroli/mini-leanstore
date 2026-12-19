#include "btree/btree.hpp"

#include <stdexcept>
#include <thread>
#include <vector>

namespace leanstore {

BTree::BTree(BufferManager& bm, u32 dtId) : bm_(bm), dtId_(dtId) {
  BufferFrame& bf = bm_.allocatePage(dtId_);
  node(&bf)->init(true, Fence::infinity(), Fence::infinity());
  root_ = Swip(&bf);
  bf.header.latch.unlockExclusive();
  bm_.registerDataStructure(dtId_, this);
}

BTree::BTree(BufferManager& bm, u32 dtId, PID rootPid) : bm_(bm), dtId_(dtId) {
  root_ = Swip(&bm_.loadRoot(rootPid));
  bm_.registerDataStructure(dtId_, this);
}

PID BTree::rootPid() {
  Guard g = Guard::shared(metaLatch_);
  return root_.bf()->header.pid;
}

u32 BTree::height() {
  for (;;) {
    try {
      Guard pg = Guard::optimistic(metaLatch_);
      BufferFrame* bf = root_.bf();
      Guard g = Guard::optimistic(bf->header.latch);
      pg.recheck();
      u32 h = 1;
      while (!node(bf)->isLeaf) {
        BufferFrame* c = &bm_.resolveSwip(g, node(bf)->childAt(0));
        Guard cg = Guard::optimistic(c->header.latch);
        g.recheck();
        g = std::move(cg);
        bf = c;
        h++;
      }
      g.recheck();
      return h;
    } catch (OLCRestart&) {
      std::this_thread::yield();
    }
  }
}

void BTree::descend(std::string_view key, bool strict, Guard& pg, Guard& g, BufferFrame*& bf,
                    BufferFrame*& parentBf, BufferFrame* stopAt) {
  pg = Guard::optimistic(metaLatch_);
  bf = root_.bf();
  parentBf = nullptr;
  g = Guard::optimistic(bf->header.latch);
  pg.recheck();
  for (;;) {
    BTreeNode* n = node(bf);
    bool leaf = n->isLeaf;
    g.recheck();  // 先确认读到的 isLeaf 可信
    if (leaf || bf == stopAt) break;
    u16 idx = strict ? n->upperBound(key) : n->lowerBound(key);
    g.recheck();
    BufferFrame* child = &bm_.resolveSwip(g, n->childAt(idx));
    Guard cg = Guard::optimistic(child->header.latch);
    g.recheck();  // 锁耦合：确认父节点在我们拿到子节点锁之前没有变化
    pg = std::move(g);
    g = std::move(cg);
    parentBf = bf;
    bf = child;
  }
}

bool BTree::lookup(std::string_view key, std::string& valueOut) {
  for (;;) {
    try {
      Guard pg, g;
      BufferFrame *bf, *parentBf;
      descend(key, false, pg, g, bf, parentBf);
      BTreeNode* n = node(bf);
      bool found = false;
      u16 pos = n->lowerBound(key, &found);
      if (found) {
        std::string_view v = n->value(pos);
        valueOut.assign(v.data(), v.size());
      }
      g.recheck();  // 只有校验通过，拷贝出的值才可信
      return found;
    } catch (OLCRestart&) {
      std::this_thread::yield();
    }
  }
}

void BTree::insert(std::string_view key, std::string_view value) {
  if (key.size() > MAX_KEY_SIZE || value.size() > MAX_VALUE_SIZE) throw std::invalid_argument("键或值过长");
  u32 kl = static_cast<u32>(key.size()), vl = static_cast<u32>(value.size());
  for (;;) {
    try {
      Guard pg, g;
      BufferFrame *bf, *parentBf;
      descend(key, false, pg, g, bf, parentBf);
      pg = Guard();
      g.toExclusive();
      BTreeNode* n = node(bf);
      bool found = false;
      u16 pos = n->lowerBound(key, &found);
      if (found && n->slots()[pos].payloadLen == vl) {
        std::memcpy(n->payload(pos), value.data(), vl);  // 等长覆盖：原地修改
        logChanges({bf}, false);
        return;
      }
      u32 freed = found ? BTreeNode::spaceNeeded(kl, n->slots()[pos].payloadLen) : 0;
      if (BTreeNode::spaceNeeded(kl, vl) <= n->freeSpaceAfterCompaction() + freed) {
        if (found) n->removeSlot(pos);
        n->insert(key, value.data(), vl);
        logChanges({bf}, false);
        return;
      }
      g.unlock();
      trySplit(bf, key);
    } catch (OLCRestart&) {
      std::this_thread::yield();
    }
  }
}

bool BTree::remove(std::string_view key) {
  for (;;) {
    try {
      Guard pg, g;
      BufferFrame *bf, *parentBf;
      descend(key, false, pg, g, bf, parentBf);
      pg = Guard();
      BTreeNode* n = node(bf);
      bool found = false;
      u16 pos = n->lowerBound(key, &found);
      g.recheck();
      if (!found) return false;
      g.toExclusive();  // 版本未变 ⇒ pos 仍然有效
      n->removeSlot(pos);
      logChanges({bf}, false);
      return true;
    } catch (OLCRestart&) {
      std::this_thread::yield();
    }
  }
}

void BTree::scanAsc(std::string_view start,
                    const std::function<bool(std::string_view, std::string_view)>& fn) {
  std::string cur(start);
  bool strict = false;  // 第一次找 >= start；之后找 > 上一个叶子的 upperFence
  std::vector<std::pair<std::string, std::string>> batch;
  for (;;) {
    std::string nextKey;
    bool hasNext = false;
    for (;;) {
      try {
        batch.clear();
        Guard pg, g;
        BufferFrame *bf, *parentBf;
        descend(cur, strict, pg, g, bf, parentBf);
        pg = Guard();
        BTreeNode* n = node(bf);
        u16 pos = strict ? n->upperBound(cur) : n->lowerBound(cur);
        u16 cnt = n->count;
        g.recheck();
        for (u16 i = pos; i < cnt; i++) batch.emplace_back(n->key(i), n->value(i));
        Fence uf = n->upperFence();
        hasNext = !uf.inf;
        nextKey.assign(uf.key);
        g.recheck();
        break;
      } catch (OLCRestart&) {
        std::this_thread::yield();
      }
    }
    for (auto& kv : batch)
      if (!fn(kv.first, kv.second)) return;
    if (!hasNext) return;
    cur = std::move(nextKey);
    strict = true;
  }
}

void BTree::trySplit(BufferFrame* target, std::string_view key) {
  Guard pg, g;
  BufferFrame *bf, *parentBf;
  descend(key, false, pg, g, bf, parentBf, target);
  if (bf != target) return;  // 目标已不在路径上（被别的线程分裂过了），交给调用者重试
  BTreeNode* n = node(target);
  u16 count = n->count;
  g.recheck();
  if (count < 2) return;
  u16 sep = n->findSeparatorSlot();
  std::string sepKey = n->separatorKey(sep);
  g.recheck();

  if (parentBf) {
    BTreeNode* p = node(parentBf);
    bool fits = p->hasSpaceFor(static_cast<u32>(sepKey.size()), sizeof(Swip));
    pg.recheck();
    if (!fits) {
      // 父节点也满了：先释放锁、自顶向下分裂父节点，再由调用者重试。
      g = Guard();
      pg = Guard();
      trySplit(parentBf, key);
      return;
    }
  }

  // 关键：先在只持有乐观锁的情况下分配新页，再升级为排他锁。
  // 若在持有父节点排他锁时分配，而缓冲池恰好被该父节点的子节点占满，换出算法将无法反混写
  // 任何子节点（需要锁父节点），导致缓冲池“耗尽”。升级失败时 NewPage 析构会把页还给缓冲池。
  NewPage left(bm_, bm_.allocatePage(dtId_));
  NewPage newRoot(bm_, parentBf ? nullptr : &bm_.allocatePage(dtId_));
  pg.toExclusive();  // 版本校验通过 ⇒ 之前乐观读到的 sep、父节点空间等仍然有效
  g.toExclusive();

  n->split(*node(left.bf), sep);
  if (!parentBf) {
    // 根分裂：新建根，树长高一层。pg 此时守护的是 metaLatch_。
    BTreeNode* r = node(newRoot.bf);
    r->init(false, Fence::infinity(), Fence::infinity());
    r->insertChild(sepKey, Swip(left.bf));
    r->upper = Swip(target);
    root_ = Swip(newRoot.bf);
    logChanges({target, left.bf, newRoot.bf}, true);
  } else {
    node(parentBf)->insertChild(sepKey, Swip(left.bf));
    logChanges({target, left.bf, parentBf}, false);
  }
  left.commit();
  newRoot.commit();
}

void BTree::appendRootImage(std::vector<WalRecord>& batch) {
  Guard mg = Guard::exclusive(metaLatch_);
  BufferFrame* r = root_.bf();
  Guard g = Guard::exclusive(r->header.latch);
  r->markDirty(wal_ ? wal_->nextGsn() : r->page.gsn + 1);
  batch.push_back(WalRecord{r->header.pid, r->page});
  iterateChildSwips(batch.back().image, [](Swip& s) {
    if (s.isHot()) s.setCold(s.bf()->header.pid);
  });
}

void BTree::logChanges(std::initializer_list<BufferFrame*> frames, bool rootChanged) {
  if (!wal_) {
    for (BufferFrame* bf : frames) bf->markDirty(bf->page.gsn + 1);
    return;
  }
  std::vector<WalRecord> batch;
  batch.reserve(frames.size() + 1);
  for (BufferFrame* bf : frames) {
    bf->markDirty(wal_->nextGsn());
    batch.push_back(WalRecord{bf->header.pid, bf->page});
    // 日志里同样不能出现内存指针：热子节点的 PID 是稳定的（要冷却它必须先锁住本页，而本页正被我们锁着）。
    iterateChildSwips(batch.back().image, [](Swip& s) {
      if (s.isHot()) s.setCold(s.bf()->header.pid);
    });
  }
  if (rootChanged && rootHook_) rootHook_(dtId_, root_.bf()->header.pid, batch);
  wal_->commit(batch);
}

void BTree::iterateChildSwips(Page& page, const std::function<void(Swip&)>& fn) {
  BTreeNode* n = BTreeNode::fromPage(page);
  if (n->isLeaf) return;
  for (u16 i = 0; i < n->count; i++) fn(n->child(i));
  fn(n->upper);
}

// 按目标节点的 upperFence 从根往下找：每一层选择第一个 >= fence 的分隔键，
// 在父节点那一层分隔键恰好等于 fence；fence 为 +∞ 时始终走最右子节点 upper。
// 调用者已排他锁住 bf，所以这里直接读取 bf 的栅栏键，且绝不对 bf 加锁。
ParentSwipHandler BTree::findParent(BufferFrame& bf) {
  Guard mg = Guard::optimistic(metaLatch_);
  BufferFrame* cur = root_.bf();
  mg.recheck();
  if (cur == &bf) return {};
  Fence uf = node(&bf)->upperFence();
  std::string fence(uf.key);
  Guard g = Guard::optimistic(cur->header.latch);
  mg.recheck();
  for (;;) {
    BTreeNode* n = node(cur);
    bool leaf = n->isLeaf;
    g.recheck();
    if (leaf) throw OLCRestart{};
    u16 idx = uf.inf ? n->count : n->lowerBound(fence);
    g.recheck();
    Swip& s = n->childAt(idx);
    Swip copy = Swip::fromRaw(reinterpret_cast<volatile u64&>(s.raw));
    g.recheck();
    if (copy.isCold()) throw OLCRestart{};  // 热页的祖先必然是热的；读到冷 swip 说明路径已变
    if (copy.bf() == &bf) return {cur, &s, g.version()};
    BufferFrame* child = copy.bf();
    Guard cg = Guard::optimistic(child->header.latch);
    g.recheck();
    g = std::move(cg);
    cur = child;
  }
}

}  // namespace leanstore
