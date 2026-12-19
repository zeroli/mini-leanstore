#pragma once
// 极简单元测试框架：不依赖第三方库。
// 用法：TEST(name) { CHECK(...); }，文件末尾写 TEST_MAIN。
#include <cstdio>
#include <exception>
#include <string>
#include <vector>

namespace mt {

struct TestCase {
  const char* name;
  void (*fn)();
};

inline std::vector<TestCase>& registry() {
  static std::vector<TestCase> r;
  return r;
}

struct Registrar {
  Registrar(const char* n, void (*f)()) { registry().push_back({n, f}); }
};

struct Failure {
  std::string msg;
};

inline int runAll(const char* filter = nullptr) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  int failed = 0;
  for (auto& t : registry()) {
    if (filter && std::string(t.name).find(filter) == std::string::npos) continue;
    try {
      t.fn();
      std::printf("[  OK  ] %s\n", t.name);
    } catch (const Failure& f) {
      std::printf("[ FAIL ] %s: %s\n", t.name, f.msg.c_str());
      failed++;
    } catch (const std::exception& e) {
      std::printf("[ FAIL ] %s: exception %s\n", t.name, e.what());
      failed++;
    }
  }
  std::printf("%zu tests, %d failed\n", registry().size(), failed);
  return failed ? 1 : 0;
}

}  // namespace mt

#define TEST(name)                              \
  static void name();                           \
  static mt::Registrar reg_##name(#name, name); \
  static void name()

#define CHECK(c)                                                                  \
  do {                                                                            \
    if (!(c))                                                                     \
      throw mt::Failure{std::string(__FILE__) + ":" + std::to_string(__LINE__) + \
                        ": CHECK(" #c ")"};                                       \
  } while (0)

#define CHECK_EQ(a, b) CHECK((a) == (b))

#define TEST_MAIN \
  int main(int argc, char** argv) { return mt::runAll(argc > 1 ? argv[1] : nullptr); }
