// 简易基准：用法 bench [线程数] [每线程操作数] [缓冲帧数]
// 先并发随机插入，再并发随机查找，打印吞吐与缓冲池统计。
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "leanstore.hpp"

using namespace leanstore;

int main(int argc, char** argv) {
  unsigned T = argc > 1 ? std::atoi(argv[1]) : 4;
  unsigned N = argc > 2 ? std::atoi(argv[2]) : 20000;
  u64 frames = argc > 3 ? std::atoll(argv[3]) : 512;
  LeanStore db("bench", StoreOptions{frames, true});
  BTree& tree = db.tree(0);
  auto keyOf = [](u64 x) {
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(x));
    return std::string(buf);
  };
  auto run = [&](const char* name, auto fn) {
    auto s = std::chrono::steady_clock::now();
    std::vector<std::thread> ths;
    for (unsigned t = 0; t < T; t++) ths.emplace_back(fn, t);
    for (auto& th : ths) th.join();
    double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - s).count();
    BufferStats st = db.bufferManager().stats();
    std::printf("%-7s %10.0f ops/s | reads=%llu writes=%llu cooled=%llu rescued=%llu evicted=%llu\n",
                name, T * N / sec, (unsigned long long)st.reads, (unsigned long long)st.writes,
                (unsigned long long)st.cooled, (unsigned long long)st.rescued,
                (unsigned long long)st.evicted);
  };
  run("insert", [&](unsigned t) {
    std::mt19937_64 rng(t);
    std::string val(100, 'v');
    for (unsigned i = 0; i < N; i++) tree.insert(keyOf(rng()), val);
  });
  run("lookup", [&](unsigned t) {
    std::mt19937_64 rng(t);
    std::string v;
    for (unsigned i = 0; i < N; i++) tree.lookup(keyOf(rng()), v);
  });
  return 0;
}
