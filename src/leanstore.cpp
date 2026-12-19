#include "leanstore.hpp"

#include <algorithm>
#include <stdexcept>

namespace leanstore {

namespace {
constexpr u64 META_MAGIC = 0x4D494E494C45414Eull;  // "MINILEAN"
}

LeanStore::LeanStore(const std::string& path, StoreOptions opts)
    : dbPath_(path + ".db"), walPath_(path + ".wal"), trees_(MAX_TREES) {
  static_assert(sizeof(Meta) <= sizeof(Page::data), "元数据页放不下");
  file_ = std::make_unique<PageFile>(dbPath_, opts.createNew);
  if (opts.createNew) WalManager(walPath_, true);  // 新建数据库：丢弃旧日志
  recover();
  wal_ = std::make_unique<WalManager>(walPath_, true);  // 恢复完成后日志已无用
  wal_->setGsn(std::max(meta().gsn, recovery_.maxGsn));
  PID nextPid = std::max({meta().nextPid, recovery_.maxPid + 1, file_->numPages(), PID(1)});
  bm_ = std::make_unique<BufferManager>(*file_, opts.bufferFrames, nextPid);
  bm_->setBeforeWriteHook([this](u64 gsn) { wal_->flushUntil(gsn); });
  for (u32 id = 0; id < MAX_TREES; id++) {
    if (meta().roots[id] == INVALID_PID) continue;
    trees_[id] = std::make_unique<BTree>(*bm_, id, meta().roots[id]);
    trees_[id]->enableWal(wal_.get(), [this](u32 dt, PID root, std::vector<WalRecord>& batch) {
      std::lock_guard<std::mutex> lk(metaMutex_);
      meta().roots[dt] = root;
      appendMeta_locked(batch);
    });
  }
}

LeanStore::~LeanStore() {
  if (!crashed_) checkpoint();
}

void LeanStore::recover() {
  file_->readPage(META_PID, metaPage_);
  // 重放 WAL：按 GSN 判断是否需要重做。数据文件中不存在的页（magic 为 0）一定需要重做。
  Page disk;
  recovery_ = WalManager::replay(walPath_, [&](const WalRecord& r) {
    file_->readPage(r.pid, disk);
    if (disk.magic == PAGE_MAGIC && disk.gsn >= r.image.gsn) return false;
    file_->writePage(r.pid, r.image);
    return true;
  });
  file_->sync();
  file_->readPage(META_PID, metaPage_);
  if (meta().magic != META_MAGIC) {  // 全新数据库
    metaPage_.clear();
    metaPage_.magic = PAGE_MAGIC;
    meta().magic = META_MAGIC;
    meta().nextPid = 1;
    for (auto& r : meta().roots) r = INVALID_PID;
  }
}

void LeanStore::appendMeta_locked(std::vector<WalRecord>& batch) {
  meta().nextPid = bm_->nextPid();
  metaPage_.gsn = wal_->nextGsn();
  meta().gsn = metaPage_.gsn;
  batch.push_back(WalRecord{META_PID, metaPage_});
}

bool LeanStore::hasTree(u32 id) {
  std::lock_guard<std::mutex> lk(metaMutex_);
  return id < MAX_TREES && trees_[id] != nullptr;
}

BTree& LeanStore::tree(u32 id) {
  if (id >= MAX_TREES) throw std::out_of_range("树编号超出范围");
  std::lock_guard<std::mutex> lk(metaMutex_);
  if (!trees_[id]) {
    auto t = std::make_unique<BTree>(*bm_, id);
    t->enableWal(wal_.get(), [this](u32 dt, PID r, std::vector<WalRecord>& b) {
      std::lock_guard<std::mutex> lk2(metaMutex_);
      meta().roots[dt] = r;
      appendMeta_locked(b);
    });
    // 新树的根页（空叶子）与元数据页作为一个批次写入 WAL。
    std::vector<WalRecord> batch;
    t->appendRootImage(batch);
    meta().roots[id] = t->rootPid();
    appendMeta_locked(batch);
    wal_->commit(batch);
    trees_[id] = std::move(t);
  }
  return *trees_[id];
}

void LeanStore::checkpoint() {
  bm_->writeBackAll();
  {
    std::lock_guard<std::mutex> lk(metaMutex_);
    meta().nextPid = bm_->nextPid();
    meta().gsn = wal_->currentGsn();
    metaPage_.gsn = meta().gsn;
    file_->writePage(META_PID, metaPage_);
  }
  file_->sync();
  wal_->truncate();
}

}  // namespace leanstore
