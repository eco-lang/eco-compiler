//===- eco_jemalloc_musl.cpp - jemalloc's settings and musl glue for eco --===//
//
// Linked into `eco` in the static musl build when ECO_MUSL_ECO_ALLOCATOR is
// `jemalloc` (the default; top-level CMakeLists.txt), next to jemalloc's
// whole archive. Not linked into the programs eco builds, which keep
// mimalloc.o.
//
// `malloc_conf`: jemalloc's options, read once at its first allocation, as
// eco-boot-native has them (eco-boot.cpp; benchmarks/lowering-mem-loop.md,
// M1): a background thread returns freed pages to the system, dirty pages
// after 1 s and muzzy pages at once. MALLOC_CONF still overrides them.
//
// `__libc_malloc` and the three others: musl's own code calls its allocator
// through these internal names in a few places. jemalloc defines them only on
// glibc (`#ifdef __GLIBC__` in its src/jemalloc.c), so without these
// definitions such a call would pull musl's mallocng out of libc.a and the
// process would run two allocators. Defined here, ahead of libc.a on the link
// line, they send those calls to jemalloc, and no musl allocator member is
// extracted; cmake/CheckNoMuslMalloc.cmake checks that after every
// link. mimalloc defines the same four for musl (MI_LIBC_MUSL).
//
//===----------------------------------------------------------------------===//

#include <cstddef>
#include <cstdlib>

extern "C" {

const char *malloc_conf = "background_thread:true,dirty_decay_ms:1000,muzzy_decay_ms:0";

void *__libc_malloc(size_t n) { return std::malloc(n); }
void *__libc_calloc(size_t m, size_t n) { return std::calloc(m, n); }
void *__libc_realloc(void *p, size_t n) { return std::realloc(p, n); }
void __libc_free(void *p) { std::free(p); }

}  // extern "C"
