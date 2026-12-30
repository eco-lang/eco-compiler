//===- eco_jemalloc_musl.cpp - jemalloc's options and musl's allocator names -===//
//
// This file makes jemalloc the C allocator, the one behind `malloc` and `free`,
// of a host tool, such as `eco` or `eco-run`, that is linked statically against
// musl. The CMake function `eco_link_musl_memfuncs_and_allocator` adds it to a
// tool, together with the whole jemalloc archive, when the option
// ECO_MUSL_ECO_ALLOCATOR is `jemalloc`, its default. The executables that eco
// builds do not get it: in the static musl build they use mimalloc.
//
// jemalloc is the default because lowering MLIR allocates heavily, and frees on
// some threads blocks that others allocated. mimalloc can keep such a block
// until the thread that allocated it collects it, which an idle thread may be
// slow to do. jemalloc does not wait for that thread.
//
// This file supplies two things that jemalloc's archive does not.
//
// The first is `malloc_conf`, the options jemalloc starts with. The archive has
// only a weak, null definition of it.
//
// The second is a set of four functions. Besides `malloc` and its relatives,
// musl has internal names for its allocator, such as `__libc_malloc`, and some
// of musl's own code calls those. jemalloc defines them only when it is
// compiled against glibc. Left undefined here, they would make the linker take
// musl's allocator out of `libc.a`, and the process would run two C allocators,
// with the danger that a block from one is freed by the other. Defined here,
// they pass each call on to jemalloc.
//
// For that to work, this file and jemalloc must come before `libc.a` on the
// link line. After each link, cmake/CheckNoMuslMalloc.cmake fails the build if
// a part of musl's allocator was taken from `libc.a`.
//
//===----------------------------------------------------------------------===//

#include <cstddef>
#include <cstdlib>

extern "C" {

/// The options jemalloc reads when it initialises itself, in its `name:value`
/// syntax. `eco-boot.cpp` sets the same ones when it is built with jemalloc.
///
/// Together they return freed memory to the system soon. Unused dirty pages,
/// those that still occupy memory, are purged by background threads, gradually
/// over about a second. Pages of very large blocks have an arena of their own,
/// one of the separate pools jemalloc allocates from, which it purges at once.
/// The muzzy state, in which the system may reclaim a page but need not, is
/// skipped. An option also given in the environment variable `MALLOC_CONF`, or
/// in the name that the symbolic link `/etc/malloc.conf` points to, overrides
/// the one here.
const char *malloc_conf = "background_thread:true,dirty_decay_ms:1000,muzzy_decay_ms:0";

/// Allocates `n` bytes with jemalloc, as `malloc` does. Returns null on failure.
/// The block is valid until it is freed, or successfully resized, by `free`,
/// `realloc` or their `__libc_` forms, which are interchangeable.
void *__libc_malloc(size_t n) { return std::malloc(n); }
/// Allocates a zeroed array of `m` elements of `n` bytes with jemalloc, as
/// `calloc` does. Returns null on failure. The block is released like one from
/// `__libc_malloc`.
void *__libc_calloc(size_t m, size_t n) { return std::calloc(m, n); }
/// Resizes the block `p` to `n` bytes with jemalloc, as `realloc` does, and
/// returns its new address, after which `p` must not be used. On failure it
/// returns null and `p` stays valid. A null `p` asks for a new block; any other
/// must come from jemalloc. `n` should not be 0 for a block that exists: what
/// happens then, and what null means, depends on jemalloc's `zero_realloc`
/// option.
void *__libc_realloc(void *p, size_t n) { return std::realloc(p, n); }
/// Frees the block `p` with jemalloc, as `free` does. `p` must be null or come
/// from jemalloc.
void __libc_free(void *p) { std::free(p); }

}  // extern "C"
