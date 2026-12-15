// A faithful copy of eco native's search (runtime/src/allocator/StringOps.hpp forEachUnitMatch,
// StringOps.cpp IsaAvx2 + scanBody), timed per needle on the benchmark inputs.
#include <immintrin.h>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <algorithm>
using u8 = uint8_t; using u16 = uint16_t; using u64 = uint64_t; using i64 = int64_t;
constexpr size_t kBlock = 64;
#define T __attribute__((target("avx2,bmi,bmi2,popcnt")))
template <bool One> T static u64 cand(const u8* h, size_t off, u16 first, u16 last) {
  const __m256i f = _mm256_set1_epi8((char)first), l = _mm256_set1_epi8((char)last); u64 m = 0;
  for (unsigned j = 0; j < 2; ++j) {
    __m256i c = _mm256_cmpeq_epi8(_mm256_loadu_si256((const __m256i*)(h + 32 * j)), f);
    if constexpr (!One) c = _mm256_and_si256(c, _mm256_cmpeq_epi8(_mm256_loadu_si256((const __m256i*)(h + off + 32 * j)), l));
    m |= (u64)(uint32_t)_mm256_movemask_epi8(c) << (32 * j);
  }
  return m;
}
template <bool One> T static u64 cand(const u16* h, size_t off, u16 first, u16 last) {
  const __m256i f = _mm256_set1_epi16((short)first), l = _mm256_set1_epi16((short)last); u64 m = 0;
  for (unsigned j = 0; j < 2; ++j) {
    const u16* p = h + 32 * j;
    __m256i c0 = _mm256_cmpeq_epi16(_mm256_loadu_si256((const __m256i*)p), f);
    __m256i c1 = _mm256_cmpeq_epi16(_mm256_loadu_si256((const __m256i*)(p + 16)), f);
    if constexpr (!One) {
      c0 = _mm256_and_si256(c0, _mm256_cmpeq_epi16(_mm256_loadu_si256((const __m256i*)(p + off)), l));
      c1 = _mm256_and_si256(c1, _mm256_cmpeq_epi16(_mm256_loadu_si256((const __m256i*)(p + off + 16)), l));
    }
    const __m256i pk = _mm256_permute4x64_epi64(_mm256_packs_epi16(c0, c1), 0xD8);
    m |= (u64)(uint32_t)_mm256_movemask_epi8(pk) << (32 * j);
  }
  return m;
}
template <bool One, class Hu> T __attribute__((noinline)) size_t scan(const Hu* h, size_t i, size_t lastStart, size_t off, u16 first, u16 last, u64* mask) {
  while (i + kBlock - 1 <= lastStart) { u64 m = cand<One>(h + i, off, first, last); if (m) { *mask = m; return i; } i += kBlock; }
  *mask = 0; return i;
}
template <class A, class B> bool unitsEqual(const A* a, const B* b, size_t n) {
  if constexpr (sizeof(A) == sizeof(B)) return memcmp(a, b, n * sizeof(A)) == 0;
  else { for (size_t i = 0; i < n; ++i) if ((u16)a[i] != (u16)b[i]) return false; return true; }
}
template <class H, class N, class F> void forEach(const H* h, size_t hn, const N* nd, size_t nn, F&& onMatch) {
  if (nn == 0 || nn > hn) return;
  const size_t step = nn; const u16 first = nd[0], lastUnit = nd[nn - 1];
  if constexpr (sizeof(H) == 1) if (first >= 0x80 || lastUnit >= 0x80) return;
  const size_t off = nn - 1, lastStart = hn - nn;
  auto mid = [&](size_t p) { return nn <= 2 || unitsEqual(h + p + 1, nd + 1, nn - 2); };
  size_t i = 0, next = 0;
  if (lastStart + 1 >= kBlock) {
    for (;;) {
      u64 m = 0; size_t base = nn == 1 ? scan<true>(h, i, lastStart, off, first, lastUnit, &m) : scan<false>(h, i, lastStart, off, first, lastUnit, &m);
      if (m == 0) { i = base; break; }
      i = base + kBlock;
      while (m) { size_t p = base + __builtin_ctzll(m); m &= m - 1; if (p < next || !mid(p)) continue; if (!onMatch(p)) return; next = p + step; }
      if (next > i) i = next;
    }
  }
  for (i = std::max(i, next); i <= lastStart; ++i) {
    if ((u16)h[i] != first || (u16)h[i + off] != lastUnit || !mid(i)) continue;
    if (!onMatch(i)) return; i += step - 1;
  }
}
static std::string text() {
  std::string filler; for (int i = 0; i < 512; i++) filler += "abcdefgh";
  std::string t; char buf[16];
  for (int i = 0; i < 256; i++) { t.append(filler, 0, 4080); snprintf(buf, sizeof buf, "|%06d|", i); t += buf; t += (i % 7 == 3) ? "<b>x</b>" : "ooooooo."; }
  return t;
}
volatile size_t sink;
template <class Fn> double timeit(Fn f) {
  using C = std::chrono::steady_clock;
  for (int i = 0; i < 2000; i++) sink += f();
  std::vector<double> r;
  for (int b = 0; b < 9; b++) { auto a = C::now(); int n = 2000; for (int i = 0; i < n; i++) sink += f(); r.push_back(std::chrono::duration<double, std::nano>(C::now() - a).count() / n); }
  std::sort(r.begin(), r.end()); return r[4];
}
int main() {
  std::string t = text();
  std::vector<u8> b(t.begin(), t.end());
  std::vector<u16> w(t.begin(), t.end()); w.push_back(0xE9);
  const char* cn[] = {"|000001|", "|000255|", "|999999|", "abcdefghabcdefghZ"};
  const char* in[] = {"|", "<b>", "o.", "</b>abcd"};
  for (int form = 0; form < 2; form++) {
    const char* fname = form ? "utf8" : "flat";
    double tot = 0;
    for (auto nd : cn) {
      size_t nn = strlen(nd);
      double ns = timeit([&] { bool found = false; auto cb = [&](size_t) { found = true; return false; };
        if (form) forEach(b.data(), b.size(), (const u8*)nd, nn, cb); else forEach(w.data(), w.size(), (const u8*)nd, nn, cb); return (size_t)found; });
      tot += ns; printf("contains %-5s %-18s %10.0f ns\n", fname, nd, ns);
    }
    printf("contains %-5s ROUND              %10.0f ns\n", fname, tot); tot = 0;
    for (auto nd : in) {
      size_t nn = strlen(nd); std::vector<i64> v; v.reserve(1024);
      double ns = timeit([&] { v.clear(); auto cb = [&](size_t i) { v.push_back((i64)i); return true; };
        if (form) forEach(b.data(), b.size(), (const u8*)nd, nn, cb); else forEach(w.data(), w.size(), (const u8*)nd, nn, cb); return v.size(); });
      tot += ns; printf("indexes  %-5s %-18s %10.0f ns  (%zu hits)\n", fname, nd, ns, v.size());
    }
    printf("indexes  %-5s ROUND              %10.0f ns (search only, no list)\n", fname, tot);
  }
}
