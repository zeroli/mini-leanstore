#include <string>

#include "common/types.hpp"
#include "test_framework.hpp"

using namespace leanstore;

TEST(page_size_is_power_of_two) {
  CHECK(PAGE_SIZE >= 1024);
  CHECK_EQ(PAGE_SIZE & (PAGE_SIZE - 1), 0u);
}

TEST(meta_pid_reserved) {
  CHECK_EQ(META_PID, 0u);
  CHECK(INVALID_PID != META_PID);
}

TEST(version_string) { CHECK(std::string(versionString()).find("leanstore") != std::string::npos); }

TEST_MAIN
