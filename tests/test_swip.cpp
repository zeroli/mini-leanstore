#include <memory>

#include "buffer/buffer_frame.hpp"
#include "test_framework.hpp"

using namespace leanstore;

TEST(default_swip_is_cold_invalid) {
  Swip s;
  CHECK(s.isCold());
  CHECK_EQ(s.pid(), INVALID_PID & ~Swip::COLD_BIT);
}

TEST(cold_swip_roundtrip) {
  Swip s = Swip::fromPid(12345);
  CHECK(s.isCold());
  CHECK(!s.isHot());
  CHECK_EQ(s.pid(), 12345u);
}

TEST(hot_swip_roundtrip) {
  auto bf = std::make_unique<BufferFrame>();
  Swip s(bf.get());
  CHECK(s.isHot());
  CHECK(s.bf() == bf.get());
  s.setCold(9);  // 反混写
  CHECK(s.isCold());
  CHECK_EQ(s.pid(), 9u);
}

TEST(frame_layout) {
  auto bf = std::make_unique<BufferFrame>();
  CHECK_EQ(reinterpret_cast<u64>(&bf->page) % 512, 0u);
  CHECK(bf->header.state.load() == FrameState::FREE);
  CHECK(!bf->isDirty());
  bf->markDirty(5);
  CHECK(bf->isDirty());
  CHECK_EQ(bf->page.gsn, 5u);
  bf->markDirty(3);  // GSN 只增不减
  CHECK_EQ(bf->page.gsn, 5u);
}

TEST_MAIN
