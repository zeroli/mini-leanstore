#include "btree/btree_node.hpp"

#include <algorithm>
#include <stdexcept>

namespace leanstore {

void BTreeNode::init(bool leaf, Fence lower, Fence upperFence) {
  std::memset(static_cast<void*>(this), 0, HEADER_SIZE);
  isLeaf = leaf;
  dataOffset = NODE_SIZE;
  upper = Swip();
  lowerInf = lower.inf;
  upperInf = upperFence.inf;
  if (!lower.inf) {
    lowerLen = static_cast<u16>(lower.key.size());
    lowerOff = storeBytes(lower.key.data(), lowerLen, nullptr, 0);
  }
  if (!upperFence.inf) {
    upperLen = static_cast<u16>(upperFence.key.size());
    upperOff = storeBytes(upperFence.key.data(), upperLen, nullptr, 0);
  }
}

// åœ¨å †é¡¶åˆ†é… align8(alen+blen) å­—èŠ‚ï¼Œä¾æ¬¡å†™å…¥ aã€bï¼Œè¿”å›žåç§»ã€‚
u16 BTreeNode::storeBytes(const void* a, u32 alen, const void* b, u32 blen) {
  u32 sz = align8(alen + blen);
  dataOffset = static_cast<u16>(dataOffset - sz);
  spaceUsed = static_cast<u16>(spaceUsed + sz);
  if (alen) std::memcpy(ptr() + dataOffset, a, alen);
  if (blen) std::memcpy(ptr() + dataOffset + alen, b, blen);
  return dataOffset;
}

u16 BTreeNode::lowerBound(std::string_view k, bool* found) const {
  u16 lo = 0, hi = count;
  while (lo < hi) {
    u16 mid = static_cast<u16>((lo + hi) / 2);
    int c = key(mid).compare(k);
    if (c < 0) {
      lo = mid + 1;
    } else if (c > 0) {
      hi = mid;
    } else {
      if (found) *found = true;
      return mid;
    }
  }
  if (found) *found = false;
  return lo;
}

u16 BTreeNode::upperBound(std::string_view k) const {
  bool found = false;
  u16 pos = lowerBound(k, &found);
  return found ? pos + 1 : pos;
}

void BTreeNode::insert(std::string_view k, const void* pl, u32 plLen) {
  if (!hasSpaceFor(static_cast<u32>(k.size()), plLen)) throw std::logic_error("èŠ‚ç‚¹ç©ºé—´ä¸è¶³");
  if (freeSpace() < spaceNeeded(static_cast<u32>(k.size()), plLen)) compact();
  u16 pos = lowerBound(k);
  std::memmove(slots() + pos + 1, slots() + pos, sizeof(Slot) * (count - pos));
  u16 off = storeBytes(pl, plLen, k.data(), static_cast<u32>(k.size()));
  slots()[pos] = Slot{off, static_cast<u16>(k.size()), static_cast<u16>(plLen), 0};
  count++;
}

void BTreeNode::removeSlot(u16 i) {
  const Slot& s = slots()[i];
  spaceUsed = static_cast<u16>(spaceUsed - entrySize(s.keyLen, s.payloadLen));
  std::memmove(slots() + i, slots() + i + 1, sizeof(Slot) * (count - i - 1));
  count--;
}

void BTreeNode::copyEntryFrom(const BTreeNode& src, u16 i) {
  const Slot& s = src.slots()[i];
  u16 off = storeBytes(src.ptr() + s.offset, s.payloadLen, src.ptr() + s.offset + s.payloadLen, s.keyLen);
  slots()[count] = Slot{off, s.keyLen, s.payloadLen, 0};
  count++;
}

// åŽ‹ç¼©ï¼šåˆ é™¤ç•™ä¸‹çš„ç©ºæ´žåªæœ‰åœ¨é‡å»ºå †æ—¶æ‰èƒ½å›žæ”¶ã€‚
void BTreeNode::compact() {
  alignas(8) u8 buf[NODE_SIZE];
  BTreeNode& tmp = *reinterpret_cast<BTreeNode*>(buf);
  tmp.init(isLeaf, lowerFence(), upperFence());
  for (u16 i = 0; i < count; i++) tmp.copyEntryFrom(*this, i);
  tmp.upper = upper;
  std::memcpy(static_cast<void*>(this), buf, NODE_SIZE);
}

u16 BTreeNode::findSeparatorSlot() const {
  if (count < 2) throw std::logic_error("æ¡ç›®å¤ªå°‘ï¼Œæ— æ³•åˆ†è£‚");
  u32 total = 0;
  for (u16 i = 0; i < count; i++) total += entrySize(slots()[i].keyLen, slots()[i].payloadLen) + sizeof(Slot);
  u32 acc = 0;
  for (u16 i = 0; i < count; i++) {
    acc += entrySize(slots()[i].keyLen, slots()[i].payloadLen) + sizeof(Slot);
    if (acc >= total / 2) {
      // å¶å­ï¼šsep å¿…é¡» < count-1ï¼Œä¿è¯å³åŠéžç©ºï¼›å†…éƒ¨ï¼šsep çš„å­èŠ‚ç‚¹è¿›å…¥ left.upperï¼Œå³åŠåŒæ ·ä¸èƒ½ä¸ºç©ºã€‚
      return static_cast<u16>(std::min<u32>(i, count - 2));
    }
  }
  return static_cast<u16>(count - 2);
}

void BTreeNode::split(BTreeNode& left, u16 sep) {
  std::string sepKey(key(sep));
  std::string lowerCopy, upperCopy;
  Fence lf = lowerFence(), uf = upperFence();
  if (!lf.inf) lowerCopy.assign(lf.key);
  if (!uf.inf) upperCopy.assign(uf.key);
  Fence lower = lf.inf ? Fence::infinity() : Fence::of(lowerCopy);
  Fence upperF = uf.inf ? Fence::infinity() : Fence::of(upperCopy);

  left.init(isLeaf, lower, Fence::of(sepKey));
  alignas(8) u8 buf[NODE_SIZE];
  BTreeNode& right = *reinterpret_cast<BTreeNode*>(buf);
  right.init(isLeaf, Fence::of(sepKey), upperF);

  if (isLeaf) {
    for (u16 i = 0; i <= sep; i++) left.copyEntryFrom(*this, i);
  } else {
    for (u16 i = 0; i < sep; i++) left.copyEntryFrom(*this, i);
    left.upper = child(sep);
  }
  for (u16 i = sep + 1; i < count; i++) right.copyEntryFrom(*this, i);
  right.upper = upper;
  std::memcpy(static_cast<void*>(this), buf, NODE_SIZE);
}

}  // namespace leanstore
