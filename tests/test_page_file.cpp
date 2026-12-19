#include <cstring>

#include "storage/page_file.hpp"
#include "test_framework.hpp"

using namespace leanstore;

static Page makePage(u64 gsn, u8 fill) {
  Page p;
  p.clear();
  p.gsn = gsn;
  p.magic = PAGE_MAGIC;
  std::memset(p.data, fill, sizeof(p.data));
  return p;
}

TEST(write_then_read) {
  PageFile f("t_pagefile.db", true);
  Page a = makePage(7, 0xAB);
  f.writePage(3, a);
  CHECK_EQ(f.numPages(), 4u);  // 写第 3 页会把文件扩展到 4 页
  Page b;
  f.readPage(3, b);
  CHECK_EQ(b.gsn, 7u);
  CHECK_EQ(b.magic, PAGE_MAGIC);
  CHECK(std::memcmp(a.data, b.data, sizeof(a.data)) == 0);
}

TEST(read_beyond_eof_returns_zero_page) {
  PageFile f("t_pagefile.db", true);
  Page b = makePage(1, 0xFF);
  f.readPage(100, b);
  CHECK_EQ(b.gsn, 0u);
  CHECK_EQ(b.magic, 0u);
  CHECK_EQ(b.data[10], 0);
}

TEST(reopen_keeps_content) {
  {
    PageFile f("t_pagefile.db", true);
    f.writePage(1, makePage(42, 0x11));
    f.sync();
  }
  PageFile f("t_pagefile.db", false);
  Page b;
  f.readPage(1, b);
  CHECK_EQ(b.gsn, 42u);
  CHECK_EQ(b.data[0], 0x11);
  CHECK_EQ(f.readCount(), 1u);
}

TEST_MAIN
