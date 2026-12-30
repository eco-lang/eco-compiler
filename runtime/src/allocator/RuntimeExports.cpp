//===- RuntimeExports.cpp - C-linkage runtime function implementations ----===//
//
// RuntimeExports.h describes the functions that it declares. Three other things about this file are worth knowing
// first.
//
// A few more C-linkage entry points are defined here with no declaration in any header. Generated code or a debugger
// can reach them by name.
//
// Several measurement censuses count events while a program runs, and report the counts when it exits. Environment
// variables switch them on: `ECO_CONS_SITES` counts cons allocations by call site; `ECO_CLOSURE_STATS` counts closure
// allocations; `ECO_DISPATCH_STATS` counts closure calls and the reasons for generic calls, and prints the counts by
// kind that instrumented code keeps; `ECO_CTOR_CENSUS_OUT` counts constructions by constructor site; and
// `ECO_BOX_CENSUS_OUT` counts boxed primitives. Each of the first three misses some events, which its banner names. The
// first three print to stderr, and the last two write to the file that the variable names, except that the box census
// writes nothing on Windows.
//
// The rest is the value printer behind the `eco_dbg_print*`, `eco_print_*` and `eco_value_to_string*` functions, more
// than 1,000 lines of it.
//
//===----------------------------------------------------------------------===//

#include "ValueHash.hpp"
#include "RuntimeExports.h"
#include "Allocator.hpp"
#include "Heap.hpp"
#include "GCStats.hpp"
#include "HeapHelpers.hpp"
#include "IntArith.hpp"
#include "PermanentSpace.hpp"
#include "Scopes.hpp"
#include "StringOps.hpp"
#include "ThreadLocalHeap.hpp"
#include "TypeInfo.hpp"
#include "TypeGraph.hpp"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#if !defined(_WIN32)
#include <cxxabi.h>
#include <dlfcn.h>
#include <unistd.h>
// Where the C library has no <execinfo.h>, as with musl, this stand-in for `backtrace` records no frames.
#if defined(__has_include) && __has_include(<execinfo.h>)
#include <execinfo.h>
#else
[[maybe_unused]] static inline int backtrace(void**, int) { return 0; }
#endif
#else
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#include <deque>
#include <iostream>
#include <map>  // call-census row merge
#include <memory>
#include <mutex>
#include <new>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

using namespace Elm;

//===----------------------------------------------------------------------===//
// HPointer Conversion Helpers
//===----------------------------------------------------------------------===//

namespace {

/// Returns the HPointer word for the heap or `PermanentSpace` object at `obj`, as `Allocator::wrap` makes it. `obj`
/// must not be null, which only `ECO_HEAP_VALIDATE` builds check.
inline HPtr ptrToHPointer(void* obj) {
    HPointer hp = Allocator::instance().wrap(obj);
    return HPtr::fromHPointer(hp);
}

/// Returns the address of the object the HPointer word `val` refers to, following forward headers as
/// `Allocator::resolve` does, or null if `val` is an embedded constant. Treat the address as stale after the next GC
/// point. `val` must not be 0, which is not a constant and is resolved as if it were an address.
inline void* hpointerToPtr(uint64_t val) {
    HPointer hp;
    memcpy(&hp, &val, sizeof(hp));
    if (hp.ptr_ind != 0) {
        return nullptr;
    }
#if ECO_HEAP_VALIDATE
    return Allocator::resolveFast(hp);
#else
    // Inline unless the object has been forwarded, because the closure-call functions of this file run this on every
    // call.
    return Allocator::resolveFast(hp);
#endif
}

} // anonymous namespace

//===----------------------------------------------------------------------===//
// Thread-Local Output Stream for Capture Support
//===----------------------------------------------------------------------===//

namespace {

/// The calling thread's print destination, or null for stderr. Not owned.
thread_local std::ostringstream* tl_output_stream = nullptr;

/// Writes the C string `text` to the calling thread's print destination.
void output_text(const char* text) {
    if (tl_output_stream) {
        *tl_output_stream << text;
    } else {
        fputs(text, stderr);
    }
}

/// Writes `fmt` formatted with `args` by `snprintf` to the print destination, cut to 255 characters.
template<typename... Args>
void output_format(const char* fmt, Args... args) {
    char buffer[256];
    snprintf(buffer, sizeof(buffer), fmt, args...);
    output_text(buffer);
}

/// Writes the character `c` to the print destination.
void output_char(char c) {
    if (tl_output_stream) {
        *tl_output_stream << c;
    } else {
        fputc(c, stderr);
    }
}

/// Writes `d` as Elm prints a Float, which is JavaScript's `Number::toString` (`value + ''`): `NaN`, `Infinity`,
/// `-Infinity`, `0` for both zeros, and otherwise the shortest decimal digits that read back as `d`.
///
/// If those are the k digits d1..dk with the decimal exponent n (value = 0.d1..dk x 10^n), they are laid out as an
/// integer when k <= n <= 21, with a point when 0 < n < k and n <= 21, as `0.000ddd` when -6 < n <= 0, and otherwise as
/// `d[.ddd]e+N` or `d[.ddd]e-N`, with no padding of the exponent.
void print_float(double d) {
    if (std::isinf(d)) {
        output_text(d > 0 ? "Infinity" : "-Infinity");
        return;
    }
    if (std::isnan(d)) {
        output_text("NaN");
        return;
    }
    if (d == 0.0) {
        output_text("0");
        return;
    }
    // Shortest round-trip digits and exponent from the scientific form `[-]d[.ddd]e[+-]XX`.
    char sci[40];
    auto [end, ec] = std::to_chars(sci, sci + sizeof(sci), d, std::chars_format::scientific);
    (void)ec;
    *end = '\0';
    const char* p = sci;
    bool neg = false;
    if (*p == '-') {
        neg = true;
        ++p;
    }
    char digits[32];
    int k = 0;
    for (; *p && *p != 'e'; ++p) {
        if (*p != '.') digits[k++] = *p;
    }
    int exp10 = (*p == 'e') ? std::atoi(p + 1) : 0;
    while (k > 1 && digits[k - 1] == '0') --k; // to_chars is shortest already; defensive.
    int n = exp10 + 1;

    std::string out;
    if (neg) out += '-';
    if (k <= n && n <= 21) {
        out.append(digits, k);
        out.append(static_cast<size_t>(n - k), '0');
    } else if (0 < n && n <= 21) {
        out.append(digits, n);
        out += '.';
        out.append(digits + n, k - n);
    } else if (-6 < n && n <= 0) {
        out += "0.";
        out.append(static_cast<size_t>(-n), '0');
        out.append(digits, k);
    } else {
        out += digits[0];
        if (k > 1) {
            out += '.';
            out.append(digits + 1, k - 1);
        }
        out += 'e';
        int e = n - 1;
        out += (e < 0) ? '-' : '+';
        out += std::to_string(e < 0 ? -e : e);
    }
    output_text(out.c_str());
}

} // namespace

//===----------------------------------------------------------------------===//
// Output Capture API Implementation
//===----------------------------------------------------------------------===//

extern "C" void* eco_set_output_stream(void* stream) {
    void* prev = tl_output_stream;
    tl_output_stream = static_cast<std::ostringstream*>(stream);
    return prev;
}

extern "C" void* eco_get_output_stream() {
    return tl_output_stream;
}

//===----------------------------------------------------------------------===//
// Process exit code and main thread
//===----------------------------------------------------------------------===//

namespace {
/// The process's exit code, as `eco_set_exit_code` last recorded it.
std::atomic<int> g_eco_exit_code{0};
#if !defined(_WIN32)
/// Whether `g_eco_main_thread` has been recorded. Its release store publishes `g_eco_main_thread`.
std::atomic<bool> g_eco_main_thread_recorded{false};
/// The thread `eco_set_process_main_thread` recorded; read only after `g_eco_main_thread_recorded` is true.
pthread_t g_eco_main_thread;
#endif
} // anonymous namespace

extern "C" void eco_set_exit_code(int code) {
    g_eco_exit_code.store(code, std::memory_order_relaxed);
}

extern "C" int eco_get_exit_code() {
    return g_eco_exit_code.load(std::memory_order_relaxed);
}

#if !defined(_WIN32)
extern "C" void eco_set_process_main_thread(pthread_t thread) {
    g_eco_main_thread = thread;
    g_eco_main_thread_recorded.store(true, std::memory_order_release);
}

extern "C" pthread_t eco_process_main_thread() {
    if (g_eco_main_thread_recorded.load(std::memory_order_acquire))
        return g_eco_main_thread;
    return pthread_self();
}
#endif

//===----------------------------------------------------------------------===//
// Guest argv
//===----------------------------------------------------------------------===//

namespace {
/// Guards the two variables below.
std::mutex g_guest_argv_mu;
/// Whether an override is set; guarded by `g_guest_argv_mu`.
bool g_guest_argv_set = false;
/// The override's copy of the arguments, empty when none is set; guarded by `g_guest_argv_mu`.
std::vector<std::string> g_guest_argv;
} // anonymous namespace

extern "C" void eco_set_guest_argv(int argc, const char *const *argv) {
    std::lock_guard<std::mutex> lock(g_guest_argv_mu);
    g_guest_argv.clear();
    g_guest_argv_set = argc >= 0;
    for (int i = 0; i < argc; ++i)
        g_guest_argv.emplace_back(argv && argv[i] ? argv[i] : "");
}

namespace eco {
bool guestArgv(std::vector<std::string> &out) {
    std::lock_guard<std::mutex> lock(g_guest_argv_mu);
    if (!g_guest_argv_set) return false;
    out = g_guest_argv;
    return true;
}
} // namespace eco

//===----------------------------------------------------------------------===//
// Allocation Functions
//===----------------------------------------------------------------------===//

extern "C" void* eco_alloc_with_roots(uint32_t tag, uint64_t size,
                                       uint64_t* roots, uint32_t n_roots,
                                       uint64_t hptr_mask) {
    Allocator& alloc = Allocator::instance();
    // A large object must be placed by the large-object policy, which the bump below does not know.
    if (__builtin_expect(size >= alloc.getLargeObjectThreshold(), 0)) {
        size_t saved = eco_gc_stack_range_point();
        if (n_roots > 0 && hptr_mask != 0) {
            eco_gc_push_stack_range(roots, n_roots, hptr_mask);
        }
        void* obj = alloc.allocate(static_cast<size_t>(size), static_cast<Tag>(tag));
        eco_gc_restore_stack_range_point(saved);
        return obj;
    }

    // allocateFast cannot collect, so nothing needs rooting, but it writes no header.
    ThreadLocalHeap* tlh = alloc.getCurrentThreadHeap();
    assert(tlh && "Thread not initialized - call initThread() first");
    void* obj = tlh->allocateFast(static_cast<size_t>(size));
    if (obj) {
        initHeaderForTag(getHeader(obj), static_cast<Tag>(tag),
                         static_cast<size_t>(size));
        return obj;
    }

    size_t saved = eco_gc_stack_range_point();
    if (n_roots > 0 && hptr_mask != 0) {
        eco_gc_push_stack_range(roots, n_roots, hptr_mask);
    }
    obj = alloc.allocateSlow(static_cast<size_t>(size), static_cast<Tag>(tag));
    eco_gc_restore_stack_range_point(saved);
    return obj;
}

//===----------------------------------------------------------------------===//
// Inline nursery allocation
//===----------------------------------------------------------------------===//

extern "C" void* eco_bump_state(void) {
    // Reads the heap pointer directly rather than calling Allocator::bumpState, to keep this call-free;
    // so, unlike bumpState, it does not assert that the thread has a heap.
    return Allocator::instance().getCurrentThreadHeap()->getNursery().bumpState();
}

extern "C" HPtr eco_alloc_inline_slow(uint64_t size) {
    assert(size <= 4096 && (size & 7) == 0 &&
           "eco_alloc_inline_slow: size out of inline-alloc bounds");
    // No `allocateFast` first: it would test the same limit that the inline bump has just failed against.
    return ptrToHPointer(Allocator::instance().allocateSlowRaw(size));
}

extern "C" void eco_ensure_nursery_slow(uint64_t n) {
    assert(n <= 4096 && (n & 7) == 0 &&
           "eco_ensure_nursery_slow: budget out of inline-alloc bounds");
    Allocator::instance().ensureNursery(static_cast<size_t>(n));
}

extern "C" HPtr eco_alloc_custom(uint32_t ctor_id, uint32_t field_count) {
    assert(field_count > 0 &&
           "0-field custom allocation forbidden (HEAP_044): embed a null-cons constant");
    if (field_count > CUSTOM_MAX_FIELDS) ecoFatalWideObject("eco_alloc_custom", field_count);
    size_t size = wideByteSize(Tag_Custom, field_count);

    // initHeaderForTag sets size = field_count and header.unboxed = the number of extension words, and zeroes them.
    void* obj = eco_alloc_with_roots(Tag_Custom, size, nullptr, 0, 0);
    if (!obj) return HPtr::fromBits(0);
    assert(getHeader(obj)->size == field_count);

    Custom* custom = static_cast<Custom*>(obj);
    custom->ctor = ctor_id;
    custom->unboxed = 0;
    return ptrToHPointer(obj);
}

extern "C" HPtr eco_alloc_custom_hash_slot(uint32_t ctor_id, uint32_t field_count) {
    assert(field_count > 0 &&
           "0-field custom allocation forbidden (HEAP_044): embed a null-cons constant");
    if (field_count > CUSTOM_MAX_FIELDS) ecoFatalWideObject("eco_alloc_custom_hash_slot", field_count);
    const size_t size = wideByteSize(Tag_Custom, field_count) + sizeof(Unboxable);
    void* obj = eco_alloc_with_roots(Tag_Custom, size, nullptr, 0, 0);
    if (!obj) return HPtr::fromBits(0);
    // initHeaderForTag split the words by size alone, which can come out as n + 1 fields. This writes the object's
    // real shape: n fields, K extension kind words, then the hash slot, all but the fields zeroed.
    Custom* custom = static_cast<Custom*>(obj);
    custom->header.size = field_count;
    custom->header.unboxed = extWords(field_count, CUSTOM_HDR_SLOTS);
    custom->header.refcount = kHashSlotFlag;
    std::memset(&custom->values[field_count], 0, (size_t(custom->header.unboxed) + 1) * sizeof(Unboxable));
    custom->ctor = ctor_id;
    custom->unboxed = 0;
    return ptrToHPointer(obj);
}

extern "C" void eco_set_unboxed(HPtr obj_hptr, uint64_t bitmap) {
    void* obj = hpointerToPtr(obj_hptr.toBits());
    if (!obj) return;

    Header* header = static_cast<Header*>(obj);
    switch (header->tag) {
        case Tag_Custom: {
            assert((bitmap >> 48) == 0 && "Custom unboxed bitmap overflow (>48 bits)");
            Custom* custom = static_cast<Custom*>(obj);
            custom->unboxed = bitmap & 0x0000FFFFFFFFFFFFULL;
            break;
        }
        case Tag_Tuple2: {
            Tuple2* tuple = static_cast<Tuple2*>(obj);
            tuple->header.unboxed = static_cast<u8>(bitmap & 0xF);
            break;
        }
        case Tag_Tuple3: {
            Tuple3* tuple = static_cast<Tuple3*>(obj);
            tuple->header.unboxed = static_cast<u8>(bitmap & 0x3F);
            break;
        }
        case Tag_Cons: {
            Cons* cons = static_cast<Cons*>(obj);
            cons->header.unboxed = static_cast<u8>(bitmap & 0x3);
            break;
        }
        case Tag_Record:
        case Tag_Closure:
            // Their kinds are in Record::unboxed / Closure::unboxed, where the default arm's
            // header.unboxed write would not reach.
            std::fprintf(stderr, "[eco] FATAL: eco_set_unboxed on tag %u (its kinds are not in header.unboxed)\n",
                         unsigned(header->tag));
            std::abort();
        default:
            header->unboxed = static_cast<u8>(bitmap & 0x3);
            break;
    }
}

extern "C" bool eco_g_list_chunks = false;

// Until `Allocator` adopts a configuration, this holds the build's default.
extern "C" uint8_t eco_g_utf8_strings_enabled = UTF8_STRINGS_ENABLED ? 1 : 0;

extern "C" void eco_enable_list_chunks(void) {
    eco_g_list_chunks = true;
}

// Cons-site census. When the environment variable ECO_CONS_SITES is set (to anything), each `eco_alloc_cons` or
// `alloc::cons` call is counted in a per-thread map under a return address, and the counts are printed to stderr at
// exit as offsets from the executable's load address. The address is the call's own, except that where `alloc::cons`
// has been inlined it is that of the function around it. Cells that compiled code allocates inline are not counted. A
// thread's map is merged into the global one when the thread ends, so counting takes no lock. A thread that is still
// running at exit, other than the one that runs the exit handlers, is left out.

extern "C" bool eco_g_cons_sites = false;

namespace {

/// Guards `g_consSitesAll`.
std::mutex g_consSiteMu;
/// The merged cons-site counts of the threads that have ended, keyed by return address.
std::unordered_map<void *, uint64_t> g_consSitesAll;

/// Prints the merged cons-site total and the 80 most frequent sites to stderr, each as an offset from the executable's
/// load address. Where that address cannot be read from /proc, as on Windows, it is taken as 0, so sites print as
/// addresses.
void dumpConsSites() {
    std::lock_guard<std::mutex> l(g_consSiteMu);
    // The first mapping whose line names the executable. It need not be the first line of the file, because other
    // mappings, such as the heap, can lie below it.
    uintptr_t base = 0;
#if !defined(_WIN32)
    char exe[512] = {0};
    ssize_t exeLen = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (FILE *f = fopen("/proc/self/maps", "r")) {
        char line[1024];
        while (fgets(line, sizeof line, f)) {
            if (exeLen > 0 && strstr(line, exe)) {
                base = static_cast<uintptr_t>(strtoull(line, nullptr, 16));
                break;
            }
        }
        fclose(f);
    }
#endif
    std::vector<std::pair<void *, uint64_t>> v(g_consSitesAll.begin(),
                                               g_consSitesAll.end());
    std::sort(v.begin(), v.end(),
              [](auto &a, auto &b) { return a.second > b.second; });
    uint64_t total = 0;
    for (auto &kv : v) total += kv.second;
    fprintf(stderr, "[cons-sites] base=%#zx total=%llu sites=%zu\n",
            static_cast<size_t>(base),
            static_cast<unsigned long long>(total), v.size());
    for (size_t i = 0; i < v.size() && i < 80; ++i) {
        fprintf(stderr, "[cons-sites] +%#zx %llu\n",
                reinterpret_cast<uintptr_t>(v[i].first) - base,
                static_cast<unsigned long long>(v[i].second));
    }
}

/// One thread's cons-site counts, merged into `g_consSitesAll` when the thread ends.
struct ConsSiteTls {
    /// The number of cons allocations counted, keyed by return address.
    std::unordered_map<void *, uint64_t> sites;
    ~ConsSiteTls() {
        std::lock_guard<std::mutex> l(g_consSiteMu);
        for (auto &kv : sites) g_consSitesAll[kv.first] += kv.second;
    }
};

/// The calling thread's cons-site counts.
thread_local ConsSiteTls g_consSiteTls;

/// A static initialiser that turns the cons-site census on when ECO_CONS_SITES is set.
struct ConsSiteInit {
    /// Sets `eco_g_cons_sites` and registers the exit dump, if ECO_CONS_SITES is set.
    ConsSiteInit() {
        if (std::getenv("ECO_CONS_SITES")) {
            eco_g_cons_sites = true;
            std::atexit([] {
                {
                    // Merge this thread's counts, in case its thread-local destructors have not run. By the C++
                    // standard `std::exit` runs them first, and then they have merged the counts already.
                    std::lock_guard<std::mutex> l(g_consSiteMu);
                    for (auto &kv : g_consSiteTls.sites)
                        g_consSitesAll[kv.first] += kv.second;
                    g_consSiteTls.sites.clear();
                }
                dumpConsSites();
            });
        }
    }
};

/// The object whose construction runs `ConsSiteInit()`.
ConsSiteInit g_consSiteInit;

} // namespace

extern "C" void eco_cons_site_tally(void *ra) {
    g_consSiteTls.sites[ra]++;
}

extern "C" HPtr eco_alloc_cons(uint64_t head, HPtr tail, uint32_t head_kind) {
    if (__builtin_expect(eco_g_cons_sites, 0))
        eco_cons_site_tally(__builtin_return_address(0));
    {
        Unboxable h;
        h.i = static_cast<i64>(head);
        validateListSlotKind(h, static_cast<u8>(head_kind));
    }
    uint64_t roots[2] = { head, tail.toBits() };
    uint64_t mask = (head_kind != 0) ? 0x2 : 0x3;

    void* obj = eco_alloc_with_roots(Tag_Cons, sizeof(Cons), roots, 2, mask);
    if (!obj) return HPtr::fromBits(0);

    Cons* cons = static_cast<Cons*>(obj);
    cons->header.unboxed = static_cast<u8>(head_kind & 0x3);
    cons->head.i = static_cast<i64>(roots[0]);
    HPointer tail_hp;
    memcpy(&tail_hp, &roots[1], sizeof(tail_hp));
    cons->tail = tail_hp;

    return ptrToHPointer(obj);
}

extern "C" HPtr eco_alloc_tuple2(uint64_t a, uint64_t b, uint32_t unboxed_mask) {
    uint64_t roots[2] = { a, b };
    uint64_t mask = pointerMaskFromKindBitmap(unboxed_mask, 2);

    void* obj = eco_alloc_with_roots(Tag_Tuple2, sizeof(Tuple2), roots, 2, mask);
    if (!obj) return HPtr::fromBits(0);

    Tuple2* tup = static_cast<Tuple2*>(obj);
    tup->header.unboxed = static_cast<u8>(unboxed_mask & 0xF);
    tup->a.i = static_cast<i64>(roots[0]);
    tup->b.i = static_cast<i64>(roots[1]);
    return ptrToHPointer(obj);
}

extern "C" HPtr eco_alloc_tuple3(uint64_t a, uint64_t b, uint64_t c, uint32_t unboxed_mask) {
    uint64_t roots[3] = { a, b, c };
    uint64_t mask = pointerMaskFromKindBitmap(unboxed_mask, 3);

    void* obj = eco_alloc_with_roots(Tag_Tuple3, sizeof(Tuple3), roots, 3, mask);
    if (!obj) return HPtr::fromBits(0);

    Tuple3* tup = static_cast<Tuple3*>(obj);
    tup->header.unboxed = static_cast<u8>(unboxed_mask);
    tup->a.i = static_cast<i64>(roots[0]);
    tup->b.i = static_cast<i64>(roots[1]);
    tup->c.i = static_cast<i64>(roots[2]);
    return ptrToHPointer(obj);
}

extern "C" HPtr eco_alloc_record(uint32_t field_count, uint64_t unboxed_bitmap) {
    if (field_count > RECORD_MAX_FIELDS) ecoFatalWideObject("eco_alloc_record", field_count);
    size_t size = wideByteSize(Tag_Record, field_count);

    void* obj = eco_alloc_with_roots(Tag_Record, size, nullptr, 0, 0);
    if (!obj) return HPtr::fromBits(0);

    Record* rec = static_cast<Record*>(obj);
    rec->header.size = field_count;  // equal to what initHeaderForTag wrote
    assert(rec->header.unboxed == extWords(field_count, RECORD_HDR_SLOTS));
    rec->unboxed = unboxed_bitmap;
    return ptrToHPointer(obj);
}

extern "C" void eco_store_record_field(HPtr record_hptr, uint32_t index, HPtr value) {
    alloc::validateNurseryHPtrBits(value.toBits());
    void* record = hpointerToPtr(record_hptr.toBits());
    if (!record) return;
    Record* rec = static_cast<Record*>(record);
    rec->values[index].i = static_cast<i64>(value.toBits());
}

extern "C" void eco_store_record_field_i64(HPtr record_hptr, uint32_t index, int64_t value) {
    void* record = hpointerToPtr(record_hptr.toBits());
    if (!record) return;
    Record* rec = static_cast<Record*>(record);
    rec->values[index].i = value;
}

extern "C" void eco_store_record_field_f64(HPtr record_hptr, uint32_t index, double value) {
    void* record = hpointerToPtr(record_hptr.toBits());
    if (!record) return;
    Record* rec = static_cast<Record*>(record);
    rec->values[index].f = value;
}

//===----------------------------------------------------------------------===//
// Allocators that leave the fields to the caller, and their field stores
//===----------------------------------------------------------------------===//

extern "C" HPtr eco_alloc_tuple2_uninit(uint32_t unboxed_mask) {
    void* obj = eco_alloc_with_roots(Tag_Tuple2, sizeof(Tuple2), nullptr, 0, 0);
    if (!obj) return HPtr::fromBits(0);
    Tuple2* tup = static_cast<Tuple2*>(obj);
    tup->header.unboxed = static_cast<u8>(unboxed_mask & 0xF);
    tup->a.i = 0;
    tup->b.i = 0;
    return ptrToHPointer(obj);
}

extern "C" HPtr eco_alloc_tuple3_uninit(uint32_t unboxed_mask) {
    void* obj = eco_alloc_with_roots(Tag_Tuple3, sizeof(Tuple3), nullptr, 0, 0);
    if (!obj) return HPtr::fromBits(0);
    Tuple3* tup = static_cast<Tuple3*>(obj);
    tup->header.unboxed = static_cast<u8>(unboxed_mask & 0x3F);
    tup->a.i = 0;
    tup->b.i = 0;
    tup->c.i = 0;
    return ptrToHPointer(obj);
}

extern "C" HPtr eco_alloc_cons_uninit(uint32_t head_kind) {
    void* obj = eco_alloc_with_roots(Tag_Cons, sizeof(Cons), nullptr, 0, 0);
    if (!obj) return HPtr::fromBits(0);
    Cons* cons = static_cast<Cons*>(obj);
    cons->header.unboxed = static_cast<u8>(head_kind & 0x3);
    cons->head.i = 0;
    HPointer null_hp;
    memset(&null_hp, 0, sizeof(null_hp));
    cons->tail = null_hp;
    return ptrToHPointer(obj);
}

/// Returns the address of the first slot of the 2- or 3-tuple at `tuple`.
static inline Unboxable* tupleSlots(void* tuple) {
    return reinterpret_cast<Unboxable*>(
        reinterpret_cast<uint8_t*>(tuple) + sizeof(Header));
}

extern "C" void eco_store_tuple_field(HPtr tuple_hptr, uint32_t index, HPtr value) {
    alloc::validateNurseryHPtrBits(value.toBits());
    void* tuple = hpointerToPtr(tuple_hptr.toBits());
    if (!tuple) return;
    tupleSlots(tuple)[index].i = static_cast<i64>(value.toBits());
}

extern "C" void eco_store_tuple_field_i64(HPtr tuple_hptr, uint32_t index, int64_t value) {
    void* tuple = hpointerToPtr(tuple_hptr.toBits());
    if (!tuple) return;
    tupleSlots(tuple)[index].i = value;
}

extern "C" void eco_store_tuple_field_f64(HPtr tuple_hptr, uint32_t index, double value) {
    void* tuple = hpointerToPtr(tuple_hptr.toBits());
    if (!tuple) return;
    tupleSlots(tuple)[index].f = value;
}

extern "C" void eco_store_cons_head(HPtr cons_hptr, HPtr value) {
    alloc::validateNurseryHPtrBits(value.toBits());
    void* cons = hpointerToPtr(cons_hptr.toBits());
    if (!cons) return;
    {
        Unboxable h;
        h.i = static_cast<i64>(value.toBits());
        validateListSlotKind(h, static_cast<u8>(getHeader(cons)->unboxed & 0x3));
    }
    static_cast<Cons*>(cons)->head.i = static_cast<i64>(value.toBits());
}

extern "C" void eco_store_cons_head_i64(HPtr cons_hptr, int64_t value) {
    void* cons = hpointerToPtr(cons_hptr.toBits());
    if (!cons) return;
    static_cast<Cons*>(cons)->head.i = value;
}

extern "C" void eco_store_cons_head_f64(HPtr cons_hptr, double value) {
    void* cons = hpointerToPtr(cons_hptr.toBits());
    if (!cons) return;
    static_cast<Cons*>(cons)->head.f = value;
}

extern "C" void eco_store_cons_tail(HPtr cons_hptr, HPtr value) {
    alloc::validateNurseryHPtrBits(value.toBits());
    void* cons = hpointerToPtr(cons_hptr.toBits());
    if (!cons) return;
    HPointer tail_hp;
    uint64_t bits = value.toBits();
    memcpy(&tail_hp, &bits, sizeof(tail_hp));
    static_cast<Cons*>(cons)->tail = tail_hp;
}

extern "C" HPtr eco_alloc_string(uint32_t length) {
    // The empty String is the Empty constant. `alloc::isEmptyString` tests for that word alone, so it would miss a
    // String object of length 0.
    if (length == 0) return HPtr::fromHPointer(alloc::emptyString());

    size_t size = flatStringByteSize(length, sizeof(u16));

    void* obj = eco_alloc_with_roots(Tag_String, size, nullptr, 0, 0);
    if (!obj) return HPtr::fromBits(0);

    // initHeaderForTag derives header.size from the rounded byte size, which can count more units than `length`.
    ElmString* str = static_cast<ElmString*>(obj);
    str->header.size = length;
    initStringHashSlot(str);
    return ptrToHPointer(obj);
}

// -----------------------------------------------------------------------------
// Interning of string literals and closures that capture nothing.
//
// The key is an address that stays the same for the life of the process: a literal's constant data, or a closure's
// evaluator descriptor. The cache is per thread. An interned object is allocated in PermanentSpace, which is never
// collected, so its cached word needs no root. When PermanentSpace cannot take it, or `ECO_CAF_PERMANENT` turns that
// use of it off, it is an old-generation object, and then the cache slot is registered as a root of the thread's heap
// so that the object stays alive and the word follows it.
// -----------------------------------------------------------------------------
namespace {

/// One thread's interning cache: the word interned for each key address, in slots whose addresses never change, so that
/// a slot can be registered as a root.
struct LiteralTable {
    uint64_t generation = 0;  ///< The `Allocator::heapGeneration` the cache was built under.
    /// The slot of every key interned. The slots are in `chunks`.
    std::unordered_map<const void*, Elm::HPointer*> byGlobal;
    /// The number of entries in `recent`; a power of two, so an index is masked.
    static constexpr size_t kRecent = 512;
    /// One entry of `recent`: a key and its slot in `chunks`, or two nulls while the entry is unused.
    struct Recent {
        const void* key;
        Elm::HPointer* slot;
    };
    /// A direct-mapped cache in front of `byGlobal`, indexed by `recentIndex`, which saves a hash map lookup for a key
    /// used again and again.
    ///
    /// The entries are on the C++ heap, not in the table. The table is a `thread_local`, and the runtime's initial-exec
    /// thread-locals (Allocator.hpp, RootSet.hpp) put the library's whole TLS segment in the static TLS block. When a
    /// library is loaded with dlopen, that block has only a few KB to spare on glibc, and loading fails if the segment
    /// does not fit. These entries alone would take 8 KB.
    std::unique_ptr<Recent[]> recent = std::make_unique<Recent[]>(kRecent);

    /// Returns the index in `recent` for `key`, taken from its address bits.
    static size_t recentIndex(const void* key) {
        return (reinterpret_cast<uintptr_t>(key) >> 3) & (kRecent - 1);
    }
    /// The slots, in fixed-size chunks so that growing the table moves none of them.
    std::deque<std::array<Elm::HPointer, 64>> chunks;
    size_t nextSlot = 64;  ///< The next free index in the last chunk; 64 means a new chunk is needed.

    /// Empties the cache if the heap has been reset since it was built (`gen` differs from `generation`): a reset
    /// destroys every heap and root set, so every cached old-generation word and root registration is stale.
    void syncEpoch(uint64_t gen) {
        if (gen != generation) {
            byGlobal.clear();
            std::fill_n(recent.get(), kRecent, Recent{});
            chunks.clear();
            nextSlot = 64;
            generation = gen;
        }
    }

    /// Returns a new slot holding 0. The slot is not registered as a root.
    Elm::HPointer* newSlot() {
        if (nextSlot == 64) {
            chunks.emplace_back();
            nextSlot = 0;
        }
        Elm::HPointer* slot = &chunks.back()[nextSlot++];
        *slot = Elm::HPointer{};
        return slot;
    }
};

/// The table lives in static TLS (see `recent`); keep anything large out of it.
static_assert(sizeof(LiteralTable) <= 512, "LiteralTable is a thread_local in static TLS: keep it small");

/// Returns the calling thread's interning cache, which lasts until the thread ends.
LiteralTable& literalTable() {
    static thread_local LiteralTable table;
    return table;
}

/// Allocates `size` bytes (rounded up to 8) for an interned object with tag `tag`, writes its header with
/// `initHeaderForTag`, and returns its address, never null. Never collects.
///
/// The object is in PermanentSpace, counted in its statistics. When PermanentSpace has no room, or the environment
/// variable ECO_CAF_PERMANENT (read once) starts with `0`, it is allocated in the old generation by
/// `Allocator::allocatePermanent` instead, where it lives only while something roots it. An object may go to
/// PermanentSpace only if it refers to nothing outside it: interned Strings refer to nothing, and interned closures
/// capture nothing.
inline void* allocInternObject(Elm::Tag tag, size_t size) {
    static const bool permanent_enabled = [] {
        const char* e = std::getenv("ECO_CAF_PERMANENT");
        return e == nullptr || e[0] != '0';
    }();
    size = (size + 7) & ~static_cast<size_t>(7);
    if (permanent_enabled) {
        auto& perm = Elm::PermanentSpace::instance();
        if (void* obj = perm.allocate(size)) {
            initHeaderForTag(getHeader(obj), tag, size);
            perm.stats.interned_objects++;
            perm.stats.interned_bytes += size;
            return obj;
        }
    }
    return Allocator::instance().allocatePermanent(size, tag);
}

/// Gives the new flat literal String `s`, whose header holds its length, a hash slot whatever its length
/// (`kHashSlotFlag` below `kStringHashSlotMinUnits`); its size must count the slot word (`flatStringByteSize(n, unit,
/// true)`). Literals are hashed often, as keys and nested in keys, and live for the whole run.
inline void markLiteralSlot(void* s) {
    Header* h = static_cast<Header*>(s);
    if (h->size < kStringHashSlotMinUnits) h->refcount = kHashSlotFlag;
}

/// Stores the raw hash state of the new literal String `s` in its hash slot, if it has one. Call it before any other
/// thread can reach `s`.
inline void fillLiteralHashSlot(void* s) {
    if (u32* slot = stringHashSlot(s)) __atomic_store_n(slot, stringRawUncached(s), __ATOMIC_RELAXED);
}

/// Returns the word interned on the calling thread for `key`, calling `alloc` to build it on a miss. Collects only if
/// `alloc` does.
///
/// `alloc` must return the new object's HPointer word. A result that is neither an embedded constant nor in
/// PermanentSpace has its cache slot registered as a root (`RootSet::addRoot`).
template <class AllocFn>
inline HPtr internLiteral(const void* key, AllocFn&& alloc) {
    LiteralTable& table = literalTable();
    table.syncEpoch(Allocator::instance().heapGeneration());
    LiteralTable::Recent& recent = table.recent[LiteralTable::recentIndex(key)];
    if (recent.key == key) {
        return HPtr::fromHPointer(*recent.slot);
    }
    auto it = table.byGlobal.find(key);
    if (it != table.byGlobal.end()) {
        recent = LiteralTable::Recent{key, it->second};
        return HPtr::fromHPointer(*it->second);
    }
    HPtr result = alloc();
    Elm::HPointer* slot = table.newSlot();
    *slot = result.toHPointer();
    table.byGlobal[key] = slot;
    // Adding the slot moved nothing in `table.recent`; the reference is still good.
    recent = LiteralTable::Recent{key, slot};
    uint64_t raw = result.toBits();
    if (!Elm::isConstantBits(raw) &&
        !Elm::PermanentSpace::instance().contains(
            reinterpret_cast<void*>(raw))) {
        Elm::Allocator::instance().getRootSet().addRoot(slot);
    }
    return result;
}

}  // namespace

extern "C" HPtr eco_alloc_string_literal(const uint16_t* chars, uint32_t length) {
    return internLiteral(chars, [&]() -> HPtr {
        size_t size = flatStringByteSize(length, sizeof(u16), true);
        void* obj = allocInternObject(Tag_String, size);
        if (!obj) return HPtr::fromBits(0);
        ElmString* str = static_cast<ElmString*>(obj);
        str->header.size = length;
        markLiteralSlot(str);
        initStringHashSlot(str);
        std::memcpy(str->chars, chars, length * sizeof(u16));
        fillLiteralHashSlot(str);
        return ptrToHPointer(obj);
    });
}

extern "C" HPtr eco_alloc_string_literal_utf8(const uint8_t* bytes,
                                              uint32_t byteLen) {
    return internLiteral(bytes, [&]() -> HPtr {
        if (!Allocator::instance().getConfig().utf8_strings_enabled) {
            size_t size = flatStringByteSize(byteLen, sizeof(u16), true);
            void* obj = allocInternObject(Tag_String, size);
            if (!obj) return HPtr::fromBits(0);
            ElmString* str = static_cast<ElmString*>(obj);
            str->header.size = byteLen;
            markLiteralSlot(str);
            initStringHashSlot(str);
            for (uint32_t i = 0; i < byteLen; ++i)
                str->chars[i] = static_cast<u16>(bytes[i]);
            fillLiteralHashSlot(str);
            return ptrToHPointer(obj);
        }
        size_t size = flatStringByteSize(byteLen, sizeof(u8), true);
        void* obj =
            allocInternObject(Tag_StringUtf8Leaf, size);
        if (!obj) return HPtr::fromBits(0);
        ElmStringUtf8Leaf* leaf = static_cast<ElmStringUtf8Leaf*>(obj);
        leaf->header.size = byteLen;
        markLiteralSlot(leaf);
        initStringHashSlot(leaf);
        std::memcpy(leaf->bytes, bytes, byteLen);
        fillLiteralHashSlot(leaf);
        return ptrToHPointer(obj);
    });
}

extern "C" uint64_t eco_g_ascii_unit_strings[128] = {};

extern "C" void eco_build_ascii_unit_strings() {
    static std::once_flag once;
    std::call_once(once, [] {
        const uint64_t empty = Elm::hpBits(alloc::emptyString());
        for (uint64_t& w : eco_g_ascii_unit_strings) w = empty;
        const char* e = std::getenv("ECO_CAF_PERMANENT");
        if (e != nullptr && e[0] == '0') return;
        auto& perm = Elm::PermanentSpace::instance();
        const size_t size = (flatStringByteSize(1, sizeof(u8), true) + 7) & ~static_cast<size_t>(7);
        for (uint32_t c = 0; c < 128; ++c) {
            void* obj = perm.allocate(size);
            if (!obj) return;  // The entries from `c` on stay Empty.
            initHeaderForTag(getHeader(obj), Tag_StringUtf8Leaf, size);
            perm.stats.interned_objects++;
            perm.stats.interned_bytes += size;
            ElmStringUtf8Leaf* leaf = static_cast<ElmStringUtf8Leaf*>(obj);
            leaf->header.size = 1;
            markLiteralSlot(leaf);
            initStringHashSlot(leaf);
            leaf->bytes[0] = static_cast<uint8_t>(c);
            fillLiteralHashSlot(leaf);
            eco_g_ascii_unit_strings[c] = ptrToHPointer(obj).toBits();
        }
    });
}

extern "C" HPtr eco_ascii_unit_string(uint64_t unit) { return HPtr::fromBits(eco_g_ascii_unit_strings[unit & 127]); }

/// Stores the word `r` in `*slot` with a relaxed atomic store, if it is a nonzero heap word in PermanentSpace;
/// otherwise leaves `*slot` alone.
///
/// Only a PermanentSpace object may be published, because nothing roots the slot. Two threads may each intern the same
/// literal and store different but equal Strings; either is correct. A heap reset does not free PermanentSpace, so a
/// published word stays valid across it.
static inline void publishLiteralSlot(HPtr r, uint64_t* slot) {
    uint64_t raw = r.toBits();
    if (raw == 0 || Elm::isConstantBits(raw)) return;
    if (!Elm::PermanentSpace::instance().contains(reinterpret_cast<void*>(raw)))
        return;
    __atomic_store_n(slot, raw, __ATOMIC_RELAXED);
}

extern "C" HPtr eco_string_literal_fill(const uint16_t* chars, uint32_t length,
                                        uint64_t* slot) {
    HPtr r = eco_alloc_string_literal(chars, length);
    publishLiteralSlot(r, slot);
    return r;
}

extern "C" HPtr eco_string_literal_utf8_fill(const uint8_t* bytes,
                                             uint32_t byteLen, uint64_t* slot) {
    HPtr r = eco_alloc_string_literal_utf8(bytes, byteLen);
    publishLiteralSlot(r, slot);
    return r;
}

//===----------------------------------------------------------------------===//
// Closure allocation census (ECO_CLOSURE_STATS)
//
// When the environment variable ECO_CLOSURE_STATS is set to anything but empty or `0`, closure allocations made by this
// file's functions are counted per evaluator pointer: `creates` for new closures (including interned and
// group-allocated ones) and `extends` for the copies `eco_pap_extend_l` makes. Closures that compiled code allocates
// inline are not counted. The counts are printed to stderr at exit, after an `anchor=` line giving the address of
// `eco_alloc_closure`, from which a reader can undo address-space randomisation when matching the pointers to symbols.
//
// The table is a fixed-size open-addressed array whose slots are claimed with a compare-and-swap, so any thread may
// count. A pointer that finds no slot within `kClosureStatsMaxProbe` probes is counted in the totals and in
// `g_closure_stats_overflow`, with no row of its own.
//===----------------------------------------------------------------------===//

extern "C" HPtr eco_alloc_closure(void* func_ptr, uint32_t num_captures);

namespace {

/// One evaluator's counts in the closure census. `fp` is 0 while the slot is free, and once claimed it does not change.
struct ClosureStatsEntry {
    std::atomic<uint64_t> fp{0};  ///< The evaluator pointer.
    std::atomic<uint64_t> creates{0};  ///< The new closures made for it.
    std::atomic<uint64_t> extends{0};  ///< The copies made of its closures with more arguments.
};

/// The number of slots in the closure census table; a power of two, so an index is masked.
constexpr size_t kClosureStatsSlots = 1 << 16;
/// The number of consecutive slots tried for one evaluator before it is counted as overflow.
constexpr size_t kClosureStatsMaxProbe = 128;

/// The closure census table, or null while the census is off.
ClosureStatsEntry* g_closure_stats_table = nullptr;
/// The number of counts that found no slot.
std::atomic<uint64_t> g_closure_stats_overflow{0};
/// The total of `creates` over all evaluators, overflow included.
std::atomic<uint64_t> g_closure_creates_total{0};
/// The total of `extends` over all evaluators, overflow included.
std::atomic<uint64_t> g_closure_extends_total{0};
/// Whether the closure census has been dumped, so that it is dumped once.
std::atomic<bool> g_closure_stats_dumped{false};

/// Prints the closure census to stderr, rows ordered by `creates + extends`, on its first call; later
/// calls, and any call while the census is off, print nothing. Counts made concurrently may or may not be
/// included.
void closureStatsDumpImpl() {
    if (g_closure_stats_dumped.exchange(true)) return;
    if (!g_closure_stats_table) return;

    struct Row {
        uint64_t fp;
        uint64_t creates;
        uint64_t extends;
    };
    std::vector<Row> rows;
    for (size_t i = 0; i < kClosureStatsSlots; ++i) {
        uint64_t fp = g_closure_stats_table[i].fp.load(std::memory_order_relaxed);
        if (fp == 0) continue;
        rows.push_back({fp,
                        g_closure_stats_table[i].creates.load(std::memory_order_relaxed),
                        g_closure_stats_table[i].extends.load(std::memory_order_relaxed)});
    }
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
        return a.creates + a.extends > b.creates + b.extends;
    });

    std::fprintf(stderr, "[closure-stats] anchor=eco_alloc_closure:0x%llx\n",
                 static_cast<unsigned long long>(
                     reinterpret_cast<uint64_t>(&eco_alloc_closure)));
    std::fprintf(stderr,
                 "[closure-stats] creates=%llu extends=%llu distinct=%zu overflow=%llu\n",
                 static_cast<unsigned long long>(
                     g_closure_creates_total.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(
                     g_closure_extends_total.load(std::memory_order_relaxed)),
                 rows.size(),
                 static_cast<unsigned long long>(
                     g_closure_stats_overflow.load(std::memory_order_relaxed)));
    for (const Row& r : rows) {
        std::fprintf(stderr, "[closure-stats] fp=0x%llx creates=%llu extends=%llu\n",
                     static_cast<unsigned long long>(r.fp),
                     static_cast<unsigned long long>(r.creates),
                     static_cast<unsigned long long>(r.extends));
    }
    std::fflush(stderr);
}

/// Turns the closure census on if ECO_CLOSURE_STATS asks for it: allocates the table and registers the exit
/// dump. Returns whether the census is on; it stays off if the table cannot be allocated.
bool closureStatsInit() {
    const char* e = std::getenv("ECO_CLOSURE_STATS");
    if (!e || !*e || std::strcmp(e, "0") == 0) return false;
    g_closure_stats_table = new (std::nothrow) ClosureStatsEntry[kClosureStatsSlots]();
    if (!g_closure_stats_table) return false;
    std::atexit(closureStatsDumpImpl);
    return true;
}

/// Returns whether the closure census is on, deciding it on the first call.
inline bool closureStatsEnabled() {
    static const bool enabled = closureStatsInit();
    return enabled;
}

/// Counts one closure allocation for the evaluator `func_ptr` in the closure census, as an extend when
/// `isExtend` and a create otherwise. Does nothing while the census is off. A null `func_ptr` is counted
/// as 1, since 0 marks a free slot.
void closureStatsRecord(const void* func_ptr, bool isExtend) {
    if (!closureStatsEnabled()) return;
    uint64_t fp = reinterpret_cast<uint64_t>(func_ptr);
    if (fp == 0) fp = 1;
    if (isExtend) {
        g_closure_extends_total.fetch_add(1, std::memory_order_relaxed);
    } else {
        g_closure_creates_total.fetch_add(1, std::memory_order_relaxed);
    }
    size_t idx = (fp >> 3) & (kClosureStatsSlots - 1);
    for (size_t probe = 0; probe < kClosureStatsMaxProbe; ++probe) {
        ClosureStatsEntry& entry =
            g_closure_stats_table[(idx + probe) & (kClosureStatsSlots - 1)];
        uint64_t cur = entry.fp.load(std::memory_order_relaxed);
        if (cur == 0) {
            uint64_t expected = 0;
            if (!entry.fp.compare_exchange_strong(expected, fp,
                                                  std::memory_order_relaxed)) {
                if (expected != fp) continue; // another evaluator claimed the slot first
            }
            cur = fp;
        }
        if (cur == fp) {
            (isExtend ? entry.extends : entry.creates)
                .fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
    g_closure_stats_overflow.fetch_add(1, std::memory_order_relaxed);
}

} // anonymous namespace

/// Prints the closure census now, for a host that does not exit normally, if the census is on. Only the first dump,
/// this one or the one at exit, can print anything, and a call made before the first closure is counted uses it up. Not
/// declared in a header.
extern "C" void eco_closure_stats_dump(void) { closureStatsDumpImpl(); }

//===----------------------------------------------------------------------===//
// Closure dispatch census (ECO_DISPATCH_STATS)
//
// When the environment variable ECO_DISPATCH_STATS is set to anything but empty or `0`, the calls that this file makes
// through a closure's evaluator pointer are counted per evaluator, in a table of the same shape as the closure census,
// and printed to stderr at exit with the same `anchor=` line. Calls that a kernel makes with `DirectCall`, or that
// compiled code makes through a descriptor's `sat` table, are not counted. Three counts are kept:
//
//   sat  : calls of an evaluator with exactly its remaining arguments. While the census is on, two places in this file
//          make such a call, `invokeSaturatedTyped` and the boxed-result path of `eco_closure_call_saturated`, and each
//          counts its call there, so a call that this file makes is counted once however it was reached.
//          (`tryInvokeSaturatedDirect` makes one too, but only while the census is off.)
//   gen  : those of the `sat` calls that `eco_apply_closure_eval` reached (one per stage of an over-application), so
//          `gen` is at most `sat`, and the dump also prints `sat - gen` as `typed`.
//   fast : direct calls that compiled code reported with `eco_dispatch_stats_fast`, which it does only when compiled
//          to.
//
// An application with too few arguments calls no evaluator and is not counted here. The dump also prints the
// generic-call reason counts kept by `eco_gencall_stats`.
//===----------------------------------------------------------------------===//

namespace {

/// Which count of the dispatch census an event adds to: `sat`, `gen` or `fast`, as the banner above defines them.
enum class DispatchKind { Sat, Generic, Fast };

/// One evaluator's counts in the dispatch census. `fp` is 0 while the slot is free, and once claimed it does not
/// change.
struct DispatchStatsEntry {
    std::atomic<uint64_t> fp{0};  ///< The evaluator pointer.
    std::atomic<uint64_t> sat{0};  ///< Its `sat` calls, as the banner above defines them.
    std::atomic<uint64_t> gen{0};  ///< Those of them that came through `eco_apply_closure_eval`.
    std::atomic<uint64_t> fast{0};  ///< Direct calls that compiled code reported.
};

/// The number of slots in the dispatch census table; a power of two, so an index is masked.
constexpr size_t kDispatchStatsSlots = 1 << 16;
/// The number of consecutive slots tried for one evaluator before it is counted as overflow.
constexpr size_t kDispatchStatsMaxProbe = 128;

/// The dispatch census table, or null while the census is off.
DispatchStatsEntry* g_dispatch_stats_table = nullptr;
/// The number of counts that found no slot.
std::atomic<uint64_t> g_dispatch_stats_overflow{0};
/// The total of `sat` over all evaluators, overflow included.
std::atomic<uint64_t> g_dispatch_sat_total{0};
/// The total of `gen` over all evaluators, overflow included.
std::atomic<uint64_t> g_dispatch_gen_total{0};
/// The total of `fast` over all evaluators, overflow included.
std::atomic<uint64_t> g_dispatch_fast_total{0};
/// Whether the dispatch census has been dumped, so that it is dumped once.
std::atomic<bool> g_dispatch_stats_dumped{false};

/// The number of generic-call reason counters. A reason is reduced modulo this value.
constexpr int kGencallReasons = 16;
/// The number of `eco_gencall_stats` calls per reason.
std::atomic<uint64_t> g_gencall_counts[kGencallReasons] = {};

/// Prints the dispatch census and the generic-call reason counts to stderr, rows ordered by `sat`, on its
/// first call, as `closureStatsDumpImpl` prints the closure census.
void dispatchStatsDumpImpl() {
    if (g_dispatch_stats_dumped.exchange(true)) return;
    if (!g_dispatch_stats_table) return;

    struct Row {
        uint64_t fp, sat, gen, fast;
    };
    std::vector<Row> rows;
    for (size_t i = 0; i < kDispatchStatsSlots; ++i) {
        uint64_t fp = g_dispatch_stats_table[i].fp.load(std::memory_order_relaxed);
        if (fp == 0) continue;
        rows.push_back({fp,
                        g_dispatch_stats_table[i].sat.load(std::memory_order_relaxed),
                        g_dispatch_stats_table[i].gen.load(std::memory_order_relaxed),
                        g_dispatch_stats_table[i].fast.load(std::memory_order_relaxed)});
    }
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
        return a.sat > b.sat;
    });

    uint64_t sat_total = g_dispatch_sat_total.load(std::memory_order_relaxed);
    uint64_t gen_total = g_dispatch_gen_total.load(std::memory_order_relaxed);
    std::fprintf(stderr, "[dispatch-stats] anchor=eco_alloc_closure:0x%llx\n",
                 static_cast<unsigned long long>(
                     reinterpret_cast<uint64_t>(&eco_alloc_closure)));
    std::fprintf(stderr,
                 "[dispatch-stats] sat=%llu gen=%llu typed=%llu fast=%llu "
                 "distinct=%zu overflow=%llu\n",
                 static_cast<unsigned long long>(sat_total),
                 static_cast<unsigned long long>(gen_total),
                 static_cast<unsigned long long>(sat_total - gen_total),
                 static_cast<unsigned long long>(g_dispatch_fast_total.load(std::memory_order_relaxed)),
                 rows.size(),
                 static_cast<unsigned long long>(g_dispatch_stats_overflow.load(std::memory_order_relaxed)));
    std::fprintf(stderr, "[gencall-stats]");
    for (int i = 0; i < kGencallReasons; ++i) {
        uint64_t n = g_gencall_counts[i].load(std::memory_order_relaxed);
        if (n != 0) std::fprintf(stderr, " r%d=%llu", i, static_cast<unsigned long long>(n));
    }
    std::fprintf(stderr, "\n");
    for (const Row& r : rows) {
        std::fprintf(stderr,
                     "[dispatch-stats] fp=0x%llx sat=%llu gen=%llu fast=%llu\n",
                     static_cast<unsigned long long>(r.fp),
                     static_cast<unsigned long long>(r.sat),
                     static_cast<unsigned long long>(r.gen),
                     static_cast<unsigned long long>(r.fast));
    }
    std::fflush(stderr);
}

/// Turns the dispatch census on if ECO_DISPATCH_STATS asks for it, as `closureStatsInit` does for the
/// closure census. Returns whether the census is on.
bool dispatchStatsInit() {
    const char* e = std::getenv("ECO_DISPATCH_STATS");
    if (!e || !*e || std::strcmp(e, "0") == 0) return false;
    g_dispatch_stats_table = new (std::nothrow) DispatchStatsEntry[kDispatchStatsSlots]();
    if (!g_dispatch_stats_table) return false;
    std::atexit(dispatchStatsDumpImpl);
    return true;
}

/// Returns whether the dispatch census is on, deciding it on the first call.
inline bool dispatchStatsEnabled() {
    static const bool enabled = dispatchStatsInit();
    return enabled;
}

/// Counts one event of kind `kind` for the evaluator `evaluator_fp` in the dispatch census, as `closureStatsRecord`
/// counts an allocation. Does nothing while the census is off.
///
/// It reads no Elm heap object and never allocates from the Elm heap, so it is safe anywhere in the apply path; the
/// first call may allocate the table with `new`.
void dispatchStatsRecord(const void* evaluator_fp, DispatchKind kind) {
    if (!dispatchStatsEnabled()) return;
    uint64_t fp = reinterpret_cast<uint64_t>(evaluator_fp);
    if (fp == 0) fp = 1;
    switch (kind) {
        case DispatchKind::Sat:     g_dispatch_sat_total.fetch_add(1, std::memory_order_relaxed); break;
        case DispatchKind::Generic: g_dispatch_gen_total.fetch_add(1, std::memory_order_relaxed); break;
        case DispatchKind::Fast:    g_dispatch_fast_total.fetch_add(1, std::memory_order_relaxed); break;
    }
    size_t idx = (fp >> 3) & (kDispatchStatsSlots - 1);
    for (size_t probe = 0; probe < kDispatchStatsMaxProbe; ++probe) {
        DispatchStatsEntry& entry =
            g_dispatch_stats_table[(idx + probe) & (kDispatchStatsSlots - 1)];
        uint64_t cur = entry.fp.load(std::memory_order_relaxed);
        if (cur == 0) {
            uint64_t expected = 0;
            if (!entry.fp.compare_exchange_strong(expected, fp,
                                                  std::memory_order_relaxed)) {
                if (expected != fp) continue; // another evaluator claimed the slot first
            }
            cur = fp;
        }
        if (cur == fp) {
            switch (kind) {
                case DispatchKind::Sat:     entry.sat.fetch_add(1, std::memory_order_relaxed); break;
                case DispatchKind::Generic: entry.gen.fetch_add(1, std::memory_order_relaxed); break;
                case DispatchKind::Fast:    entry.fast.fetch_add(1, std::memory_order_relaxed); break;
            }
            return;
        }
    }
    g_dispatch_stats_overflow.fetch_add(1, std::memory_order_relaxed);
}

} // anonymous namespace

/// Prints the dispatch census now, for a host that does not exit normally, if the census is on. Only the first dump,
/// this one or the one at exit, can print anything, and a call made before the first event is counted uses it up. Not
/// declared in a header.
extern "C" void eco_dispatch_stats_dump(void) { dispatchStatsDumpImpl(); }

extern "C" void eco_dispatch_stats_fast(void* evaluator_fp) {
    dispatchStatsRecord(evaluator_fp, DispatchKind::Fast);
}

extern "C" void eco_gencall_stats(int32_t reason) {
    if (!dispatchStatsEnabled()) return;
    g_gencall_counts[static_cast<uint32_t>(reason) & (kGencallReasons - 1)].fetch_add(
        1, std::memory_order_relaxed);
}

// ---- Call census ----------------------------------------------------------
//
// Instrumented generated code keeps one counter per call site, with a table of callee names and call
// kinds, and registers each table with `eco_call_census_register`. The counters are the generated code's;
// this file only prints them at exit, and only when ECO_DISPATCH_STATS is set to anything but empty or `0`.
namespace {

/// The number of call kinds. A kind code at or above it is left out of the per-kind totals.
constexpr int kCallCensusKinds = 7;
/// The name of each call kind, indexed by its code. The codes are the code generator's: the order must match its
/// `CallCensusKind`, and nothing checks it.
const char* const kCallCensusKindNames[kCallCensusKinds] = {
    "elm", "kernel", "cap", "helper", "runtime", "extern", "indirect"};

/// One registered call census table: `n` sites, each with a count, a callee name and a kind code. The arrays belong to
/// the code that registered them and must stay valid until the dump.
struct CallCensusTable {
    const uint64_t* counts;  ///< The calls made at each site.
    const char* const* names;  ///< The callee's name at each site.
    const uint8_t* kinds;  ///< The call kind of each site, an index in `kCallCensusKindNames`.
    uint64_t n;  ///< The number of sites.
};

/// Returns the registered call census tables, a reference to one list that lasts until static destruction. Unguarded:
/// registration must happen on one thread at a time. Being a function-local static, the list exists before any static
/// constructor registers a table.
std::vector<CallCensusTable>& callCensusTables() {
    static std::vector<CallCensusTable> tables;
    return tables;
}

/// Whether the call census has been dumped, so that it is dumped once.
std::atomic<bool> g_call_census_dumped{false};

/// Prints the call census to stderr on its first call, if ECO_DISPATCH_STATS is on and a table is
/// registered: the totals per kind, then one row per callee name, its counts summed over every table, in
/// descending count order with ties by name. Later calls print nothing.
void callCensusDumpImpl() {
    if (g_call_census_dumped.exchange(true)) return;
    const char* e = std::getenv("ECO_DISPATCH_STATS");
    if (!e || !*e || std::strcmp(e, "0") == 0) return;
    const auto& tables = callCensusTables();
    if (tables.empty()) return;

    uint64_t perKind[kCallCensusKinds] = {};
    uint64_t sites = 0;
    // One callee can have sites in several tables, and several sites in one; the row takes the kind of
    // the last site seen.
    std::map<std::string, std::pair<uint8_t, uint64_t>> rows;
    for (const CallCensusTable& t : tables) {
        sites += t.n;
        for (uint64_t i = 0; i < t.n; ++i) {
            uint8_t k = t.kinds[i];
            uint64_t c = t.counts[i];
            if (k < kCallCensusKinds) perKind[k] += c;
            auto& row = rows[t.names[i]];
            row.first = k;
            row.second += c;
        }
    }

    std::fprintf(stderr, "[call-census]");
    for (int k = 0; k < kCallCensusKinds; ++k)
        std::fprintf(stderr, " %s=%llu", kCallCensusKindNames[k],
                     static_cast<unsigned long long>(perKind[k]));
    std::fprintf(stderr, " sites=%llu tables=%zu\n",
                 static_cast<unsigned long long>(sites), tables.size());

    std::vector<const std::pair<const std::string, std::pair<uint8_t, uint64_t>>*>
        sorted;
    sorted.reserve(rows.size());
    for (const auto& kv : rows) sorted.push_back(&kv);
    std::sort(sorted.begin(), sorted.end(), [](const auto* a, const auto* b) {
        if (a->second.second != b->second.second)
            return a->second.second > b->second.second;
        return a->first < b->first;
    });
    for (const auto* kv : sorted)
        std::fprintf(stderr, "[call-census] row kind=%s name=%s count=%llu\n",
                     kCallCensusKindNames[kv->second.first % kCallCensusKinds],
                     kv->first.c_str(),
                     static_cast<unsigned long long>(kv->second.second));
    std::fflush(stderr);
}

} // anonymous namespace

/// Registers a call census table of `n` sites: `counts` (`uint64_t[n]`), `names` (`const char*[n]`) and `kinds`
/// (`uint8_t[n]`), and the exit dump with the first table. Not declared in a header: instrumented generated code calls
/// it by name.
///
/// The arrays are kept, not copied, and must stay valid until the process exits. Not synchronised: calls must not
/// overlap one another or the dump.
extern "C" void eco_call_census_register(const void* counts, const void* names,
                                         const void* kinds, uint64_t n) {
    auto& tables = callCensusTables();
    if (tables.empty()) std::atexit(callCensusDumpImpl);
    tables.push_back({static_cast<const uint64_t*>(counts),
                      static_cast<const char* const*>(names),
                      static_cast<const uint8_t*>(kinds), n});
}

/// Prints the call census now, for a host that does not exit normally, if ECO_DISPATCH_STATS is on. Only the first
/// dump, this one or the one at exit, can print anything, and a call made before a table is registered uses it up. Not
/// declared in a header.
extern "C" void eco_call_census_dump(void) { callCensusDumpImpl(); }

//===----------------------------------------------------------------------===//
// Constructor census (ECO_CTOR_CENSUS_OUT)
//===----------------------------------------------------------------------===//

// Always defined, whatever the build, so that code compiled for the census links against every build of the runtime.
extern "C" {
uint64_t eco_ctor_census_alloc[kCtorCensusIds];
uint64_t eco_ctor_census_ssa[kCtorCensusIds];
uint64_t eco_ctor_census_promoted[kCtorCensusIds];
bool eco_ctor_census_on = false;
}

extern "C" void eco_ctor_census_dump(void) {
    const char* path = std::getenv("ECO_CTOR_CENSUS_OUT");
    if (!path || !*path) return;
    // A process that ran no census-compiled code (a test runner whose children ran the program) leaves the file to the
    // process that did.
    bool any = false;
    for (unsigned id = 0; id < kCtorCensusIds && !any; ++id)
        any = (eco_ctor_census_alloc[id] | eco_ctor_census_ssa[id] | eco_ctor_census_promoted[id]) != 0;
    if (!any) return;
    FILE* f = std::fopen(path, "w");
    if (!f) {
        std::fprintf(stderr, "[ctor-census] cannot open %s\n", path);
        return;
    }
    std::fprintf(f, "id\talloc\tssa\tpromoted\n");
    for (unsigned id = 0; id < kCtorCensusIds; ++id) {
        uint64_t a = eco_ctor_census_alloc[id], s = eco_ctor_census_ssa[id], p = eco_ctor_census_promoted[id];
        if (a | s | p)
            std::fprintf(f, "%u\t%llu\t%llu\t%llu\n", id, static_cast<unsigned long long>(a),
                         static_cast<unsigned long long>(s), static_cast<unsigned long long>(p));
    }
    std::fclose(f);
}

extern "C" void eco_ctor_census_mark(HPtr obj, int32_t id) {
    const unsigned i = static_cast<unsigned>(id) & (kCtorCensusIds - 1);
    ++eco_ctor_census_alloc[i];
    void* p = hpointerToPtr(obj.toBits());
    if (p) {
        Header* h = static_cast<Header*>(p);
        h->refcount = (h->refcount & kHashSlotFlag) | i;  // keeps the hash-slot flag
    }
}

extern "C" void eco_ctor_census_count(int32_t id, int32_t which) {
    const unsigned i = static_cast<unsigned>(id) & (kCtorCensusIds - 1);
    if (which == 0) ++eco_ctor_census_alloc[i];
    else ++eco_ctor_census_ssa[i];
}

// The box census. `eco_box_census_note` counts a box and, where the C library has `backtrace`, the stack that made it.
// The counters and the containers are plain, so only one thread may count boxes.

extern "C" {
bool eco_box_census_on = false;
}

namespace {

/// The boxes counted so far: Int, Float and Char, in that order.
uint64_t g_boxCounts[3] = {0, 0, 0};

#if !defined(_WIN32)
/// The most return addresses kept of a stack, innermost first.
constexpr int kBoxStackDepth = 10;
/// A stack that made boxes, by its innermost return addresses above `eco_box_census_note`.
struct BoxStack {
    void* frames[kBoxStackDepth];  ///< The return addresses, innermost first; only the first `depth` count.
    int depth;  ///< The number of addresses in `frames`; 0 where `backtrace` gives none.
    /// Returns whether both have the same addresses in the same order.
    bool operator==(const BoxStack& o) const {
        return depth == o.depth && std::memcmp(frames, o.frames, sizeof(void*) * depth) == 0;
    }
};
/// The hash of a `BoxStack`.
struct BoxStackHash {
    /// Returns a hash of the addresses in `s` (FNV-1a, a word at a time).
    size_t operator()(const BoxStack& s) const {
        uint64_t h = 0xcbf29ce484222325ull;
        for (int i = 0; i < s.depth; ++i) h = (h ^ reinterpret_cast<uint64_t>(s.frames[i])) * 0x100000001b3ull;
        return static_cast<size_t>(h);
    }
};
/// The boxes each stack made: Int, Float and Char, in that order. Null until the census is turned on, and never freed.
std::unordered_map<BoxStack, std::array<uint64_t, 3>, BoxStackHash>* g_boxStacks = nullptr;

/// Returns the symbol of `addr`, demangled. When the dynamic symbol table does not name it, as for a function of an
/// executable that exports none, returns `module+0xoffset`, which can be looked up offline in the module's own symbol
/// table (`scripts/box-census.py`). Returns the plain address when it is in no known module.
std::string boxFrameName(void* addr) {
    Dl_info info{};
    char buf[512];
    if (dladdr(addr, &info)) {
        if (info.dli_sname) {
            int status = 0;
            char* d = abi::__cxa_demangle(info.dli_sname, nullptr, nullptr, &status);
            std::string out = (status == 0 && d) ? d : info.dli_sname;
            std::free(d);
            return out;
        }
        if (info.dli_fname) {
            const char* base = std::strrchr(info.dli_fname, '/');
            std::snprintf(buf, sizeof buf, "%s+0x%lx", base ? base + 1 : info.dli_fname,
                          static_cast<unsigned long>(static_cast<char*>(addr) - static_cast<char*>(info.dli_fbase)));
            return buf;
        }
    }
    std::snprintf(buf, sizeof buf, "%p", addr);
    return buf;
}
#endif

/// Writes the box census to the file that ECO_BOX_CENSUS_OUT names, at exit.
void boxCensusExitDump() { (void)eco_box_census_write(std::getenv("ECO_BOX_CENSUS_OUT")); }

/// A static whose initialiser turns the box census on and registers its exit dump, if ECO_BOX_CENSUS_OUT is set and not
/// empty. The value is not used.
const bool g_box_census_init = [] {
    const char* path = std::getenv("ECO_BOX_CENSUS_OUT");
    if (path && *path) {
        eco_box_census_start();
        std::atexit(boxCensusExitDump);
    }
    return true;
}();

} // anonymous namespace

extern "C" void eco_box_census_start(void) {
    eco_box_census_on = true;
#if !defined(_WIN32)
    if (!g_boxStacks) g_boxStacks = new std::unordered_map<BoxStack, std::array<uint64_t, 3>, BoxStackHash>();
#endif
}

extern "C" void eco_box_census_totals(uint64_t out[3]) {
    for (int i = 0; i < 3; ++i) out[i] = eco_box_census_on ? g_boxCounts[i] : 0;
}

extern "C" int eco_box_census_write(const char* path) {
#if !defined(_WIN32)
    if (!eco_box_census_on || !path || !*path || !g_boxStacks || g_boxStacks->empty()) return -1;
    FILE* f = std::fopen(path, "w");
    if (!f) {
        std::fprintf(stderr, "[box-census] cannot open %s\n", path);
        return -1;
    }
    std::vector<std::pair<const BoxStack*, std::array<uint64_t, 3>>> rows;
    for (const auto& [st, n] : *g_boxStacks) rows.emplace_back(&st, n);
    std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) {
        return a.second[0] + a.second[1] + a.second[2] > b.second[0] + b.second[1] + b.second[2];
    });
    std::fprintf(f, "int\tfloat\tchar\tstack\n");
    for (const auto& [st, n] : rows) {
        std::fprintf(f, "%llu\t%llu\t%llu\t", static_cast<unsigned long long>(n[0]),
                     static_cast<unsigned long long>(n[1]), static_cast<unsigned long long>(n[2]));
        for (int i = 0; i < st->depth; ++i) {
            std::fprintf(f, "%s%s", i ? " < " : "", boxFrameName(st->frames[i]).c_str());
        }
        std::fputc('\n', f);
    }
    std::fclose(f);
    return 0;
#else
    (void)path;
    return -1;
#endif
}

#if ECO_FORBID_PRIMITIVE_BOXES
// The check against boxed primitives, which BoxPolicy.hpp describes.

extern "C" {
bool eco_primitive_boxes_permitted = false;
}

extern "C" [[noreturn]] __attribute__((noinline, cold)) void eco_primitive_box_forbidden(uint32_t tag) {
    const char* type = tag == Tag_Int ? "Int" : tag == Tag_Float ? "Float" : "Char";
    std::fprintf(stderr, "[eco] FATAL: a boxed %s was created (ECO_FORBID_PRIMITIVE_BOXES, REP_BOX_002)\n", type);
#if !defined(_WIN32)
    void* raw[24];
    const int n = backtrace(raw, 24);
    for (int i = 1; i < n; ++i) std::fprintf(stderr, "  #%d %s\n", i - 1, boxFrameName(raw[i]).c_str());
#endif
    std::fflush(stderr);
    std::abort();
}
#endif

extern "C" __attribute__((noinline)) void eco_box_census_note(uint32_t tag) {
    if (!eco_box_census_on) return;
    const int i = tag == Tag_Int ? 0 : tag == Tag_Float ? 1 : 2;
    ++g_boxCounts[i];
#if !defined(_WIN32)
    if (!g_boxStacks) return;
    void* raw[kBoxStackDepth + 1];
    const int n = backtrace(raw, kBoxStackDepth + 1);
    BoxStack st{};
    st.depth = n > 1 ? n - 1 : 0;   // without this function's own frame
    std::memcpy(st.frames, raw + 1, sizeof(void*) * st.depth);
    ++(*g_boxStacks)[st][i];
#endif
}

namespace {

/// A static whose initialiser turns the constructor census on and registers its exit dump, if ECO_CTOR_CENSUS_OUT is
/// set and not empty. The value is not used.
const bool g_ctor_census_init = [] {
    const char* path = std::getenv("ECO_CTOR_CENSUS_OUT");
    if (path && *path) {
        eco_ctor_census_on = true;
        std::atexit(eco_ctor_census_dump);
    }
    return true;
}();

} // anonymous namespace

//===----------------------------------------------------------------------===//
// Kernel evaluator descriptors
//
// The descriptors `ecoDescForKernelEvaluator` interns are `calloc`ed and never freed, and the collector never sees
// them.
//===----------------------------------------------------------------------===//

namespace {

/// The interning key of a kernel descriptor.
struct KernelDescKey {
    Elm::EvalFunction fn;  ///< The evaluator.
    unsigned arity;  ///< Its stage arity.
    unsigned char rk;  ///< Its result kind, 0 to 3.
    /// Returns whether all three members are equal.
    bool operator==(const KernelDescKey& o) const {
        return fn == o.fn && arity == o.arity && rk == o.rk;
    }
};

/// The hash of a `KernelDescKey`.
struct KernelDescKeyHash {
    /// Returns a hash of `k` combining all three of its members.
    size_t operator()(const KernelDescKey& k) const {
        return std::hash<const void*>()(reinterpret_cast<const void*>(k.fn)) * 31
             + k.arity * 7 + k.rk;
    }
};

/// Guards `g_kernel_descs`.
std::mutex g_kernel_desc_mutex;
/// The interned kernel descriptors.
std::unordered_map<KernelDescKey, Elm::EvaluatorDesc*, KernelDescKeyHash>
    g_kernel_descs;

}  // namespace

namespace Elm {

const EvaluatorDesc* ecoDescForKernelEvaluator(EvalFunction fn,
                                               unsigned stage_arity,
                                               unsigned char result_kind) {
    KernelDescKey key{fn, stage_arity, static_cast<unsigned char>(result_kind & 3)};
    std::lock_guard<std::mutex> lock(g_kernel_desc_mutex);
    auto it = g_kernel_descs.find(key);
    if (it != g_kernel_descs.end())
        return it->second;

    // sat[] gets stage_arity + 1 entries, so that an entry indexed by any remaining count is in bounds, but only when
    // stage_arity <= SAT_MAX_ARITY. Above that it has none, and generated code must not read sat[] of such a closure.
    size_t bytes = sizeof(EvaluatorDesc)
                 + (stage_arity <= SAT_MAX_ARITY
                        ? (static_cast<size_t>(stage_arity) + 1) * sizeof(void*)
                        : 0);
    auto* desc = static_cast<EvaluatorDesc*>(std::calloc(1, bytes));
    if (!desc) {
        std::fprintf(stderr, "[eco] FATAL: out of memory interning an "
                             "EvaluatorDesc for a kernel closure\n");
        std::abort();
    }
    desc->generic = fn;
    desc->kinds = 0;
    desc->stage_arity = static_cast<unsigned short>(stage_arity);
    desc->result_kind = static_cast<unsigned char>(result_kind & 3);
    g_kernel_descs.emplace(key, desc);
    return desc;
}

}  // namespace Elm

/// Returns the byte size of a closure with `slots` value slots followed by the extension kind words a capacity of `max`
/// needs, `extWords(max, CLOSURE_HDR_SLOTS)`.
static inline size_t closureBytesFor(uint32_t slots, uint32_t max) {
    return sizeof(Closure)
         + (static_cast<size_t>(slots) + extWords(max, CLOSURE_HDR_SLOTS)) * sizeof(Unboxable);
}
/// Prints a message naming `who` and aborts if `max` exceeds `CLOSURE_MAX_ARITY`.
static inline void closureArityCheck(uint32_t max, const char* who) {
    if (max > CLOSURE_MAX_ARITY) {
        std::fprintf(stderr, "[eco] FATAL: %s: closure arity %u exceeds %u\n",
                     who, max, CLOSURE_MAX_ARITY);
        std::abort();
    }
}
/// Writes the extension kind words of the closure `c`, whose capacity is `max`, after its first `slots` value slots:
/// copied from `ext`, or zeros when `ext` is null. Every one must be written, since a fresh object's payload is not
/// zeroed.
static inline void writeClosureExtWords(Closure* c, uint32_t slots, uint32_t max,
                                        const uint64_t* ext) {
    const uint32_t K = extWords(max, CLOSURE_HDR_SLOTS);
    uint64_t* dst = reinterpret_cast<uint64_t*>(&c->values[slots]);
    for (uint32_t j = 0; j < K; ++j) dst[j] = ext ? ext[j] : 0;
}

extern "C" HPtr eco_alloc_closure_k(void* func_ptr, uint32_t num_captures,
                                    uint8_t result_kind) {
    assert(result_kind <= 3 && "eco_alloc_closure_k: result_kind out of range");
    closureArityCheck(num_captures, "eco_alloc_closure_k");
    closureStatsRecord(func_ptr, /*isExtend=*/false);
    // initHeaderForTag derives header.size from the bytes: n + K.
    size_t size = closureBytesFor(num_captures, num_captures);

    void* obj = eco_alloc_with_roots(Tag_Closure, size, nullptr, 0, 0);
    if (!obj) return HPtr::fromBits(0);

    Closure* closure = static_cast<Closure*>(obj);
    closure->n_values = 0;
    closure->max_values = num_captures;
    closure->result_kind = result_kind;
    closure->unboxed = 0;
    closure->evaluator = reinterpret_cast<const EvaluatorDesc*>(func_ptr);
    writeClosureExtWords(closure, num_captures, num_captures, nullptr);
    return ptrToHPointer(obj);
}

extern "C" HPtr eco_alloc_closure(void* func_ptr, uint32_t num_captures) {
    return eco_alloc_closure_k(func_ptr, num_captures, /*result_kind=*/0);
}

extern "C" HPtr eco_alloc_closure_fn(void* fn, uint32_t num_captures,
                                     uint8_t result_kind) {
    const EvaluatorDesc* desc = ecoDescForKernelEvaluator(
        reinterpret_cast<EvalFunction>(fn), num_captures, result_kind);
    return eco_alloc_closure_k(const_cast<EvaluatorDesc*>(desc), num_captures,
                               result_kind);
}

// One closure can serve every evaluation because a closure that captures nothing is never written: `eco_pap_extend_l`
// copies rather than extending in place.
extern "C" HPtr eco_intern_closure0(void* func_ptr, uint32_t arity,
                                    uint64_t packed) {
    assert(arity <= CLOSURE_HDR_SLOTS && "eco_intern_closure0: arity > CLOSURE_HDR_SLOTS");
    return internLiteral(func_ptr, [&]() -> HPtr {
        closureStatsRecord(func_ptr, /*isExtend=*/false);
        size_t size = sizeof(Header) + 8 + sizeof(const EvaluatorDesc*)
                    + static_cast<size_t>(arity) * sizeof(Unboxable);
        void* obj = allocInternObject(Tag_Closure, size);
        if (!obj) return HPtr::fromBits(0);
        Closure* closure = static_cast<Closure*>(obj);
        // The packed word sits at byte offset 8, after the header.
        std::memcpy(reinterpret_cast<char*>(obj) + 8, &packed,
                    sizeof(uint64_t));
        closure->evaluator = reinterpret_cast<const EvaluatorDesc*>(func_ptr);
        // The collector reads only the first n_values slots, none here, but the allocation does not zero
        // the payload; zeroing it keeps every word of the object defined for anything that walks it whole.
        std::memset(closure->values, 0,
                    static_cast<size_t>(arity) * sizeof(Unboxable));
        return ptrToHPointer(obj);
    });
}

extern "C" HPtr eco_alloc_int(int64_t value) {
    void* obj = eco_alloc_with_roots(Tag_Int, sizeof(ElmInt), nullptr, 0, 0);
    if (!obj) return HPtr::fromBits(0);
    ECO_ASSERT_NO_PRIMITIVE_BOX(Tag_Int);
    if (__builtin_expect(eco_box_census_on, 0)) eco_box_census_note(Tag_Int);
    static_cast<ElmInt*>(obj)->value = value;
    return ptrToHPointer(obj);
}

extern "C" HPtr eco_alloc_float(double value) {
    void* obj = eco_alloc_with_roots(Tag_Float, sizeof(ElmFloat), nullptr, 0, 0);
    if (!obj) return HPtr::fromBits(0);
    ECO_ASSERT_NO_PRIMITIVE_BOX(Tag_Float);
    if (__builtin_expect(eco_box_census_on, 0)) eco_box_census_note(Tag_Float);
    static_cast<ElmFloat*>(obj)->value = value;
    return ptrToHPointer(obj);
}

extern "C" HPtr eco_alloc_char(uint32_t value) {
    void* obj = eco_alloc_with_roots(Tag_Char, sizeof(ElmChar), nullptr, 0, 0);
    if (!obj) return HPtr::fromBits(0);
    ECO_ASSERT_NO_PRIMITIVE_BOX(Tag_Char);
    if (__builtin_expect(eco_box_census_on, 0)) eco_box_census_note(Tag_Char);
    static_cast<ElmChar*>(obj)->value = static_cast<u32>(value);
    return ptrToHPointer(obj);
}

extern "C" HPtr eco_allocate(uint64_t size, uint32_t tag) {
    void* obj = eco_alloc_with_roots(tag, size, nullptr, 0, 0);
    return ptrToHPointer(obj);
}

//===----------------------------------------------------------------------===//
// Fast and slow allocation
//===----------------------------------------------------------------------===//

extern "C" HPtr eco_alloc_custom_fast(uint32_t ctor_id, uint32_t field_count) {
    assert(field_count > 0 &&
           "0-field custom allocation forbidden (HEAP_044): embed a null-cons constant");
    if (field_count > CUSTOM_MAX_FIELDS) ecoFatalWideObject("eco_alloc_custom_fast", field_count);
    size_t size = wideByteSize(Tag_Custom, field_count);
    void* obj = Allocator::instance().allocateFast(size);
    if (!obj) return HPtr::fromBits(0);

    initWideHeader(getHeader(obj), Tag_Custom, field_count);
    Custom* custom = static_cast<Custom*>(obj);
    custom->ctor = ctor_id;
    custom->unboxed = 0;

    return ptrToHPointer(obj);
}

extern "C" HPtr eco_alloc_custom_slow(uint32_t ctor_id, uint32_t field_count) {
    assert(field_count > 0 &&
           "0-field custom allocation forbidden (HEAP_044): embed a null-cons constant");
    if (field_count > CUSTOM_MAX_FIELDS) ecoFatalWideObject("eco_alloc_custom_slow", field_count);
    size_t size = wideByteSize(Tag_Custom, field_count);
    void* obj = Allocator::instance().allocateSlow(size, Tag_Custom);   // initHeaderForTag: n, K, ext zeroed
    if (!obj) return HPtr::fromBits(0);
    assert(getHeader(obj)->size == field_count);

    Custom* custom = static_cast<Custom*>(obj);
    custom->ctor = ctor_id;
    custom->unboxed = 0;

    return ptrToHPointer(obj);
}

extern "C" HPtr eco_alloc_cons_fast(uint64_t head, HPtr tail, uint32_t head_kind) {
    size_t size = sizeof(Cons);
    void* obj = Allocator::instance().allocateFast(size);
    if (!obj) return HPtr::fromBits(0);

    Header* hdr = getHeader(obj);
    std::memset(hdr, 0, sizeof(Header));
    hdr->tag = Tag_Cons;
    hdr->size = static_cast<u32>(size);
    Cons* cons = static_cast<Cons*>(obj);
    cons->header.unboxed = static_cast<u8>(head_kind & 0x3);
    cons->head.i = static_cast<i64>(head);
    uint64_t tail_bits = tail.toBits();
    HPointer tail_hp;
    memcpy(&tail_hp, &tail_bits, sizeof(tail_hp));
    cons->tail = tail_hp;

    return ptrToHPointer(obj);
}

extern "C" HPtr eco_alloc_cons_slow(uint64_t head, HPtr tail, uint32_t head_kind) {
    size_t size = sizeof(Cons);

    // The caller's statepoint relocates the caller's copies of head and tail, not these by-value
    // parameters, so they are rooted here for the allocation.
    uint64_t roots[2] = { head, tail.toBits() };
    uint64_t mask = (head_kind != 0) ? 0x2 : 0x3;

    size_t saved = eco_gc_stack_range_point();
    eco_gc_push_stack_range(roots, 2, mask);

    void* obj = Allocator::instance().allocateSlow(size, Tag_Cons);

    eco_gc_restore_stack_range_point(saved);

    if (!obj) return HPtr::fromBits(0);

    Cons* cons = static_cast<Cons*>(obj);
    cons->header.unboxed = static_cast<u8>(head_kind & 0x3);
    cons->head.i = static_cast<i64>(roots[0]);
    HPointer tail_hp;
    memcpy(&tail_hp, &roots[1], sizeof(tail_hp));
    cons->tail = tail_hp;

    return ptrToHPointer(obj);
}

extern "C" HPtr eco_alloc_tuple2_fast(uint64_t a, uint64_t b, uint32_t unboxed_mask) {
    size_t size = sizeof(Tuple2);
    void* obj = Allocator::instance().allocateFast(size);
    if (!obj) return HPtr::fromBits(0);

    Header* hdr = getHeader(obj);
    std::memset(hdr, 0, sizeof(Header));
    hdr->tag = Tag_Tuple2;
    hdr->size = static_cast<u32>(size);
    Tuple2* tup = static_cast<Tuple2*>(obj);
    tup->header.unboxed = static_cast<u8>(unboxed_mask & 0xF);
    tup->a.i = static_cast<i64>(a);
    tup->b.i = static_cast<i64>(b);

    return ptrToHPointer(obj);
}

extern "C" HPtr eco_alloc_tuple2_slow(uint64_t a, uint64_t b, uint32_t unboxed_mask) {
    size_t size = sizeof(Tuple2);

    // Rooted for the reason eco_alloc_cons_slow gives.
    uint64_t roots[2] = { a, b };
    uint64_t mask = pointerMaskFromKindBitmap(unboxed_mask, 2);

    size_t saved = eco_gc_stack_range_point();
    eco_gc_push_stack_range(roots, 2, mask);

    void* obj = Allocator::instance().allocateSlow(size, Tag_Tuple2);

    eco_gc_restore_stack_range_point(saved);

    if (!obj) return HPtr::fromBits(0);

    Tuple2* tup = static_cast<Tuple2*>(obj);
    tup->header.unboxed = static_cast<u8>(unboxed_mask & 0xF);
    tup->a.i = static_cast<i64>(roots[0]);
    tup->b.i = static_cast<i64>(roots[1]);

    return ptrToHPointer(obj);
}

extern "C" HPtr eco_alloc_tuple3_fast(uint64_t a, uint64_t b, uint64_t c, uint32_t unboxed_mask) {
    size_t size = sizeof(Tuple3);
    void* obj = Allocator::instance().allocateFast(size);
    if (!obj) return HPtr::fromBits(0);

    Header* hdr = getHeader(obj);
    std::memset(hdr, 0, sizeof(Header));
    hdr->tag = Tag_Tuple3;
    hdr->size = static_cast<u32>(size);
    Tuple3* tup = static_cast<Tuple3*>(obj);
    tup->header.unboxed = static_cast<u8>(unboxed_mask & 0x3F);
    tup->a.i = static_cast<i64>(a);
    tup->b.i = static_cast<i64>(b);
    tup->c.i = static_cast<i64>(c);

    return ptrToHPointer(obj);
}

extern "C" HPtr eco_alloc_tuple3_slow(uint64_t a, uint64_t b, uint64_t c, uint32_t unboxed_mask) {
    size_t size = sizeof(Tuple3);

    // Rooted for the reason eco_alloc_cons_slow gives.
    uint64_t roots[3] = { a, b, c };
    uint64_t mask = pointerMaskFromKindBitmap(unboxed_mask, 3);

    size_t saved = eco_gc_stack_range_point();
    eco_gc_push_stack_range(roots, 3, mask);

    void* obj = Allocator::instance().allocateSlow(size, Tag_Tuple3);

    eco_gc_restore_stack_range_point(saved);

    if (!obj) return HPtr::fromBits(0);

    Tuple3* tup = static_cast<Tuple3*>(obj);
    tup->header.unboxed = static_cast<u8>(unboxed_mask & 0x3F);
    tup->a.i = static_cast<i64>(roots[0]);
    tup->b.i = static_cast<i64>(roots[1]);
    tup->c.i = static_cast<i64>(roots[2]);

    return ptrToHPointer(obj);
}

extern "C" HPtr eco_alloc_record_fast(uint32_t field_count, uint64_t unboxed_bitmap) {
    if (field_count > RECORD_MAX_FIELDS) ecoFatalWideObject("eco_alloc_record_fast", field_count);
    size_t size = wideByteSize(Tag_Record, field_count);
    void* obj = Allocator::instance().allocateFast(size);
    if (!obj) return HPtr::fromBits(0);

    initWideHeader(getHeader(obj), Tag_Record, field_count);
    Record* rec = static_cast<Record*>(obj);
    rec->unboxed = unboxed_bitmap;

    return ptrToHPointer(obj);
}

extern "C" HPtr eco_alloc_record_slow(uint32_t field_count, uint64_t unboxed_bitmap) {
    if (field_count > RECORD_MAX_FIELDS) ecoFatalWideObject("eco_alloc_record_slow", field_count);
    size_t size = wideByteSize(Tag_Record, field_count);
    void* obj = Allocator::instance().allocateSlow(size, Tag_Record);   // initHeaderForTag: n, K, ext zeroed
    if (!obj) return HPtr::fromBits(0);

    Record* rec = static_cast<Record*>(obj);
    assert(rec->header.size == field_count);
    rec->unboxed = unboxed_bitmap;

    return ptrToHPointer(obj);
}

extern "C" HPtr eco_alloc_string_fast(uint32_t length) {
    size_t size = flatStringByteSize(length, sizeof(u16));
    void* obj = Allocator::instance().allocateFast(size);
    if (!obj) return HPtr::fromBits(0);

    Header* hdr = getHeader(obj);
    zeroNewObject(hdr, size);
    hdr->tag = Tag_String;
    hdr->size = length;
    initStringHashSlot(obj);

    return ptrToHPointer(obj);
}

extern "C" HPtr eco_alloc_string_slow(uint32_t length) {
    size_t size = flatStringByteSize(length, sizeof(u16));
    void* obj = Allocator::instance().allocateSlow(size, Tag_String);
    if (!obj) return HPtr::fromBits(0);

    ElmString* str = static_cast<ElmString*>(obj);
    str->header.size = length;
    initStringHashSlot(str);

    return ptrToHPointer(obj);
}

extern "C" HPtr eco_alloc_closure_fast(void* func_ptr, uint32_t num_captures) {
    closureArityCheck(num_captures, "eco_alloc_closure_fast");
    size_t size = closureBytesFor(num_captures, num_captures);
    void* obj = Allocator::instance().allocateFast(size);
    if (!obj) return HPtr::fromBits(0);
    closureStatsRecord(func_ptr, /*isExtend=*/false);

    Header* hdr = getHeader(obj);
    zeroNewObject(hdr, size);
    hdr->tag = Tag_Closure;
    hdr->size = (size - sizeof(Closure)) / sizeof(Unboxable);   // n + K
    Closure* closure = static_cast<Closure*>(obj);
    closure->n_values = 0;
    closure->max_values = num_captures;
    closure->result_kind = 0;
    closure->unboxed = 0;
    closure->evaluator = reinterpret_cast<const EvaluatorDesc*>(func_ptr);
    writeClosureExtWords(closure, num_captures, num_captures, nullptr);

    return ptrToHPointer(obj);
}

extern "C" HPtr eco_alloc_closure_slow(void* func_ptr, uint32_t num_captures) {
    closureArityCheck(num_captures, "eco_alloc_closure_slow");
    size_t size = closureBytesFor(num_captures, num_captures);
    void* obj = Allocator::instance().allocateSlow(size, Tag_Closure);
    if (!obj) return HPtr::fromBits(0);
    closureStatsRecord(func_ptr, /*isExtend=*/false);

    Closure* closure = static_cast<Closure*>(obj);
    closure->n_values = 0;
    closure->max_values = num_captures;
    closure->result_kind = 0;
    closure->unboxed = 0;
    closure->evaluator = reinterpret_cast<const EvaluatorDesc*>(func_ptr);
    writeClosureExtWords(closure, num_captures, num_captures, nullptr);

    return ptrToHPointer(obj);
}

extern "C" HPtr eco_alloc_int_fast(int64_t value) {
    void* obj = Allocator::instance().allocateFast(sizeof(ElmInt));
    if (!obj) return HPtr::fromBits(0);

    Header* hdr = getHeader(obj);
    std::memset(hdr, 0, sizeof(Header));
    hdr->tag = Tag_Int;
    hdr->size = static_cast<u32>(sizeof(ElmInt));
    ElmInt* elmInt = static_cast<ElmInt*>(obj);
    elmInt->value = value;

    ECO_ASSERT_NO_PRIMITIVE_BOX(Tag_Int);
    if (__builtin_expect(eco_box_census_on, 0)) eco_box_census_note(Tag_Int);
    return ptrToHPointer(obj);
}

extern "C" HPtr eco_alloc_int_slow(int64_t value) {
    void* obj = Allocator::instance().allocateSlow(sizeof(ElmInt), Tag_Int);
    if (!obj) return HPtr::fromBits(0);

    ElmInt* elmInt = static_cast<ElmInt*>(obj);
    elmInt->value = value;

    ECO_ASSERT_NO_PRIMITIVE_BOX(Tag_Int);
    if (__builtin_expect(eco_box_census_on, 0)) eco_box_census_note(Tag_Int);
    return ptrToHPointer(obj);
}

extern "C" HPtr eco_alloc_float_fast(double value) {
    void* obj = Allocator::instance().allocateFast(sizeof(ElmFloat));
    if (!obj) return HPtr::fromBits(0);

    Header* hdr = getHeader(obj);
    std::memset(hdr, 0, sizeof(Header));
    hdr->tag = Tag_Float;
    hdr->size = static_cast<u32>(sizeof(ElmFloat));
    ElmFloat* elmFloat = static_cast<ElmFloat*>(obj);
    elmFloat->value = value;

    ECO_ASSERT_NO_PRIMITIVE_BOX(Tag_Float);
    if (__builtin_expect(eco_box_census_on, 0)) eco_box_census_note(Tag_Float);
    return ptrToHPointer(obj);
}

extern "C" HPtr eco_alloc_float_slow(double value) {
    void* obj = Allocator::instance().allocateSlow(sizeof(ElmFloat), Tag_Float);
    if (!obj) return HPtr::fromBits(0);

    ElmFloat* elmFloat = static_cast<ElmFloat*>(obj);
    elmFloat->value = value;

    ECO_ASSERT_NO_PRIMITIVE_BOX(Tag_Float);
    if (__builtin_expect(eco_box_census_on, 0)) eco_box_census_note(Tag_Float);
    return ptrToHPointer(obj);
}

extern "C" HPtr eco_alloc_char_fast(uint32_t value) {
    void* obj = Allocator::instance().allocateFast(sizeof(ElmChar));
    if (!obj) return HPtr::fromBits(0);

    Header* hdr = getHeader(obj);
    std::memset(hdr, 0, sizeof(Header));
    hdr->tag = Tag_Char;
    hdr->size = static_cast<u32>(sizeof(ElmChar));
    ElmChar* elmChar = static_cast<ElmChar*>(obj);
    elmChar->value = static_cast<u32>(value);

    ECO_ASSERT_NO_PRIMITIVE_BOX(Tag_Char);
    if (__builtin_expect(eco_box_census_on, 0)) eco_box_census_note(Tag_Char);
    return ptrToHPointer(obj);
}

extern "C" HPtr eco_alloc_char_slow(uint32_t value) {
    void* obj = Allocator::instance().allocateSlow(sizeof(ElmChar), Tag_Char);
    if (!obj) return HPtr::fromBits(0);

    ElmChar* elmChar = static_cast<ElmChar*>(obj);
    elmChar->value = static_cast<u32>(value);

    ECO_ASSERT_NO_PRIMITIVE_BOX(Tag_Char);
    if (__builtin_expect(eco_box_census_on, 0)) eco_box_census_note(Tag_Char);
    return ptrToHPointer(obj);
}

extern "C" void* eco_gc_alloc_region_fast(size_t total) {
    return Allocator::instance().allocateFast(total);
}

extern "C" void* eco_gc_alloc_region_slow(size_t total) {
    return Allocator::instance().allocateRegionSlow(total);
}

extern "C" void eco_alloc_closure_group_l(
    uint64_t numSiblings,
    const void* const* evaluators,
    const uint32_t* arities,
    const uint32_t* numCaptured,
    const uint64_t* hdrKinds,
    const uint64_t* extKinds,
    const uint32_t* extOffsets,
    const uint8_t*  resultKinds,
    const uint32_t* captureOffsets,
    const uint64_t* captures,
    const uint64_t* crossEdges,
    uint64_t numCrossEdges,
    uint64_t* outClosures) {
    // Each sibling gets room for its full capacity, not only its captures.
    size_t totalBytes = 0;
    for (uint64_t i = 0; i < numSiblings; ++i) {
        closureArityCheck(arities[i], "eco_alloc_closure_group_l");
        assert(extOffsets[i + 1] - extOffsets[i] == extWords(arities[i], CLOSURE_HDR_SLOTS) &&
               "eco_alloc_closure_group_l: ext word count != extWords(arity)");
        totalBytes += closureBytesFor(arities[i], arities[i]);
    }

    void* region = eco_gc_alloc_region_fast(totalBytes);
    if (!region) {
        region = eco_gc_alloc_region_slow(totalBytes);
    }

    // Every sibling's HPointer must be known before the edges between siblings can be written, so the
    // objects are built first and the edges second.
    char* cursor = static_cast<char*>(region);
    for (uint64_t i = 0; i < numSiblings; ++i) {
        const uint32_t arity = arities[i];
        const uint32_t nc = numCaptured[i];
        const size_t perSibling = closureBytesFor(arity, arity);

        void* obj = cursor;
        Header* hdr = getHeader(obj);
        zeroNewObject(hdr, perSibling);
        hdr->tag = Tag_Closure;
        hdr->size = static_cast<u32>(
            (perSibling - sizeof(Closure)) / sizeof(Unboxable));   // arity + K

        Closure* closure = static_cast<Closure*>(obj);
        closure->n_values = nc;
        closure->max_values = arity;
        closure->result_kind = resultKinds[i] & 0x3;
        closure->unboxed = hdrKinds[i];
        closure->evaluator = reinterpret_cast<const EvaluatorDesc*>(evaluators[i]);
        writeClosureExtWords(closure, arity, arity, extKinds + extOffsets[i]);
        closureStatsRecord(evaluators[i], /*isExtend=*/false);

        const uint32_t capStart = captureOffsets[i];
        const uint32_t capEnd = captureOffsets[i + 1];
        for (uint32_t k = capStart, slot = 0; k < capEnd; ++k, ++slot) {
            closure->values[slot].i = static_cast<i64>(captures[k]);
        }

        outClosures[i] = ptrToHPointer(obj).toBits();
        cursor += perSibling;
    }

    for (uint64_t e = 0; e < numCrossEdges; ++e) {
        const uint64_t producer = crossEdges[3 * e + 0];
        const uint64_t consumer = crossEdges[3 * e + 1];
        const uint64_t slot     = crossEdges[3 * e + 2];

        Closure* consumerClosure = static_cast<Closure*>(
            hpointerToPtr(outClosures[consumer]));
        consumerClosure->values[slot].i = static_cast<i64>(outClosures[producer]);
    }
}

//===----------------------------------------------------------------------===//
// Init-at-pointer Functions (for group allocation)
//===----------------------------------------------------------------------===//

extern "C" HPtr eco_init_cons_at(void* obj, uint64_t head, HPtr tail, uint32_t head_kind) {
    Header* hdr = getHeader(obj);
    std::memset(hdr, 0, sizeof(Header));
    hdr->tag = Tag_Cons;
    hdr->size = static_cast<u32>(sizeof(Cons));
    Cons* cons = static_cast<Cons*>(obj);
    cons->header.unboxed = static_cast<u8>(head_kind & 0x3);
    cons->head.i = static_cast<i64>(head);
    uint64_t tail_bits = tail.toBits();
    HPointer tail_hp;
    memcpy(&tail_hp, &tail_bits, sizeof(tail_hp));
    cons->tail = tail_hp;

    return ptrToHPointer(obj);
}

extern "C" HPtr eco_init_tuple2_at(void* obj, uint64_t a, uint64_t b, uint32_t unboxed_mask) {
    Header* hdr = getHeader(obj);
    std::memset(hdr, 0, sizeof(Header));
    hdr->tag = Tag_Tuple2;
    hdr->size = static_cast<u32>(sizeof(Tuple2));
    Tuple2* tup = static_cast<Tuple2*>(obj);
    tup->header.unboxed = static_cast<u8>(unboxed_mask & 0xF);
    tup->a.i = static_cast<i64>(a);
    tup->b.i = static_cast<i64>(b);
    return ptrToHPointer(obj);
}

extern "C" HPtr eco_init_tuple3_at(void* obj, uint64_t a, uint64_t b, uint64_t c, uint32_t unboxed_mask) {
    Header* hdr = getHeader(obj);
    std::memset(hdr, 0, sizeof(Header));
    hdr->tag = Tag_Tuple3;
    hdr->size = static_cast<u32>(sizeof(Tuple3));
    Tuple3* tup = static_cast<Tuple3*>(obj);
    tup->header.unboxed = static_cast<u8>(unboxed_mask & 0x3F);
    tup->a.i = static_cast<i64>(a);
    tup->b.i = static_cast<i64>(b);
    tup->c.i = static_cast<i64>(c);
    return ptrToHPointer(obj);
}

extern "C" HPtr eco_init_record_at(void* obj, uint32_t field_count, uint64_t unboxed_bitmap) {
    initWideHeader(getHeader(obj), Tag_Record, field_count);
    Record* rec = static_cast<Record*>(obj);
    rec->unboxed = unboxed_bitmap;
    return ptrToHPointer(obj);
}

extern "C" HPtr eco_init_custom_at(void* obj, uint32_t ctor_id, uint32_t field_count) {
    initWideHeader(getHeader(obj), Tag_Custom, field_count);
    Custom* custom = static_cast<Custom*>(obj);
    custom->ctor = ctor_id;
    custom->unboxed = 0;
    return ptrToHPointer(obj);
}

extern "C" HPtr eco_init_string_at(void* obj, uint32_t length) {
    Header* hdr = getHeader(obj);
    zeroNewObject(hdr, flatStringByteSize(length, sizeof(u16)));
    hdr->tag = Tag_String;
    hdr->size = length;
    initStringHashSlot(obj);
    return ptrToHPointer(obj);
}

//===----------------------------------------------------------------------===//
// Stale-pointer validator
//===----------------------------------------------------------------------===//

extern "C" void eco_validate_nursery_hptr_bits(uint64_t bits) {
    alloc::validateNurseryHPtrBits(bits);
}

//===----------------------------------------------------------------------===//
// Field Store Functions
//===----------------------------------------------------------------------===//

extern "C" void eco_store_field(HPtr obj_hptr, uint32_t index, HPtr value) {
    alloc::validateNurseryHPtrBits(value.toBits());
    void* obj = hpointerToPtr(obj_hptr.toBits());
    if (!obj) return;

    Header* header = static_cast<Header*>(obj);

    uint64_t value_bits = value.toBits();
    switch (header->tag) {
        case Tag_Custom: {
            Custom* custom = static_cast<Custom*>(obj);
            custom->values[index].i = static_cast<i64>(value_bits);
            break;
        }
        case Tag_Tuple2: {
            Tuple2* tuple = static_cast<Tuple2*>(obj);
            Unboxable* field = (index == 0) ? &tuple->a : &tuple->b;
            field->i = static_cast<i64>(value_bits);
            break;
        }
        case Tag_Tuple3: {
            Tuple3* tuple = static_cast<Tuple3*>(obj);
            Unboxable* field = (index == 0) ? &tuple->a : (index == 1) ? &tuple->b : &tuple->c;
            field->i = static_cast<i64>(value_bits);
            break;
        }
        case Tag_Cons: {
            Cons* cons = static_cast<Cons*>(obj);
            if (index == 0) {
                cons->head.i = static_cast<i64>(value_bits);
            } else {
                cons->tail = hpFromBits(value_bits);
            }
            break;
        }
        case Tag_Closure: {
            // The collector traces a closure's first n_values slots only, and this store does not change n_values, so a
            // value it writes at or above n_values is not traced. Raising n_values to index + 1 would not help either:
            // any unwritten slot below `index` would then be traced. closureCapture appends at n_values instead.
            assert(false && "eco_store_field on a Closure: use closureCapture");
            Closure* closure = static_cast<Closure*>(obj);
            closure->values[index].i = static_cast<i64>(value_bits);
            break;
        }
        default:
            fprintf(stderr, "eco_store_field: unknown object type %d\n", header->tag);
            break;
    }
}

extern "C" void eco_store_field_i64(HPtr obj_hptr, uint32_t index, int64_t value) {
    void* obj = hpointerToPtr(obj_hptr.toBits());
    if (!obj) return;

    Header* header = static_cast<Header*>(obj);

    switch (header->tag) {
        case Tag_Custom: {
            Custom* custom = static_cast<Custom*>(obj);
            custom->values[index].i = value;
            break;
        }
        case Tag_Tuple2: {
            Tuple2* tuple = static_cast<Tuple2*>(obj);
            if (index == 0) tuple->a.i = value;
            else tuple->b.i = value;
            break;
        }
        case Tag_Tuple3: {
            Tuple3* tuple = static_cast<Tuple3*>(obj);
            if (index == 0) tuple->a.i = value;
            else if (index == 1) tuple->b.i = value;
            else tuple->c.i = value;
            break;
        }
        case Tag_Cons: {
            Cons* cons = static_cast<Cons*>(obj);
            if (index == 0) cons->head.i = value;
            break;
        }
        case Tag_Closure: {
            // See eco_store_field's Tag_Closure arm: use closureCapture.
            assert(false && "eco_store_field_i64 on a Closure: use closureCapture");
            Closure* closure = static_cast<Closure*>(obj);
            closure->values[index].i = value;
            break;
        }
        default:
            fprintf(stderr, "eco_store_field_i64: unknown object type %d\n", header->tag);
            break;
    }
}

extern "C" void eco_store_field_f64(HPtr obj_hptr, uint32_t index, double value) {
    void* obj = hpointerToPtr(obj_hptr.toBits());
    if (!obj) return;

    Header* header = static_cast<Header*>(obj);

    switch (header->tag) {
        case Tag_Custom: {
            Custom* custom = static_cast<Custom*>(obj);
            custom->values[index].f = value;
            break;
        }
        case Tag_Tuple2: {
            Tuple2* tuple = static_cast<Tuple2*>(obj);
            if (index == 0) tuple->a.f = value;
            else tuple->b.f = value;
            break;
        }
        case Tag_Tuple3: {
            Tuple3* tuple = static_cast<Tuple3*>(obj);
            if (index == 0) tuple->a.f = value;
            else if (index == 1) tuple->b.f = value;
            else tuple->c.f = value;
            break;
        }
        case Tag_Closure: {
            // See eco_store_field's Tag_Closure arm: use closureCapture.
            assert(false && "eco_store_field_f64 on a Closure: use closureCapture");
            Closure* closure = static_cast<Closure*>(obj);
            closure->values[index].f = value;
            break;
        }
        default:
            fprintf(stderr, "eco_store_field_f64: unknown object type %d\n", header->tag);
            break;
    }
}

//===----------------------------------------------------------------------===//
// Closure Operations
//===----------------------------------------------------------------------===//

namespace {

/// The largest parameter count whose all-boxed layout `getAllBoxedLayout` takes from the static table.
constexpr unsigned kStaticBoxedLayouts = 64;
/// The number of result kinds, `PK_Boxed` to `PK_Char`.
constexpr unsigned kNumResultKinds = 4;

/// Returns the all-boxed layouts for every result kind and every parameter count from 0 to `kStaticBoxedLayouts`, in a
/// member `data` indexed `[result kind][count]`. Evaluated at compile time.
constexpr auto buildAllBoxedLayouts() {
    struct Holder {
        EvalParamLayoutN<kStaticBoxedLayouts> data[kNumResultKinds][kStaticBoxedLayouts + 1];
    };
    Holder h{};
    for (unsigned k = 0; k < kNumResultKinds; ++k) {
        for (unsigned n = 0; n <= kStaticBoxedLayouts; ++n) {
            h.data[k][n].num_params = static_cast<unsigned short>(n);
            h.data[k][n].result_kind = static_cast<unsigned char>(k);
            // kinds[] are PK_Boxed (0) from value-initialisation.
        }
    }
    return h;
}
/// The static table of all-boxed layouts, as `buildAllBoxedLayouts` returns it.
constexpr auto kAllBoxedLayoutsHolder = buildAllBoxedLayouts();

/// Guards `g_wide_boxed_layouts`.
std::mutex g_wide_boxed_layout_mutex;
/// The all-boxed layouts of more than `kStaticBoxedLayouts` parameters, keyed `(K << 16) | n`, each a buffer of `4 + n`
/// bytes. Entries are never removed, so a returned layout stays valid until static objects are destroyed at exit.
std::unordered_map<uint32_t, std::unique_ptr<unsigned char[]>> g_wide_boxed_layouts;

} // anonymous namespace

namespace Elm {
const EvalParamLayout* getAllBoxedLayout(unsigned n, uint8_t K) {
    assert(n <= CLOSURE_MAX_ARITY && "getAllBoxedLayout: n exceeds CLOSURE_MAX_ARITY");
    if (K >= kNumResultKinds) K = 0;
    if (n <= kStaticBoxedLayouts)
        return asLayout(&kAllBoxedLayoutsHolder.data[K][n]);
    const uint32_t key = (static_cast<uint32_t>(K) << 16) | n;
    std::lock_guard<std::mutex> lock(g_wide_boxed_layout_mutex);
    auto& slot = g_wide_boxed_layouts[key];
    if (!slot) {
        slot.reset(new unsigned char[4 + n]());   // zeroed: every kind PK_Boxed
        auto* l = reinterpret_cast<EvalParamLayout*>(slot.get());
        l->num_params = static_cast<unsigned short>(n);
        l->result_kind = K;
    }
    return reinterpret_cast<const EvalParamLayout*>(slot.get());
}
} // namespace Elm

extern "C" HPtr eco_apply_closure(HPtr closure_hptr, uint64_t* args, uint32_t num_args) {
    void* closure_ptr = hpointerToPtr(closure_hptr.toBits());
    uint8_t K = closure_ptr ? static_cast<Closure*>(closure_ptr)->result_kind : 0;
    const EvalParamLayout* layout =
        (num_args == 0) ? nullptr : getAllBoxedLayout(num_args, K);
    return eco_apply_closure_typed(closure_hptr,
                                   reinterpret_cast<int64_t*>(args),
                                   num_args, layout);
}

namespace {

/// Writes the arguments for calling the closure `closure_bits_inout` with the `num_newargs` arguments in `new_args`
/// into `combined_args`: its captured values, then the arguments converted from the kinds `layout` gives them (all
/// boxed when null) to the kinds of their slots. Returns the closure's address.
///
/// The arguments must exactly fill the closure (asserted), and `combined_args` must hold `max_values` entries. Boxing
/// an argument allocates and may collect, so the caller must first root `closure_bits_inout`, `combined_args` and, when
/// `layout` is not null, the boxed entries of `new_args`; the closure is resolved again after each boxing, so the
/// returned address is current. `max_values_out` receives the capacity and `kinds_out` a copy of the closure's kinds.
/// Two different primitive kinds are passed through unchanged, as in `convertArgToSlotKind`.
inline Closure* spliceArgsForSaturatedCall(uint64_t& closure_bits_inout,
                                            uint64_t* new_args,
                                            uint32_t num_newargs,
                                            const EvalParamLayout* layout,
                                            void** combined_args,
                                            uint32_t& max_values_out,
                                            ClosureKinds& kinds_out);

/// Aborts, in every build, with a message that a closure returned a boxed result where a raw Int, Float or Char is
/// wanted.
///
/// A closure must have the kinds of its Elm type, so one whose Elm result is one of those three returns it raw. There
/// is no conversion.
[[noreturn]] static void boxedPrimitiveResultDefect() {
    canonicalKindDefect("a closure returned an Int, Float or Char boxed", "eco_apply_closure_eval");
}

/// Calls the closure `closure_bits`, whose evaluator returns kind `K`, with its captured values and the `num_args`
/// arguments in `typed_args` (kinds from `args_layout`), and writes the result, converted to `desired_kind`, to
/// `result_slot` as `eco_apply_closure_eval` does. May collect.
///
/// The arguments must exactly fill the closure (asserted), and `K` must be the closure's own result kind, because the
/// evaluator is called through the function type it names. This function roots its own copy of `closure_bits` and the
/// argument array it builds; the caller must root the boxed entries of `typed_args` when `args_layout` is not null.
void invokeSaturatedTyped(uint64_t closure_bits,
                          int64_t* typed_args,
                          uint32_t num_args,
                          const EvalParamLayout* args_layout,
                          uint8_t K,
                          uint8_t desired_kind,
                          void* result_slot);

/// Handles the common case of `eco_apply_closure_eval`: the closure's capacity is at most 16, the arguments exactly
/// fill it, each already has the kind of its slot, and the result is not one primitive kind wanted as another. Calls
/// the closure's evaluator straight from an argument array on the stack, without the general path's kind snapshot,
/// zeroing and per-argument conversion, and returns true. Returns false, having done nothing, when the case does not
/// apply; it never applies in `ECO_HEAP_VALIDATE` builds or while the dispatch census is on. May collect.
///
/// `num_args` must be the closure's remaining count, and `K` its result kind. The result is converted as
/// `eco_apply_closure_eval` says, so a boxed result wanted as a primitive aborts after the call.
///
/// Nothing allocates between reading the closure and the call, so the closure needs no root. The argument array is
/// rooted for the call, for an evaluator that reads it after a collection. `typed_args` is not rooted, so its boxed
/// entries may be stale afterwards.
inline bool tryInvokeSaturatedDirect(Closure* closure,
                                     int64_t* typed_args,
                                     uint32_t num_args,
                                     const EvalParamLayout* args_layout,
                                     uint8_t K,
                                     uint8_t desired_kind,
                                     void* result_slot) {
#if ECO_HEAP_VALIDATE
    // The general path checks each boxed argument for staleness; validating builds keep that.
    return false;
#endif
    // The most argument slots handled here.
    constexpr uint32_t kMaxDirect = 16;
    const uint32_t n_values = closure->n_values;
    const uint32_t max_values = closure->max_values;
    if (max_values > kMaxDirect || max_values >= CLOSURE_HDR_SLOTS) return false;
    if (!(desired_kind == K || desired_kind == 0 || K == 0)) return false;
    if (dispatchStatsEnabled()) return false;

    uint64_t args[kMaxDirect];
    uint64_t pointerMask = 0;
    for (uint32_t i = 0; i < n_values; ++i) {
        args[i] = static_cast<uint64_t>(closure->values[i].i);
        if (closureSlotKind(closure, i) == 0) pointerMask |= uint64_t{1} << i;
    }
    for (uint32_t i = 0; i < num_args; ++i) {
        const uint32_t slot = n_values + i;
        const uint32_t slotKind = closureSlotKind(closure, slot);
        const uint32_t callerKind = args_layout ? (args_layout->kinds[i] & 0x3u) : 0u;
        if (slotKind != callerKind) return false;
        args[slot] = static_cast<uint64_t>(typed_args[i]);
        if (slotKind == 0) pointerMask |= uint64_t{1} << slot;
    }

    EcoRootMark saved_range = ecoRootMark();
    if (pointerMask) eco_gc_push_stack_range(args, max_values, pointerMask);
    void* eval = reinterpret_cast<void*>(closure->evaluator->generic);
    void** argv = reinterpret_cast<void**>(args);
    switch (K) {
        case 0: {
            using FnT = void* (*)(void**);
            HPtr boxed = HPtr::fromBits(reinterpret_cast<uint64_t>(reinterpret_cast<FnT>(eval)(argv)));
            ecoRootRelease(saved_range);
            if (desired_kind != 0) boxedPrimitiveResultDefect();
            *static_cast<HPtr*>(result_slot) = boxed;
            return true;
        }
        case 1: {
            using FnT = int64_t (*)(void**);
            int64_t r = reinterpret_cast<FnT>(eval)(argv);
            ecoRootRelease(saved_range);
            if (desired_kind == 1) *static_cast<int64_t*>(result_slot) = r;
            else *static_cast<HPtr*>(result_slot) = eco_alloc_int(r);
            return true;
        }
        case 2: {
            using FnT = double (*)(void**);
            double r = reinterpret_cast<FnT>(eval)(argv);
            ecoRootRelease(saved_range);
            if (desired_kind == 2) *static_cast<double*>(result_slot) = r;
            else *static_cast<HPtr*>(result_slot) = eco_alloc_float(r);
            return true;
        }
        case 3: {
            using FnT = uint32_t (*)(void**);
            uint32_t r = reinterpret_cast<FnT>(eval)(argv);
            ecoRootRelease(saved_range);
            if (desired_kind == 3) *static_cast<uint32_t*>(result_slot) = r;
            else *static_cast<HPtr*>(result_slot) = eco_alloc_char(r);
            return true;
        }
        default:
            ecoRootRelease(saved_range);
            return false;
    }
}

} // anonymous namespace

extern "C" void eco_apply_closure_eval(HPtr closure_hptr,
                                       int64_t* typed_args,
                                       uint32_t num_args,
                                       const EvalParamLayout* args_layout,
                                       void* result_slot,
                                       uint8_t desired_kind) {
    assert(desired_kind <= 3 && "eco_apply_closure_eval: desired_kind out of range");
#if ECO_HEAP_VALIDATE
    // No Elm code may run inside a host callback: the stack walk would start below the frames this call makes and miss
    // their roots.
    if (ThreadLocalHeap* h = Allocator::instance().getCurrentThreadHeap(); h && h->hostBoundary() != nullptr) {
        std::fprintf(stderr, "[gc] FATAL: Elm code called inside a host callback (HEAP_096)\n");
        std::fflush(stderr);
        std::abort();
    }
#endif

    uint64_t closure_bits = closure_hptr.toBits();
    void* closure_ptr = hpointerToPtr(closure_bits);
    if (!closure_ptr) {
        switch (desired_kind) {
            case 0: *static_cast<HPtr*>(result_slot) = HPtr::fromBits(0); break;
            case 1: *static_cast<int64_t*>(result_slot) = 0; break;
            case 2: *static_cast<double*>(result_slot) = 0.0; break;
            case 3: *static_cast<uint32_t*>(result_slot) = 0; break;
        }
        return;
    }

    Closure* closure = static_cast<Closure*>(closure_ptr);
    uint32_t n_values = closure->n_values;
    uint32_t max_values = closure->max_values;
    assert(max_values <= CLOSURE_MAX_ARITY && "max_values exceeds the 11-bit field cap");
    uint32_t remaining = max_values - n_values;

    // The closure's own result kind, not the layout's: a layout's comes from the call site's static type, which for a
    // curried closure can name a later stage's result rather than this one's.
    uint8_t K = closure->result_kind;
    assert(K <= 3 && "eco_apply_closure_eval: closure result_kind out of range");

    if (num_args == 0) {
        assert(desired_kind == 0 &&
               "eco_apply_closure_eval: no-op apply requires PK_Boxed desired_kind");
        *static_cast<HPtr*>(result_slot) = closure_hptr;
        return;
    }

    if (num_args == remaining && tryInvokeSaturatedDirect(closure, typed_args, num_args, args_layout, K,
                                                          desired_kind, result_slot)) {
        return;
    }

    EcoRootMark saved_range = ecoRootMark();
    ecoRoot1Push(reinterpret_cast<HPointer*>(&closure_bits));
    if (num_args > 0 && args_layout) {
        pushRootsByKinds(reinterpret_cast<uint64_t*>(typed_args), num_args,
                         [&](uint32_t i) { return args_layout->kinds[i]; });
    }

#if ECO_HEAP_VALIDATE
    // Resolving each boxed argument runs the resolve-time stale-pointer check, which catches a caller that
    // held an argument unrooted across an allocation.
    for (uint32_t dbg_i = 0; dbg_i < num_args; ++dbg_i) {
        uint8_t kind = args_layout ? args_layout->kinds[dbg_i] : 0;
        if (kind != 0) continue;
        uint64_t raw = static_cast<uint64_t>(typed_args[dbg_i]);
        HPointer hp;
        memcpy(&hp, &raw, sizeof(hp));
        if (hp.ptr_ind == 0 && hp.ptr != 0) {
            hpointerToPtr(raw);
        }
    }
#endif

    if (num_args < remaining) {
        assert(desired_kind == 0 &&
               "eco_apply_closure_eval: under-saturated apply requires PK_Boxed "
               "desired_kind (well-typed IR cannot have a primitive result on "
               "an under-saturated apply)");
        HPtr extended = eco_pap_extend_l(HPtr::fromBits(closure_bits),
                                         reinterpret_cast<uint64_t*>(typed_args),
                                         num_args, args_layout);
        *static_cast<HPtr*>(result_slot) = extended;
        ecoRootRelease(saved_range);
        return;
    }

    if (num_args == remaining) {
        // Counted as `gen` here; invokeSaturatedTyped counts the `sat`.
        dispatchStatsRecord(reinterpret_cast<const void*>(closure->evaluator),
                            DispatchKind::Generic);
        invokeSaturatedTyped(closure_bits, typed_args, num_args, args_layout,
                             K, desired_kind, result_slot);
        ecoRootRelease(saved_range);
        return;
    }

    // Over-applied: this stage counts as `gen` here and as `sat` inside eco_closure_call_saturated, and the
    // recursive call counts the later stages. The intermediate result is wanted boxed, since it must be a
    // closure; only the last stage delivers `desired_kind`.
    dispatchStatsRecord(reinterpret_cast<const void*>(closure->evaluator),
                        DispatchKind::Generic);
    HPtr intermediate = eco_closure_call_saturated(
        HPtr::fromBits(closure_bits),
        reinterpret_cast<uint64_t*>(typed_args),
        remaining, args_layout);

    uint32_t trailing = num_args - remaining;
    // EvalParamLayout = {u16 num_params, u8 result_kind, u8 pad, u8 kinds[]}.
    alignas(EvalParamLayout) unsigned char sub_inline[4 + 64] = {};
    std::unique_ptr<unsigned char[]> sub_heap;
    unsigned char* sub_buf = sub_inline;
    if (trailing > 64) {
        sub_heap.reset(new unsigned char[4 + trailing]());
        sub_buf = sub_heap.get();
    }
    EvalParamLayout* sub = reinterpret_cast<EvalParamLayout*>(sub_buf);
    sub->num_params = static_cast<unsigned short>(trailing);
    // Not read by the recursive call, which takes the result kind from the closure; set to match it.
    {
        void* inter_ptr = hpointerToPtr(intermediate.toBits());
        sub->result_kind = inter_ptr
            ? static_cast<Closure*>(inter_ptr)->result_kind
            : 0;
    }
    if (args_layout != nullptr) {
        memcpy(sub->kinds, args_layout->kinds + remaining, trailing);
    }
    eco_apply_closure_eval(intermediate, typed_args + remaining,
                           trailing, sub, result_slot, desired_kind);

    ecoRootRelease(saved_range);
}

extern "C" HPtr eco_apply_closure_typed(HPtr closure_hptr,
                                        int64_t* typed_args,
                                        uint32_t num_args,
                                        const EvalParamLayout* args_layout) {
    HPtr result = HPtr::fromBits(0);
    eco_apply_closure_eval(closure_hptr, typed_args, num_args, args_layout,
                           &result, /*desired_kind=*/0);
    return result;
}


namespace {

/// Returns the argument word `raw`, held as kind `callerKind`, converted to the slot kind `slotKind`: unchanged when
/// the kinds match, read from its ElmInt, ElmFloat or ElmChar when a boxed argument goes to a primitive slot, and boxed
/// when a primitive goes to a boxed slot.
///
/// A boxed argument for a primitive slot must be a heap object (asserted). Boxing allocates and may collect, so the
/// caller must root everything it holds; by default it aborts the program instead (`BoxPolicy.hpp`). Two different
/// primitive kinds are passed through unchanged.
inline uint64_t convertArgToSlotKind(uint64_t raw, uint32_t callerKind, uint32_t slotKind) {
    if (callerKind == slotKind) return raw;
    if (callerKind == 0) {
        void* hp_ptr = hpointerToPtr(raw);
        assert(hp_ptr && "eco_pap_extend_l: cannot un-box null/embedded HPointer");
        const char* base = reinterpret_cast<const char*>(hp_ptr) + sizeof(Header);
        switch (slotKind) {
            case 1: { int64_t v; memcpy(&v, base, sizeof(v)); return static_cast<uint64_t>(v); }
            case 2: { double f; memcpy(&f, base, sizeof(f)); uint64_t r; memcpy(&r, &f, sizeof(r)); return r; }
            case 3: { u32 c; memcpy(&c, base, sizeof(c)); return static_cast<uint64_t>(c); }
            default: assert(false && "unreachable slotKind"); __builtin_unreachable();
        }
    }
    if (slotKind == 0) {
        switch (callerKind) {
            // Only a slot whose type the compiler left open, or one of a closure that a runtime function made with
            // boxed slots, has kind 0 for a primitive. A box made here aborts unless boxes are permitted.
            case 1: return eco_alloc_int(static_cast<int64_t>(raw)).toBits();
            case 2: { double f; memcpy(&f, &raw, sizeof(f)); return eco_alloc_float(f).toBits(); }
            case 3: return eco_alloc_char(static_cast<uint32_t>(raw & 0xFFFFFFFFu)).toBits();
            default: assert(false && "unreachable callerKind"); __builtin_unreachable();
        }
    }
    // Two different primitive kinds: no conversion is defined, and the compiler is relied on not to emit one.
    return raw;
}

} // anonymous namespace

// Each argument is converted before the closure is allocated: a boxing collection would otherwise move a half-built
// closure that nothing roots.
extern "C" HPtr eco_pap_extend_l(HPtr closure_hptr, uint64_t* args, uint32_t num_newargs,
                                 const EvalParamLayout* caller_layout) {
    uint64_t closure_bits = closure_hptr.toBits();
    Closure* old = static_cast<Closure*>(hpointerToPtr(closure_bits));
    if (!old) return HPtr::fromBits(0);

    // A copy of the kinds, which stays valid when a boxing collection moves the closure.
    ClosureKinds ks;
    snapshotClosureKinds(old, ks);
    const uint32_t old_n = old->n_values;
    const uint32_t max = old->max_values;
    const uint32_t new_n = old_n + num_newargs;
    const uint8_t rk = old->result_kind;
#if ECO_HEAP_VALIDATE
    // ecoDescForKernelEvaluator sizes sat[] from stage_arity, which must therefore be the capacity.
    assert((!old->evaluator || old->evaluator->stage_arity == max) &&
           "eco_pap_extend_l: max_values != evaluator->stage_arity");
#endif
    if (new_n > max) {
        std::fprintf(stderr, "[eco] FATAL: eco_pap_extend_l: new_n_values (%u) exceeds max_values (%u)\n",
                     new_n, max);
        std::abort();
    }
    auto callerKind = [&](uint32_t i) -> uint32_t {
        return caller_layout ? (caller_layout->kinds[i] & 3u) : 0u;
    };

    uint64_t conv_inline[64] = {0};
    std::unique_ptr<uint64_t[]> conv_heap;
    uint64_t* conv = conv_inline;
    if (num_newargs > 64) {
        conv_heap.reset(new uint64_t[num_newargs]());
        conv = conv_heap.get();
    }
    EcoRootMark saved_range = ecoRootMark();
    ecoRoot1Push(reinterpret_cast<HPointer*>(&closure_bits));
    // The caller's args are rooted by the caller's kinds, the converted ones by the slot kinds; a slot not
    // yet converted is 0, which the scan skips.
    pushRootsByKinds(args, num_newargs, callerKind);
    pushRootsByKinds(conv, num_newargs,
                     [&](uint32_t i) { return closureKindAt(ks, old_n + i); });
    for (uint32_t i = 0; i < num_newargs; ++i)
        conv[i] = convertArgToSlotKind(args[i], callerKind(i), closureKindAt(ks, old_n + i));

    const uint32_t K = ks.k;
    const size_t size = sizeof(Closure) + (static_cast<size_t>(new_n) + K) * sizeof(Unboxable);
    void* obj = Allocator::instance().allocateFast(size);
    if (obj) {
        Header* hdr = getHeader(obj);
        zeroNewObject(hdr, size);
        hdr->tag = Tag_Closure;
        hdr->size = new_n + K;
    } else if (!(obj = Allocator::instance().allocateSlow(size, Tag_Closure))) {
        ecoRootRelease(saved_range);
        return HPtr::fromBits(0);
    }

    // A collection in the boxing or in allocateSlow may have moved the old closure.
    old = static_cast<Closure*>(hpointerToPtr(closure_bits));
    Closure* nc = static_cast<Closure*>(obj);
    nc->n_values = new_n;
    nc->max_values = max;
    nc->result_kind = rk;
    nc->unboxed = ks.hdr;
    nc->evaluator = old->evaluator;
    for (uint32_t i = 0; i < old_n; i++) nc->values[i] = old->values[i];
    for (uint32_t i = 0; i < num_newargs; i++)
        nc->values[old_n + i].i = static_cast<i64>(conv[i]);
    // Every ext word is written, zeros included, since the payload is not zeroed.
    u64* ext = reinterpret_cast<u64*>(&nc->values[new_n]);
    for (uint32_t j = 0; j < K; ++j) ext[j] = ks.ext[j];
    closureStatsRecord(reinterpret_cast<const void*>(nc->evaluator), /*isExtend=*/true);

    ecoRootRelease(saved_range);
    return ptrToHPointer(obj);
}

namespace {

inline Closure* spliceArgsForSaturatedCall(uint64_t& closure_bits_inout,
                                            uint64_t* new_args,
                                            uint32_t num_newargs,
                                            const EvalParamLayout* layout,
                                            void** combined_args,
                                            uint32_t& max_values_out,
                                            ClosureKinds& kinds_out) {
    Closure* closure = static_cast<Closure*>(hpointerToPtr(closure_bits_inout));
    assert(closure && "spliceArgsForSaturatedCall: null closure");
    uint32_t max_values = closure->max_values;
    uint32_t n_values = closure->n_values;
    assert(n_values + num_newargs == max_values
           && "spliceArgsForSaturatedCall: argument count mismatch");
    assert(max_values <= CLOSURE_MAX_ARITY && "max_values exceeds the 11-bit field cap");

    // A copy of the kinds, which stays valid when a boxing collection moves the closure.
    ClosureKinds& ks = kinds_out;
    snapshotClosureKinds(closure, ks);

    for (uint32_t i = 0; i < n_values; ++i) {
        combined_args[i] = reinterpret_cast<void*>(closure->values[i].i);
    }

    // The conversions are the ones convertArgToSlotKind makes, written out here.
    for (uint32_t i = 0; i < num_newargs; ++i) {
        uint32_t slot = n_values + i;
        uint64_t closureKind = closureKindAt(ks, slot);
        uint64_t callerKind = layout ? (layout->kinds[i] & 0x3ULL) : 0ULL;
        uint64_t raw = new_args[i];
        if (closureKind == callerKind) {
        } else if (callerKind == 0 && closureKind != 0) {
            void* hp_ptr = hpointerToPtr(raw);
            assert(hp_ptr && "spliceArgsForSaturatedCall: cannot un-box null/embedded HPointer");
            const char* base = reinterpret_cast<const char*>(hp_ptr) + sizeof(Header);
            switch (closureKind) {
                case 1: {
                    int64_t v;
                    memcpy(&v, base, sizeof(int64_t));
                    raw = static_cast<uint64_t>(v);
                    break;
                }
                case 2: {
                    double f;
                    memcpy(&f, base, sizeof(double));
                    memcpy(&raw, &f, sizeof(uint64_t));
                    break;
                }
                case 3: {
                    u32 c;
                    memcpy(&c, base, sizeof(u32));
                    raw = static_cast<uint64_t>(c);
                    break;
                }
                default:
                    assert(false && "unreachable closureKind");
                    __builtin_unreachable();
            }
        } else if (callerKind != 0 && closureKind == 0) {
            switch (callerKind) {
                case 1:
                    raw = eco_alloc_int(static_cast<int64_t>(raw)).toBits();
                    break;
                case 2: {
                    double f;
                    memcpy(&f, &raw, sizeof(double));
                    raw = eco_alloc_float(f).toBits();
                    break;
                }
                case 3:
                    raw = eco_alloc_char(static_cast<uint32_t>(raw & 0xFFFFFFFFu)).toBits();
                    break;
                default:
                    assert(false && "unreachable callerKind");
                    __builtin_unreachable();
            }
            // The boxing may have collected and moved the closure.
            closure = static_cast<Closure*>(hpointerToPtr(closure_bits_inout));
            snapshotClosureKinds(closure, ks);
        } else {
            // Two different primitive kinds: passed through, as convertArgToSlotKind does.
        }
        combined_args[slot] = reinterpret_cast<void*>(raw);
    }

#if ECO_HEAP_VALIDATE
    // Resolving each boxed entry runs the resolve-time stale-pointer check, which catches an entry left
    // stale by a collection during the boxing above.
    for (uint32_t dbg_i = 0; dbg_i < max_values; ++dbg_i) {
        uint64_t closureKind = closureKindAt(ks, dbg_i);
        if (closureKind != 0) continue;
        uint64_t raw = reinterpret_cast<uint64_t>(combined_args[dbg_i]);
        HPointer hp;
        memcpy(&hp, &raw, sizeof(hp));
        if (hp.ptr_ind == 0 && hp.ptr != 0) {
            hpointerToPtr(raw);
        }
    }
#endif

    max_values_out = max_values;
    return closure;
}

} // anonymous namespace

extern "C" void eco_closure_call_saturated_eval(
    HPtr closure_hptr, uint64_t* new_args, uint32_t num_newargs,
    const EvalParamLayout* layout, void* result_slot, uint8_t desired_kind) {
    uint64_t closure_bits = closure_hptr.toBits();
    void* closure_ptr = hpointerToPtr(closure_bits);
    if (!closure_ptr) {
        switch (desired_kind) {
            case 0: *static_cast<HPtr*>(result_slot) = HPtr::fromBits(0); break;
            case 1: *static_cast<int64_t*>(result_slot) = 0; break;
            case 2: *static_cast<double*>(result_slot) = 0.0; break;
            case 3: *static_cast<uint32_t*>(result_slot) = 0; break;
        }
        return;
    }
    Closure* closure = static_cast<Closure*>(closure_ptr);
    uint8_t K = closure->result_kind;

    EcoRootMark saved_range = ecoRootMark();
    ecoRoot1Push(reinterpret_cast<HPointer*>(&closure_bits));
    if (num_newargs > 0 && layout) {
        pushRootsByKinds(new_args, num_newargs,
                         [&](uint32_t i) { return layout->kinds[i]; });
    }
    invokeSaturatedTyped(closure_bits,
                         reinterpret_cast<int64_t*>(new_args),
                         num_newargs, layout, K, desired_kind, result_slot);
    ecoRootRelease(saved_range);
}

extern "C" HPtr eco_closure_call_saturated(HPtr closure_hptr, uint64_t* new_args, uint32_t num_newargs, const EvalParamLayout* layout) {
    uint64_t closure_bits = closure_hptr.toBits();
    void* closure_ptr = hpointerToPtr(closure_bits);
    if (!closure_ptr) return HPtr::fromBits(0);

    // The result kind comes from the closure, so a caller with a null layout still calls a
    // primitive-result evaluator correctly.
    Closure* hdr_closure = static_cast<Closure*>(closure_ptr);
    uint8_t K = hdr_closure->result_kind;
    if (K != 0) {
        EcoRootMark saved_range = ecoRootMark();
        ecoRoot1Push(reinterpret_cast<HPointer*>(&closure_bits));
        if (num_newargs > 0 && layout) {
            pushRootsByKinds(new_args, num_newargs,
                             [&](uint32_t i) { return layout->kinds[i]; });
        }
        HPtr result = HPtr::fromBits(0);
        invokeSaturatedTyped(closure_bits,
                             reinterpret_cast<int64_t*>(new_args),
                             num_newargs, layout, K,
                             /*desired_kind=*/0, &result);
        ecoRootRelease(saved_range);
        return result;
    }

    Closure* closure = static_cast<Closure*>(closure_ptr);
    uint32_t max_values = closure->max_values;

    // The argument array: on the stack up to 16 entries, alloca up to 256 (2 KiB), the heap above.
    void* stack_args[16];
    std::unique_ptr<void*[]> heap_args;
    void** combined_args = stack_args;
    if (max_values > 256) {
        heap_args.reset(new void*[max_values]);
        combined_args = heap_args.get();
    } else if (max_values > 16) {
        combined_args = static_cast<void**>(alloca(max_values * sizeof(void*)));
    }

    // Zeroed so that the root scan, which reads every boxed entry, sees 0 in those not yet written.
    memset(combined_args, 0, max_values * sizeof(void*));

    EcoRootMark saved_range = ecoRootMark();
    ecoRoot1Push(reinterpret_cast<HPointer*>(&closure_bits));
    {
        ClosureKinds ks;
        snapshotClosureKinds(closure, ks);
        pushRootsByKinds(reinterpret_cast<uint64_t*>(combined_args), max_values,
                         [&](uint32_t i) { return closureKindAt(ks, i); });
    }
    // The splice may box an argument, and that collection must update the boxed arguments not yet copied.
    if (num_newargs > 0 && layout) {
        pushRootsByKinds(new_args, num_newargs,
                         [&](uint32_t i) { return layout->kinds[i]; });
    }

    uint32_t out_max_values = 0;
    ClosureKinds out_kinds;
    closure = spliceArgsForSaturatedCall(closure_bits, new_args, num_newargs,
                                         layout, combined_args,
                                         out_max_values, out_kinds);

    // This evaluator call is outside invokeSaturatedTyped, so it counts its own `sat`.
    dispatchStatsRecord(reinterpret_cast<const void*>(closure->evaluator),
                        DispatchKind::Sat);
    void* result = closure->evaluator->generic(combined_args);

    ecoRootRelease(saved_range);
    return HPtr::fromBits(reinterpret_cast<uint64_t>(result));
}

namespace {

void invokeSaturatedTyped(uint64_t closure_bits,
                          int64_t* typed_args,
                          uint32_t num_args,
                          const EvalParamLayout* args_layout,
                          uint8_t K,
                          uint8_t desired_kind,
                          void* result_slot) {
    Closure* closure = static_cast<Closure*>(hpointerToPtr(closure_bits));
    assert(closure && "invokeSaturatedTyped: null closure");
    // Counted before the splice: a collection moves the closure but not its evaluator.
    dispatchStatsRecord(reinterpret_cast<const void*>(closure->evaluator),
                        DispatchKind::Sat);
    uint32_t max_values = closure->max_values;

    // Sized as in eco_closure_call_saturated.
    void* stack_args[16];
    std::unique_ptr<void*[]> heap_args;
    void** combined_args = stack_args;
    if (max_values > 256) {
        heap_args.reset(new void*[max_values]);
        combined_args = heap_args.get();
    } else if (max_values > 16) {
        combined_args = static_cast<void**>(alloca(max_values * sizeof(void*)));
    }
    memset(combined_args, 0, max_values * sizeof(void*));

    // closure_bits is this function's own copy, which the caller's root does not cover.
    EcoRootMark saved_range = ecoRootMark();
    ecoRoot1Push(reinterpret_cast<HPointer*>(&closure_bits));
    {
        ClosureKinds ks;
        snapshotClosureKinds(closure, ks);
        pushRootsByKinds(reinterpret_cast<uint64_t*>(combined_args), max_values,
                         [&](uint32_t i) { return closureKindAt(ks, i); });
    }

    uint32_t out_max_values = 0;
    ClosureKinds out_kinds;
    closure = spliceArgsForSaturatedCall(closure_bits,
                                         reinterpret_cast<uint64_t*>(typed_args),
                                         num_args,
                                         args_layout, combined_args,
                                         out_max_values, out_kinds);

    // The evaluator's return type is the one K names; calling it through any other type is undefined.
    void* eval = reinterpret_cast<void*>(closure->evaluator->generic);
    switch (K) {
        case 0: {  // PK_Boxed (HPtr)
            using FnT = void* (*)(void**);
            void* r = reinterpret_cast<FnT>(eval)(combined_args);
            HPtr boxed = HPtr::fromBits(reinterpret_cast<uint64_t>(r));
            if (desired_kind != 0) boxedPrimitiveResultDefect();
            *static_cast<HPtr*>(result_slot) = boxed;
            break;
        }
        case 1: {  // PK_Int (i64)
            using FnT = int64_t (*)(void**);
            int64_t r = reinterpret_cast<FnT>(eval)(combined_args);
            if (desired_kind == 1) {
                *static_cast<int64_t*>(result_slot) = r;
            } else if (desired_kind == 0) {
                *static_cast<HPtr*>(result_slot) = eco_alloc_int(r);
            } else {
                assert(false && "PK_Int evaluator with non-Int/Boxed desired_kind");
                __builtin_unreachable();
            }
            break;
        }
        case 2: {  // PK_Float (f64)
            using FnT = double (*)(void**);
            double r = reinterpret_cast<FnT>(eval)(combined_args);
            if (desired_kind == 2) {
                *static_cast<double*>(result_slot) = r;
            } else if (desired_kind == 0) {
                *static_cast<HPtr*>(result_slot) = eco_alloc_float(r);
            } else {
                assert(false && "PK_Float evaluator with non-Float/Boxed desired_kind");
                __builtin_unreachable();
            }
            break;
        }
        case 3: {  // PK_Char (i32 code point)
            using FnT = uint32_t (*)(void**);
            uint32_t r = reinterpret_cast<FnT>(eval)(combined_args);
            if (desired_kind == 3) {
                *static_cast<uint32_t*>(result_slot) = r;
            } else if (desired_kind == 0) {
                *static_cast<HPtr*>(result_slot) = eco_alloc_char(static_cast<uint32_t>(r));
            } else {
                assert(false && "PK_Char evaluator with non-Char/Boxed desired_kind");
                __builtin_unreachable();
            }
            break;
        }
        default:
            assert(false && "invokeSaturatedTyped: unreachable result_kind K");
            __builtin_unreachable();
    }

    ecoRootRelease(saved_range);
}

} // anonymous namespace

//===----------------------------------------------------------------------===//
// Runtime Utilities
//===----------------------------------------------------------------------===//

extern "C" [[noreturn]] void eco_crash(HPtr message_val) {
    void* message = hpointerToPtr(message_val.toBits());

    fprintf(stderr, "Elm runtime error: ");
    if (message && alloc::isString(message)) {
        size_t len = static_cast<Header*>(message)->size;
        for (size_t i = 0; i < len; i++) {
            u16 cu = Elm::StringOps::charAt(message, static_cast<i64>(i));
            char c = (cu < 128) ? static_cast<char>(cu) : '?';
            fputc(c, stderr);
        }
    }
    fputc('\n', stderr);

    // exit, not abort: a SIGABRT handler, such as the one LLVM installs, would add its own report.
    eco_terminate_process(1);
}

namespace {
/// The function `eco_set_before_exit_hook` last set, or null.
std::atomic<void (*)(void)> gBeforeExitHook{nullptr};
/// How far the hook's one run is: 0 not started, 1 running, 2 done.
std::atomic<int> gBeforeExitState{0};
/// Whether this thread is the one running the hook, so that a nested call returns at once.
thread_local bool tlRunningBeforeExitHook = false;
} // namespace

extern "C" void eco_set_before_exit_hook(void (*hook)(void)) {
    gBeforeExitHook.store(hook, std::memory_order_release);
}

extern "C" void eco_run_before_exit_hook(void) {
    if (tlRunningBeforeExitHook)
        return;
    int expected = 0;
    if (!gBeforeExitState.compare_exchange_strong(expected, 1, std::memory_order_acq_rel)) {
        // Another thread runs it, or has: wait until it is done, so that this thread's exit does not overtake it.
        while (gBeforeExitState.load(std::memory_order_acquire) != 2)
            gBeforeExitState.wait(1, std::memory_order_acquire);
        return;
    }
    tlRunningBeforeExitHook = true;
    if (auto *hook = gBeforeExitHook.load(std::memory_order_acquire))
        hook();
    tlRunningBeforeExitHook = false;
    gBeforeExitState.store(2, std::memory_order_release);
    gBeforeExitState.notify_all();
}

extern "C" [[noreturn]] void eco_terminate_process(int code) {
    // Recorded for code that runs during the exit.
    eco_set_exit_code(code);
    // Before anything else of the exit runs.
    eco_run_before_exit_hook();
    std::cout.flush();
    std::cerr.flush();
    std::fflush(nullptr);
#if defined(_WIN32)
    // TerminateProcess skips ExitProcess's thread kill, DLL detach and static destructors.
    ::TerminateProcess(::GetCurrentProcess(), static_cast<UINT>(code));
    // TerminateProcess may return before the process is gone; going on would reach that teardown after all.
    for (;;) { ::Sleep(1000); }
#else
    std::exit(code);
#endif
}

//===----------------------------------------------------------------------===//
// The value printer
//
// Both printers follow Elm's `_Debug_toAnsiString` (elm/core 1.0.5, without colours): `[a,b]` and `(a,b)` with no space
// after the comma, records as `{ a = 1, b = 2 }`, a constructor argument in parentheses when it contains a space and
// does not start with `{ ( [ < "`, Floats as JavaScript prints numbers, and Strings and Chars with only `\ \n \t \r \v
// \0` and the quote escaped.
//
// Two printers render a value. The untyped one, `print_value`, works from the heap representation alone. The typed one,
// `print_typed_value`, also reads the type graph that `eco_register_type_graph` or `eco_register_type_descs`
// registered, which gives constructor and field names and the element types of containers, and prints elm/core's Dict,
// Set and Array as `Dict.fromList [...]`, `Set.fromList [...]` and `Array.fromList [...]`. `depth` counts nesting, and
// both print `...` instead of a boxed value nested more than `kMaxPrintDepth` deep, except that the typed printer
// leaves out, with no mark, the nodes of a Dict, Set or Array tree that lie deeper. Neither allocates on the Elm heap,
// so the raw addresses they hold stay good.
//===----------------------------------------------------------------------===//

/// Prints the boxed value `val`, nested `depth` deep, with the untyped printer.
static void print_value(uint64_t val, int depth);

/// The nesting depth beyond which both printers print `...` instead of a boxed value, or leave out a node of a Dict,
/// Set or Array tree. Elm has no limit; this bounds the C++ recursion.
static constexpr int kMaxPrintDepth = 1000;

/// Runs `print`, which writes one constructor argument, and writes its text as Elm's `_Debug_toAnsiString` does: in
/// parentheses when it contains a space and does not start with `{`, `(`, `[`, `<` or `"`.
///
/// `print` must write through the functions above, whose output is captured while it runs.
template <typename F>
static void print_ctor_arg(F print) {
    std::ostringstream buf;
    std::ostringstream* prev = tl_output_stream;
    tl_output_stream = &buf;
    print();
    tl_output_stream = prev;
    std::string str = buf.str();
    char c0 = str.empty() ? '\0' : str[0];
    bool parenless = c0 == '{' || c0 == '(' || c0 == '[' || c0 == '<' || c0 == '"' ||
                     str.find(' ') == std::string::npos;
    if (!parenless) output_char('(');
    if (tl_output_stream) {
        *tl_output_stream << str;
    } else {
        fwrite(str.data(), 1, str.size(), stderr);
    }
    if (!parenless) output_char(')');
}

/// Writes the code point `c` in UTF-8; a surrogate or a value above 0x10FFFF is written as U+FFFD.
static void output_utf8(u32 c) {
    if ((c >= 0xD800 && c <= 0xDFFF) || c > 0x10FFFF) c = 0xFFFD;
    char buf[5];
    if (c < 0x80) {
        buf[0] = static_cast<char>(c);
        buf[1] = '\0';
    } else if (c < 0x800) {
        buf[0] = static_cast<char>(0xC0 | (c >> 6));
        buf[1] = static_cast<char>(0x80 | (c & 0x3F));
        buf[2] = '\0';
    } else if (c < 0x10000) {
        buf[0] = static_cast<char>(0xE0 | (c >> 12));
        buf[1] = static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        buf[2] = static_cast<char>(0x80 | (c & 0x3F));
        buf[3] = '\0';
    } else {
        buf[0] = static_cast<char>(0xF0 | (c >> 18));
        buf[1] = static_cast<char>(0x80 | ((c >> 12) & 0x3F));
        buf[2] = static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        buf[3] = static_cast<char>(0x80 | (c & 0x3F));
        buf[4] = '\0';
    }
    if (c == 0) {
        output_char('\0');
    } else {
        output_text(buf);
    }
}

/// Writes the code point `c` as Elm's `_Debug_addSlashes` leaves it inside a literal quoted by `quote` (`"` for a
/// String, `'` for a Char): `\`, newline, tab, carriage return, vertical tab, NUL and `quote` escaped with a backslash,
/// and every other code point as `output_utf8` writes it.
static void print_escaped_cp(u32 c, char quote) {
    switch (c) {
    case '\\': output_text("\\\\"); return;
    case '\n': output_text("\\n"); return;
    case '\t': output_text("\\t"); return;
    case '\r': output_text("\\r"); return;
    case '\v': output_text("\\v"); return;
    case 0: output_text("\\0"); return;
    default: break;
    }
    if (c == static_cast<u32>(quote)) {
        output_char('\\');
        output_char(quote);
        return;
    }
    output_utf8(c);
}

/// Calls `f` with each code point of the String at `str` (any String form): a surrogate pair is combined,
/// a lone surrogate is passed as it is.
template <typename F>
static void for_each_code_point(void* str, F f) {
    size_t len = static_cast<Header*>(str)->size;
    for (size_t i = 0; i < len; i++) {
        u32 c = Elm::StringOps::charAt(str, static_cast<i64>(i));
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < len) {
            u32 lo = Elm::StringOps::charAt(str, static_cast<i64>(i + 1));
            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                c = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00);
                i++;
            }
        }
        f(c);
    }
}

/// Prints the String at `str`, any String form, without quotes or escapes, in UTF-8 (a lone surrogate as
/// U+FFFD). A null `str` prints nothing.
static void print_string_content(void* str) {
    if (!str) return;
    for_each_code_point(str, [](u32 c) { output_utf8(c); });
}

/// Prints the String at `str` in double quotes, escaped as `print_escaped_cp` does. A null `str` prints `""`.
static void print_string(void* str) {
    output_char('"');
    if (str) {
        for_each_code_point(str, [](u32 c) { print_escaped_cp(c, '"'); });
    }
    output_char('"');
}

/// Prints the Char `c`, one code point, in single quotes, escaped as `print_escaped_cp` does.
static void print_char(u32 c) {
    output_char('\'');
    print_escaped_cp(c, '\'');
    output_char('\'');
}

/// Returns the primitive kind that a nonzero slot kind stands for (1 Int, 2 Float, 3 Char); any other value gives Int.
static Elm::EcoPrimKind primKindOfSlotKind(uint32_t slotKind) {
    switch (slotKind) {
    case 2: return Elm::EcoPrimKind::Float;
    case 3: return Elm::EcoPrimKind::Char;
    default: return Elm::EcoPrimKind::Int;
    }
}

/// Prints the raw slot word `bits` as a value of the primitive kind `kind`.
///
/// A Bool is read from bit 0, which serves both an unboxed 0 or 1 and a boxed Bool constant. A String is never unboxed,
/// so it is an assertion failure, and prints `<unboxed-string-bug>` in a build without assertions.
static void printPrimitive(uint64_t bits, Elm::EcoPrimKind kind) {
    switch (kind) {
    case Elm::EcoPrimKind::Int:
        output_format("%lld", (long long)static_cast<int64_t>(bits));
        break;
    case Elm::EcoPrimKind::Float: {
        double d;
        std::memcpy(&d, &bits, sizeof(d));
        print_float(d);
        break;
    }
    case Elm::EcoPrimKind::Char:
        print_char(static_cast<u32>(bits));
        break;
    case Elm::EcoPrimKind::Bool:
        output_text((bits & 1) ? "True" : "False");
        break;
    case Elm::EcoPrimKind::String:
        assert(false && "String cannot be unboxed");
        output_text("<unboxed-string-bug>");
        break;
    case Elm::EcoPrimKind::Unit:
        output_text("()");
        break;
    }
}

/// Prints `val` and returns true if it is an embedded constant; otherwise prints nothing and returns false.
///
/// Without a type there is no telling which value the Empty constant stands for (`[]`, `Nothing` and `""` are among
/// them), so it prints `<empty>`, as does every other word that `isEmptyBits` accepts. A null-cons word prints as
/// `<ctor n>` with its index, and a Bool as `True` or `False`.
static bool print_if_constant(uint64_t val) {
    if (!isConstantBits(val)) {
        return false;
    }
    if (isNullConsBits(val)) {
        output_format("<ctor %u>", nullConsTagBits(val));
    } else if (isEmptyBits(val)) {
        output_text("<empty>");
    } else {
        output_text(boolValueBits(val) ? "True" : "False");
    }
    return true;
}

/// Returns whether `isEmptyBits` accepts `val`, as it does the Empty constant that ends a list.
static bool is_nil(uint64_t val) {
    return isEmptyBits(val);
}

/// Returns whether the Custom `custom` has the shape of a list cell built as a Custom: constructor tag 1, two fields,
/// the second boxed. Any Custom of that shape passes, whatever its type.
static inline bool is_list_cons(const Custom* custom) {
    return custom->ctor == 1 &&
           custom->header.size == 2 &&
           fieldKind(custom->unboxed, 1) == 0;
}

/// Prints the list `val`, nested `depth` deep, as `[a,b,c]`. Its nodes may be cons cells, chunk views or list-shaped
/// Customs.
///
/// A node of another kind, or a tail that is a constant `isEmptyBits` does not accept, is printed as a marker in angle
/// brackets, which ends the list.
static void print_list(uint64_t val, int depth) {
    output_char('[');

    bool first = true;
    uint64_t current = val;
    int count = 0;
    const int MAX_LIST_ITEMS = 0x7fffffff; // no cap: Elm prints every element

    while (count < MAX_LIST_ITEMS) {
        if (isConstantBits(current)) {
            if (!isEmptyBits(current)) {
                if (!first) output_char(',');
                output_text("<invalid_list_tail>");
            }
            break;
        }

        void* ptr = hpointerToPtr(current);
        if (!ptr) {
            if (!first) output_char(',');
            output_text("<null>");
            break;
        }

        Header* header = static_cast<Header*>(ptr);

        if (header->tag == Tag_Custom) {
            Custom* custom = static_cast<Custom*>(ptr);
            if (!is_list_cons(custom)) {
                if (!first) output_char(',');
                output_text("<non_cons_custom>");
                break;
            }

            if (!first) {
                output_char(',');
            }
            first = false;

            switch (fieldKind(custom->unboxed, 0)) {
                case 1: output_format("%lld", (long long)custom->values[0].i); break;
                case 2: print_float(custom->values[0].f); break;
                case 3: print_char(custom->values[0].c); break;
                default: {
                    uint64_t head_val = static_cast<uint64_t>(custom->values[0].i);
                    print_value(head_val, depth + 1);
                    break;
                }
            }

            current = static_cast<uint64_t>(custom->values[1].i);
        } else if (header->tag == Tag_Cons) {
            Cons* cons = static_cast<Cons*>(ptr);

            if (!first) {
                output_char(',');
            }
            first = false;

            switch (tupleFieldKind(header->unboxed, 0)) {
                case 1: output_format("%lld", (long long)cons->head.i); break;
                case 2: print_float(cons->head.f); break;
                case 3: print_char(cons->head.c); break;
                default: {
                    uint64_t head_val = hpBits(cons->head.p);
                    print_value(head_val, depth + 1);
                    break;
                }
            }

            current = hpBits(cons->tail);
        } else if (header->tag == Tag_ConsChunk) {
            // The view's whole run, then the node after it.
            ConsChunk* cv = static_cast<ConsChunk*>(ptr);
            ListBacking* lb = static_cast<ListBacking*>(hpointerToPtr(hpBits(cv->backing)));
            u32 cap = lb->header.size;
            u32 run = cap - cv->offset;
            u32 k = (cv->len < run) ? cv->len : run;
            uint32_t kind = static_cast<uint32_t>(header->unboxed & 0x3);
            for (u32 i = 0; i < k && count < MAX_LIST_ITEMS; i++, count++) {
                if (!first) output_char(',');
                first = false;
                const Unboxable& v = lb->elems[cv->offset + i];
                switch (kind) {
                    case 1: output_format("%lld", (long long)v.i); break;
                    case 2: print_float(v.f); break;
                    case 3: print_char(v.c); break;
                    default: print_value(hpBits(v.p), depth + 1); break;
                }
            }
            current = hpBits(cv->next);
            continue; // count has been advanced per element
        } else {
            if (!first) output_char(',');
            output_format("<non_cons_tag_%d>", header->tag);
            break;
        }

        count++;
    }

    if (count >= MAX_LIST_ITEMS) {
        output_text(", ...");
    }

    output_char(']');
}

/// Prints the slot `v` of slot kind `kind`: an Int, a Float, a Char, or for kind 0 the boxed value
/// one level deeper than `depth`.
static void print_unboxable_slot(const Unboxable& v, uint32_t kind, int depth) {
    switch (kind) {
        case 1: output_format("%lld", (long long)v.i); break;
        case 2: print_float(v.f); break;
        case 3: print_char(v.c); break;
        default: print_value(static_cast<uint64_t>(v.i), depth + 1); break;
    }
}

/// Prints the 2-tuple `tuple`, nested `depth` deep, as `(a,b)`.
static void print_tuple2(Tuple2* tuple, int depth) {
    output_char('(');
    print_unboxable_slot(tuple->a, tupleFieldKind(tuple->header.unboxed, 0), depth);
    output_char(',');
    print_unboxable_slot(tuple->b, tupleFieldKind(tuple->header.unboxed, 1), depth);
    output_char(')');
}

/// Prints the 3-tuple `tuple`, nested `depth` deep, as `(a,b,c)`.
static void print_tuple3(Tuple3* tuple, int depth) {
    output_char('(');
    print_unboxable_slot(tuple->a, tupleFieldKind(tuple->header.unboxed, 0), depth);
    output_char(',');
    print_unboxable_slot(tuple->b, tupleFieldKind(tuple->header.unboxed, 1), depth);
    output_char(',');
    print_unboxable_slot(tuple->c, tupleFieldKind(tuple->header.unboxed, 2), depth);
    output_char(')');
}

/// Prints the Custom `custom` as `Ctor<tag>` followed by its fields separated by spaces, each field in parentheses by
/// Elm's rule (`print_ctor_arg`), and a boxed field whose word is 0 as `<null>`.
static void print_custom(Custom* custom, int depth) {
    uint32_t ctor = custom->ctor;
    uint32_t size = custom->header.size;

    output_format("Ctor%u", ctor);

    for (uint32_t i = 0; i < size; i++) {
        output_char(' ');
        uint32_t k = customSlotKind(custom, i);
        uint64_t val = static_cast<uint64_t>(custom->values[i].i);
        print_ctor_arg([&] {
            if (k != 0) {
                print_unboxable_slot(custom->values[i], k, depth);
            } else if (val == 0) {
                output_text("<null>");
            } else {
                print_value(val, depth + 1);
            }
        });
    }
}

/// Prints the Record `record` as `{ f0 = ..., f1 = ... }`; without a type there are no field names.
static void print_record(Record* record, int depth) {
    uint32_t size = record->header.size;

    output_text("{ ");
    for (uint32_t i = 0; i < size; i++) {
        if (i > 0) output_text(", ");

        output_format("f%u = ", i);

        uint32_t k = recordSlotKind(record, i);
        if (k != 0) {
            print_unboxable_slot(record->values[i], k, depth);
        } else {
            print_value(static_cast<uint64_t>(record->values[i].i), depth + 1);
        }
    }
    output_text(" }");
}

/// Prints the DynRecord `dynrec` as `print_record` prints a Record, every field as boxed.
static void print_dynrecord(DynRecord* dynrec, int depth) {
    uint32_t size = dynrec->header.size;

    output_text("{ ");
    for (uint32_t i = 0; i < size; i++) {
        if (i > 0) output_text(", ");

        output_format("f%u = ", i);

        uint64_t val = hpBits(dynrec->values[i]);
        print_value(val, depth + 1);
    }
    output_text(" }");
}

/// Prints the Array `array` as `Array.fromList [...]`, its elements read by the array's uniform kind.
static void print_array(ElmArray* array, int depth) {
    output_text("Array.fromList [");
    uint32_t kind = array->header.unboxed & 0x3;
    for (uint32_t i = 0; i < array->length; i++) {
        if (i > 0) output_char(',');

        if (kind != 0) {
            print_unboxable_slot(array->elements[i], kind, depth);
        } else {
            print_value(static_cast<uint64_t>(array->elements[i].i), depth + 1);
        }
    }
    output_char(']');
}

/// Prints the tensor `t` in one of its two textual forms. Floats print as Elm prints a Float, integers in decimal, and
/// Boolean elements as `True` and `False`.
///
/// With `mjsForm`, it prints `{ 0 = 1, 1 = 2 }`, the elements in storage order, or `{}` for none. That is what Elm
/// prints for the Float64Array behind a vector or matrix of elm-explorations/linear-algebra. Otherwise it prints
/// `<tensor F64 [2,2] [1,2,3,4]>`: the element type, the dimensions, and the elements in storage order. The element
/// type is the name of the constructor of `Tensor.DType` (`Boolean`, not `Bool`), or `?` for an unknown one.
static void print_tensor(const ElmTensor* t, bool mjsForm) {
    static const char* const kDTypeNames[] = {"F64", "F32", "I64", "I32", "U8", "Boolean"};
    const i64 n = tensorCount(t);
    const u8* data = tensorData(t);
    auto element = [&](i64 i) {
        switch (t->dtype) {
            case TDT_F64: { double d; std::memcpy(&d, data + i * 8, 8); print_float(d); break; }
            case TDT_F32: { float f; std::memcpy(&f, data + i * 4, 4); print_float(static_cast<double>(f)); break; }
            case TDT_I64: { int64_t v; std::memcpy(&v, data + i * 8, 8); output_format("%lld", static_cast<long long>(v)); break; }
            case TDT_I32: { int32_t v; std::memcpy(&v, data + i * 4, 4); output_format("%d", static_cast<int>(v)); break; }
            case TDT_U8: output_format("%u", static_cast<unsigned>(data[i])); break;
            default: output_text(data[i] ? "True" : "False"); break;
        }
    };
    if (mjsForm) {
        if (n == 0) {
            output_text("{}");
            return;
        }
        output_text("{ ");
        for (i64 i = 0; i < n; i++) {
            if (i > 0) output_text(", ");
            output_format("%lld = ", static_cast<long long>(i));
            element(i);
        }
        output_text(" }");
        return;
    }
    output_text("<tensor ");
    output_text(t->dtype <= TDT_Bool ? kDTypeNames[t->dtype] : "?");
    output_text(" [");
    for (u32 d = 0; d < t->rank; d++) {
        if (d > 0) output_char(',');
        output_format("%lld", static_cast<long long>(t->dims[d]));
    }
    output_text("] [");
    for (i64 i = 0; i < n; i++) {
        if (i > 0) output_char(',');
        element(i);
    }
    output_text("]>");
}

/// Returns whether `name` is the qualified name of one of linear-algebra's four types, whose tensors print in the
/// `mjsForm` of `print_tensor`. A null `name` gives false.
static bool isMjsTypeName(const char* name) {
    return name && (std::strcmp(name, "Math.Vector2.Vec2") == 0 || std::strcmp(name, "Math.Vector3.Vec3") == 0 ||
                    std::strcmp(name, "Math.Vector4.Vec4") == 0 || std::strcmp(name, "Math.Matrix4.Mat4") == 0);
}

static void print_value(uint64_t val, int depth) {
    if (depth > kMaxPrintDepth) {
        output_text("...");
        return;
    }

    if (print_if_constant(val)) {
        return;
    }

    void* ptr = hpointerToPtr(val);
    if (!ptr) {
        output_text("<null>");
        return;
    }

    Header* header = static_cast<Header*>(ptr);

    switch (header->tag) {
        case Tag_Int: {
            ElmInt* intval = static_cast<ElmInt*>(ptr);
            output_format("%lld", (long long)intval->value);
            break;
        }

        case Tag_Float: {
            ElmFloat* floatval = static_cast<ElmFloat*>(ptr);
            print_float(floatval->value);
            break;
        }

        case Tag_Char: {
            ElmChar* charval = static_cast<ElmChar*>(ptr);
            print_char(charval->value);
            break;
        }

        case Tag_String:
        case Tag_StringSlice:
        case Tag_StringRope:
        case Tag_LargeStringHeader:
        case Tag_StringUtf8View:
        case Tag_StringUtf8Leaf: {
            print_string(ptr);
            break;
        }

        case Tag_Tuple2: {
            Tuple2* tuple = static_cast<Tuple2*>(ptr);
            print_tuple2(tuple, depth);
            break;
        }

        case Tag_Tuple3: {
            Tuple3* tuple = static_cast<Tuple3*>(ptr);
            print_tuple3(tuple, depth);
            break;
        }

        case Tag_Cons:
        case Tag_ConsChunk: {
            print_list(val, depth);
            break;
        }

        case Tag_Custom: {
            Custom* custom = static_cast<Custom*>(ptr);
            if (is_list_cons(custom)) {
                print_list(val, depth);
            } else {
                print_custom(custom, depth);
            }
            break;
        }

        case Tag_Record: {
            Record* record = static_cast<Record*>(ptr);
            print_record(record, depth);
            break;
        }

        case Tag_DynRecord: {
            DynRecord* dynrec = static_cast<DynRecord*>(ptr);
            print_dynrecord(dynrec, depth);
            break;
        }

        case Tag_Closure: {
            // As Elm's Debug.toString prints a function.
            output_text("<function>");
            break;
        }

        case Tag_Process: {
            Process* proc = static_cast<Process*>(ptr);
            output_format("<process:%llu>", (unsigned long long)proc->id);
            break;
        }

        case Tag_Task: {
            output_text("<task>");
            break;
        }

        case Tag_FieldGroup: {
            output_text("<fieldgroup>");
            break;
        }

        case Tag_ByteBuffer:
        case Tag_LargeByteHeader:
        case Tag_ByteBufferSlice: {
            // All three forms keep the byte count in header.size.
            output_format("<%u bytes>", header->size);
            break;
        }

        case Tag_Hashed: {
            // eco/system's Hash.Hashed prints as its value, a raw Int, Float or Char by its kind. A Hashed that is
            // the value's own word with the view bit set needs no case: `hpointerToPtr` ignores that bit, so it prints
            // as the value's own word does.
            const ElmHashed* hd = static_cast<ElmHashed*>(ptr);
            if (hashedValueKind(hd) != 0) {
                uint64_t raw;
                std::memcpy(&raw, &hd->value, sizeof raw);
                printPrimitive(raw, primKindOfSlotKind(hashedValueKind(hd)));
            } else {
                print_value(hpBits(hd->value.p), depth);
            }
            break;
        }

        case Tag_Array: {
            ElmArray* array = static_cast<ElmArray*>(ptr);
            print_array(array, depth);
            break;
        }

        case Tag_Tensor: {
            print_tensor(static_cast<const ElmTensor*>(ptr), false);
            break;
        }

        case Tag_Forward: {
            output_text("<forward>");
            break;
        }

        case Tag_Free: {
            output_text("<free>");
            break;
        }

        default:
            output_format("<unknown_tag_%u>", header->tag);
            break;
    }
}

extern "C" void eco_dbg_print(uint64_t* args, uint32_t num_args) {
    output_text("[eco.dbg] ");
    for (uint32_t i = 0; i < num_args; i++) {
        if (i > 0) output_char(' ');
        print_value(args[i], 0);
    }
    output_text("\n");
}

extern "C" void eco_dbg_print_int(int64_t value) {
    output_format("[eco.dbg] %lld\n", (long long)value);
}

extern "C" void eco_dbg_print_float(double value) {
    output_text("[eco.dbg] ");
    print_float(value);
    output_text("\n");
}

extern "C" void eco_dbg_print_char(int32_t value) {
    output_text("[eco.dbg] ");
    print_char(static_cast<u32>(value));
    output_text("\n");
}

/// The registered type graph (`TypeGraph.hpp`), or null when there is none. Each use reads the pointer again.
#define g_type_graph (::Elm::tg::graph())

/// Prints the boxed value `value` of type `type_id`, nested `depth` deep, with the typed printer.
///
/// `type_id` must index the registered type graph (asserted); in a build without assertions an invalid one, or a
/// missing graph, falls back to the untyped printer. The type decides the form:
///
/// - An embedded constant prints as `True` or `False`, `""` or `()` for a Bool, String or Unit type, and as `{}` for a
///   record type. For a type of kind `EcoTypeKind::Custom` that lists constructors and is not Dict, Set or Array, a
///   null-cons constant prints as the name of the constructor it stands for, and the Empty constant, which does not say
///   which it stands for, as the first constructor without fields, or as nothing if there is none.
/// - A record's fields are in the order of their names. A function prints as `<function>`, and a type variable through
///   the untyped printer.
/// - elm/core's Dict, Set and Array print as `print_builtin_container` says, a tensor as `print_tensor` does, and an
///   eco/system `Hashed` as its value.
/// - A custom type with no constructors listed prints Bytes as `<n bytes>` and any other value but a tensor as
///   `<internals>`.
/// - For a type of kind `EcoTypeKind::Custom` that lists constructors and is not Dict, Set, Array or `Hashed`, a heap
///   Custom prints as `<internals>` when the type does not list its constructor with its number of fields, and so does
///   any other heap object but a tensor or a `Hashed`. A null-cons constant whose index the type does not list prints
///   as `<ctor n>`.
///
/// The raw head of a cons cell whose element type is not a primitive, a wrapper or a type variable is an assertion
/// failure, as is a tuple of the wrong size. Elsewhere a raw slot prints as `print_typed_slot` says.
static void print_typed_value(uint64_t value, uint32_t type_id, int depth);

/// Prints the boxed value `value` as a `Debug.log` label: a String without quotes, anything else with the untyped
/// printer, and an embedded constant, the empty String among them, as `<null>`.
static void print_label(uint64_t value) {
    void* ptr = hpointerToPtr(value);
    if (ptr) {
        if (alloc::isString(ptr)) {
            print_string_content(ptr);
        } else {
            print_value(value, 0);
        }
    } else {
        output_text("<null>");
    }
}

/// Returns whether a type graph is registered and `type_id` is a String type in it.
static bool isStringType(uint32_t type_id) {
    if (!g_type_graph || !g_type_graph->types || type_id >= g_type_graph->type_count) {
        return false;
    }
    const Elm::EcoTypeInfo* info = &g_type_graph->types[type_id];
    return info->kind == Elm::EcoTypeKind::Primitive &&
           info->data.primitive.prim_kind == Elm::EcoPrimKind::String;
}

/// Prints the slot word `bits` of slot kind `slotKind` (0 boxed, 1 Int, 2 Float, 3 Char) whose declared type is
/// `type_id`: a raw slot as the primitive its type names (or its slot kind says, when the type is not a primitive), a
/// raw slot of a wrapper type as `print_wrapper` does, and a boxed one with the typed printer one level deeper than
/// `depth`.
///
/// `type_id` must be in the registered type graph; for a raw slot nothing checks it.
static void print_typed_slot(uint64_t bits, uint32_t slotKind, uint32_t type_id, int depth);

/// Prints `value` whose type word is `word`: the type id in bits 29:0 and the value's slot kind in bits 31:30. A raw
/// value whose type id is not in the registered type graph prints as the primitive its slot kind names.
static void print_dbg_operand(uint64_t value, uint32_t word) {
    const uint32_t kind = word >> 30;
    const uint32_t id = word & 0x3FFFFFFFu;
    if (kind != 0) {
        if (g_type_graph && g_type_graph->types && id < g_type_graph->type_count) {
            print_typed_slot(value, kind, id, 0);
        } else {
            printPrimitive(value, primKindOfSlotKind(kind));
        }
    } else {
        print_typed_value(value, id, 0);
    }
}

extern "C" void eco_dbg_print_typed(uint64_t* values, uint32_t* type_ids, uint32_t num_args) {
    if (num_args == 2 && (type_ids[0] >> 30) == 0 && isStringType(type_ids[0] & 0x3FFFFFFFu)) {
        print_label(values[0]);
        output_text(": ");
        print_dbg_operand(values[1], type_ids[1]);
        output_text("\n");
        return;
    }

    for (uint32_t i = 0; i < num_args; ++i) {
        print_dbg_operand(values[i], type_ids[i]);
        output_text("\n");
    }
}

/// Prints the value `bits` of the erased wrapper type `t`, held in a slot of kind `slotKind` (0 when boxed): the
/// constructor's name and then the value as the constructor's field, which is what the value is. A boxed value of
/// elm/core's Set prints as `Set.fromList [...]`. A type that is not one named constructor of one field prints as
/// `<internals>`.
static void print_wrapper(uint64_t bits, uint32_t slotKind, const Elm::EcoTypeInfo* t, int depth);

static void print_typed_slot(uint64_t bits, uint32_t slotKind, uint32_t type_id, int depth) {
    if (slotKind != 0) {
        const Elm::EcoTypeInfo* t = &g_type_graph->types[type_id];
        if (t->kind == Elm::EcoTypeKind::Wrapper) {
            print_wrapper(bits, slotKind, t, depth);
        } else if (t->kind == Elm::EcoTypeKind::Primitive) {
            printPrimitive(bits, t->data.primitive.prim_kind);
        } else {
            printPrimitive(bits, primKindOfSlotKind(slotKind));
        }
    } else {
        print_typed_value(bits, type_id, depth + 1);
    }
}

/// Prints the entries of the Dict `node` of type `dict_type_id` in key order, each as `(k,v)`, or only `k` when
/// `keysOnly`, separated by commas.
///
/// `first` says whether nothing has been printed yet, and is cleared by the first entry. The walk is an in-order one of
/// elm/core's `RBNode_elm_builtin color key value left right` nodes. A subtree of another shape, or nested deeper than
/// `kMaxPrintDepth`, prints nothing.
static void print_dict_entries(uint64_t node, uint32_t dict_type_id, int depth, bool keysOnly, bool& first);

static void print_wrapper(uint64_t bits, uint32_t slotKind, const Elm::EcoTypeInfo* t, int depth) {
    if (t->data.custom.ctor_count != 1 || !g_type_graph->ctors || !g_type_graph->fields) {
        output_text("<internals>");
        return;
    }
    const Elm::EcoCtorInfo* ci = &g_type_graph->ctors[t->data.custom.first_ctor];
    if (ci->field_count != 1 || ci->name_index >= g_type_graph->string_count) {
        output_text("<internals>");
        return;
    }
    const char* name = g_type_graph->strings[ci->name_index];
    uint32_t payload_type_id = g_type_graph->fields[ci->first_field].type_id;
    if (Elm::tg::builtinOf(t->type_id) == Elm::EcoBuiltin::Set && slotKind == 0) {
        bool first = true;
        output_text("Set.fromList [");
        print_dict_entries(bits, payload_type_id, depth + 1, true, first);
        output_char(']');
        return;
    }
    output_text(name);
    output_char(' ');
    print_ctor_arg([&] { print_typed_slot(bits, slotKind, payload_type_id, depth); });
}

/// Returns the constructor of the custom type `t` whose id is `ctor_id`, or null. It points into the type graph.
static const Elm::EcoCtorInfo* find_ctor(const Elm::EcoTypeInfo* t, uint32_t ctor_id) {
    for (uint32_t ci = 0; ci < t->data.custom.ctor_count; ++ci) {
        const Elm::EcoCtorInfo* c = &g_type_graph->ctors[t->data.custom.first_ctor + ci];
        if (c->ctor_id == ctor_id) return c;
    }
    return nullptr;
}

/// The elm/core containers that print as `Dict.fromList`, `Set.fromList` and `Array.fromList`, as in Elm.
enum class BuiltinContainer { None, Dict, Set, Array };

/// Returns which builtin container the custom type `type_id` is, as `tg::builtinOf` finds it.
static BuiltinContainer builtin_container_of(uint32_t type_id) {
    switch (Elm::tg::builtinOf(type_id)) {
    case Elm::EcoBuiltin::Dict: return BuiltinContainer::Dict;
    case Elm::EcoBuiltin::Set: return BuiltinContainer::Set;
    case Elm::EcoBuiltin::Array: return BuiltinContainer::Array;
    default: return BuiltinContainer::None;
    }
}

static void print_dict_entries(uint64_t node, uint32_t dict_type_id, int depth, bool keysOnly, bool& first) {
    if (depth > kMaxPrintDepth || isConstantBits(node)) return;
    void* ptr = hpointerToPtr(node);
    if (!ptr || static_cast<Header*>(ptr)->tag != Tag_Custom) return;
    Custom* c = static_cast<Custom*>(ptr);
    const Elm::EcoCtorInfo* ci = find_ctor(&g_type_graph->types[dict_type_id], c->ctor);
    if (!ci || ci->field_count != 5 || c->header.size != 5) return;
    if (customSlotKind(c, 3) != 0 || customSlotKind(c, 4) != 0) return; // subtrees are boxed
    const Elm::EcoFieldInfo* f = &g_type_graph->fields[ci->first_field];
    print_dict_entries(static_cast<uint64_t>(c->values[3].i), f[3].type_id, depth + 1, keysOnly, first);
    if (!first) output_char(',');
    first = false;
    if (keysOnly) {
        print_typed_slot(static_cast<uint64_t>(c->values[1].i), customSlotKind(c, 1), f[1].type_id, depth);
    } else {
        output_char('(');
        print_typed_slot(static_cast<uint64_t>(c->values[1].i), customSlotKind(c, 1), f[1].type_id, depth);
        output_char(',');
        print_typed_slot(static_cast<uint64_t>(c->values[2].i), customSlotKind(c, 2), f[2].type_id, depth);
        output_char(')');
    }
    print_dict_entries(static_cast<uint64_t>(c->values[4].i), f[4].type_id, depth + 1, keysOnly, first);
}

/// The type id meaning "no type": an Array whose element type the type graph does not give.
static constexpr uint32_t kNoElemType = 0xFFFFFFFFu;

/// Prints the elements of the array object `arr`, separated by commas: with the typed printer as type `elem_type_id`
/// when that is in the type graph, else, as for `kNoElemType`, with the untyped printer.
///
/// `first` is as for `print_dict_entries`. Anything but an array object prints nothing.
static void print_jsarray_elements(uint64_t arr, uint32_t elem_type_id, int depth, bool& first) {
    if (isConstantBits(arr)) return;
    void* ptr = hpointerToPtr(arr);
    if (!ptr || static_cast<Header*>(ptr)->tag != Tag_Array) return;
    ElmArray* a = static_cast<ElmArray*>(ptr);
    uint32_t kind = a->header.unboxed & 0x3;
    bool typed = elem_type_id < g_type_graph->type_count;
    for (uint32_t i = 0; i < a->length; i++) {
        if (!first) output_char(',');
        first = false;
        if (typed) {
            print_typed_slot(static_cast<uint64_t>(a->elements[i].i), kind, elem_type_id, depth);
        } else if (kind != 0) {
            print_unboxable_slot(a->elements[i], kind, depth);
        } else {
            print_value(static_cast<uint64_t>(a->elements[i].i), depth + 1);
        }
    }
}

/// Prints the elements of an elm/core Array tree `tree` in order, separated by commas.
///
/// The tree is an array object of `Node`s: a SubTree, constructor 0, holds a tree, and a Leaf, constructor 1, holds an
/// array object of elements of type `elem_type_id`. `first` is as for `print_dict_entries`. A part of another shape, or
/// a tree nested deeper than `kMaxPrintDepth`, prints nothing.
static void print_array_tree(uint64_t tree, uint32_t elem_type_id, int depth, bool& first) {
    if (depth > kMaxPrintDepth || isConstantBits(tree)) return;
    void* ptr = hpointerToPtr(tree);
    if (!ptr || static_cast<Header*>(ptr)->tag != Tag_Array) return;
    ElmArray* a = static_cast<ElmArray*>(ptr);
    if ((a->header.unboxed & 0x3) != 0) return; // a tree holds boxed Nodes
    for (uint32_t i = 0; i < a->length; i++) {
        uint64_t nodeBits = static_cast<uint64_t>(a->elements[i].i);
        void* np = hpointerToPtr(nodeBits);
        if (isConstantBits(nodeBits) || !np || static_cast<Header*>(np)->tag != Tag_Custom) continue;
        Custom* node = static_cast<Custom*>(np);
        if (node->header.size != 1 || customSlotKind(node, 0) != 0) continue;
        uint64_t inner = static_cast<uint64_t>(node->values[0].i);
        if (node->ctor == 0) {
            print_array_tree(inner, elem_type_id, depth + 1, first);
        } else {
            print_jsarray_elements(inner, elem_type_id, depth + 1, first);
        }
    }
}

/// Returns the element type id of the Array `c` of type `array_type_id`, or `kNoElemType` if its type does not have the
/// expected shape. elm/core declares `type JsArray a = JsArray a`, so the one field of the JsArray type's one
/// constructor has the element type; the type of Array_elm_builtin's fourth field (its tail) is that JsArray.
static uint32_t array_elem_type_id(const Custom* c, uint32_t array_type_id) {
    const Elm::EcoCtorInfo* ci = find_ctor(&g_type_graph->types[array_type_id], c->ctor);
    if (!ci || ci->field_count != 4) return kNoElemType;
    uint32_t tail_type_id = g_type_graph->fields[ci->first_field + 3].type_id;
    if (tail_type_id >= g_type_graph->type_count) return kNoElemType;
    const Elm::EcoTypeInfo* tail = &g_type_graph->types[tail_type_id];
    if (tail->kind != Elm::EcoTypeKind::Custom || tail->data.custom.ctor_count != 1) return kNoElemType;
    const Elm::EcoCtorInfo* jsCtor = &g_type_graph->ctors[tail->data.custom.first_ctor];
    if (jsCtor->field_count != 1) return kNoElemType;
    return g_type_graph->fields[jsCtor->first_field].type_id;
}

/// Prints `value`, of the builtin container type `which` with type id `type_id`, as Elm does:
/// `Dict.fromList [(k,v),...]`, `Set.fromList [k,...]` or `Array.fromList [x,...]`.
///
/// A Set or Array whose outermost object has the wrong shape prints as `<internals>`. A tree node of the wrong shape
/// inside any of the three is left out. `BuiltinContainer::None` prints nothing.
static void print_builtin_container(uint64_t value, uint32_t type_id, BuiltinContainer which, int depth) {
    bool first = true;
    switch (which) {
    case BuiltinContainer::Dict:
        output_text("Dict.fromList [");
        print_dict_entries(value, type_id, depth, false, first);
        output_char(']');
        return;
    case BuiltinContainer::Set: {
        void* ptr = isConstantBits(value) ? nullptr : hpointerToPtr(value);
        const Elm::EcoCtorInfo* ci = nullptr;
        Custom* c = nullptr;
        if (ptr && static_cast<Header*>(ptr)->tag == Tag_Custom) {
            c = static_cast<Custom*>(ptr);
            ci = find_ctor(&g_type_graph->types[type_id], c->ctor);
        }
        if (!ci || ci->field_count != 1 || c->header.size != 1 || customSlotKind(c, 0) != 0) {
            output_text("<internals>");
            return;
        }
        output_text("Set.fromList [");
        print_dict_entries(static_cast<uint64_t>(c->values[0].i),
                           g_type_graph->fields[ci->first_field].type_id, depth + 1, true, first);
        output_char(']');
        return;
    }
    case BuiltinContainer::Array: {
        void* ptr = isConstantBits(value) ? nullptr : hpointerToPtr(value);
        if (!ptr || static_cast<Header*>(ptr)->tag != Tag_Custom ||
            static_cast<Custom*>(ptr)->header.size != 4) {
            output_text("<internals>");
            return;
        }
        Custom* c = static_cast<Custom*>(ptr);
        uint32_t elem_type_id = array_elem_type_id(c, type_id);
        output_text("Array.fromList [");
        print_array_tree(static_cast<uint64_t>(c->values[2].i), elem_type_id, depth + 1, first);
        print_jsarray_elements(static_cast<uint64_t>(c->values[3].i), elem_type_id, depth + 1, first);
        output_char(']');
        return;
    }
    case BuiltinContainer::None:
        break;
    }
}

/// Prints the heap Custom `value`, one of the `ctor_count` constructors from index `first_ctor` of the type graph: the
/// constructor's name and then its fields by their types.
///
/// An object that is no Custom, or whose constructor or field count is not listed, prints as `<internals>`, and an
/// embedded constant as `<null>`.
static void print_custom_heap(uint64_t value, uint32_t first_ctor, uint32_t ctor_count, int depth) {
    void* ptr = hpointerToPtr(value);
    if (!ptr) {
        output_text("<null>");
        return;
    }

    Header* header = static_cast<Header*>(ptr);
    if (header->tag != Tag_Custom) {
        output_text("<internals>");
        return;
    }

    Custom* custom = static_cast<Custom*>(ptr);
    uint32_t ctor_id = custom->ctor;
    uint32_t size = custom->header.size;

    assert(g_type_graph->ctors && "Type graph has no ctors array");

    // A constructor id need not be its index among the type's constructors, so they are searched.
    const Elm::EcoCtorInfo* ctor_info = nullptr;
    for (uint32_t ci = 0; ci < ctor_count; ++ci) {
        if (g_type_graph->ctors[first_ctor + ci].ctor_id == ctor_id) {
            ctor_info = &g_type_graph->ctors[first_ctor + ci];
            break;
        }
    }
    if (ctor_info == nullptr || ctor_info->field_count != size) {
        output_text("<internals>");
        return;
    }

    assert(g_type_graph->strings && "Type graph has no strings array");
    assert(ctor_info->name_index < g_type_graph->string_count &&
           "Constructor name_index out of bounds");

    output_text(g_type_graph->strings[ctor_info->name_index]);

    if (size > 0) {
        assert(g_type_graph->fields && "Type graph has no fields array");
        assert(ctor_info->first_field + size <= g_type_graph->field_count &&
               "Field indices out of bounds");

        for (uint32_t i = 0; i < size; i++) {
            output_char(' ');

            uint64_t field_val = static_cast<uint64_t>(custom->values[i].i);
            bool is_unboxed = customSlotKind(custom, i) != 0;

            uint32_t field_type_id = g_type_graph->fields[ctor_info->first_field + i].type_id;

            assert(field_type_id < g_type_graph->type_count &&
                   "Invalid field type_id in Custom type graph");

            print_ctor_arg([&] {
                if (is_unboxed) {
                    // A primitive, or an erased wrapper of one.
                    print_typed_slot(field_val, customSlotKind(custom, i), field_type_id, depth - 1);
                } else {
                    print_typed_value(field_val, field_type_id, depth + 1);
                }
            });
        }
    }
}

static void print_typed_value(uint64_t value, uint32_t type_id, int depth) {
    if (depth > kMaxPrintDepth) {
        output_text("...");
        return;
    }

    assert(g_type_graph && "Type graph not initialized");
    assert(g_type_graph->types && "Type graph has no types array");
    assert(type_id < g_type_graph->type_count && "Invalid type_id");
    if (!g_type_graph || !g_type_graph->types || type_id >= g_type_graph->type_count) {
        print_value(value, depth);
        return;
    }

    const Elm::EcoTypeInfo* typeInfo = &g_type_graph->types[type_id];

    switch (typeInfo->kind) {
    case Elm::EcoTypeKind::Primitive: {
        // A boxed primitive is a heap object, or a constant: a Bool, or the Empty constant as "" or ().
        if (isConstantBits(value)) {
            Elm::EcoPrimKind pk = typeInfo->data.primitive.prim_kind;
            if (pk == Elm::EcoPrimKind::Bool) {
                output_text(boolValueBits(value) ? "True" : "False");
            } else if (pk == Elm::EcoPrimKind::String) {
                output_text("\"\"");
            } else if (pk == Elm::EcoPrimKind::Unit) {
                output_text("()");
            } else {
                print_value(value, depth);  // unexpected primitive constant
            }
        } else {
            print_value(value, depth);  // heap ElmInt/Float/Char/String
        }
        break;
    }

    case Elm::EcoTypeKind::List: {
        uint32_t elem_type_id = typeInfo->data.list.elem_type_id;

        assert(elem_type_id < g_type_graph->type_count && "Invalid elem_type_id in List type graph");

        output_char('[');
        bool first = true;
        uint64_t current = value;
        int count = 0;
        const int MAX_LIST_ITEMS = 0x7fffffff; // no cap: Elm prints every element

        while (count < MAX_LIST_ITEMS) {
            // The only constant a list's tail can be is Empty, which is Nil here.
            if (isConstantBits(current)) {
                break;
            }

            void* ptr = hpointerToPtr(current);
            if (!ptr) break;

            Header* header = static_cast<Header*>(ptr);

            uint64_t head_val;
            uint64_t tail_val;
            // 2-bit slot kind of the head (0 boxed, 1 Int, 2 Float, 3 Char).
            uint32_t head_kind = 0;

            if (header->tag == Tag_Cons) {
                Cons* cons = static_cast<Cons*>(ptr);
                head_val = static_cast<uint64_t>(cons->head.i);
                head_kind = tupleFieldKind(cons->header.unboxed, 0);
                tail_val = hpBits(cons->tail);
            } else if (header->tag == Tag_ConsChunk) {
                // The rest of a view's run has no node of its own, so the whole run is printed here and
                // the walk goes on at the node after it.
                ConsChunk* cv = static_cast<ConsChunk*>(ptr);
                ListBacking* lb =
                    static_cast<ListBacking*>(hpointerToPtr(hpBits(cv->backing)));
                u32 cap = lb->header.size;
                u32 run = cap - cv->offset;
                u32 k = (cv->len < run) ? cv->len : run;
                uint32_t ubKind = header->unboxed & 0x3;
                bool ub = ubKind != 0;
                for (u32 i = 0; i < k && count < MAX_LIST_ITEMS; i++, count++) {
                    if (!first) output_char(',');
                    first = false;
                    uint64_t hv =
                        static_cast<uint64_t>(lb->elems[cv->offset + i].i);
                    if (ub) {
                        const Elm::EcoTypeInfo* elemType =
                            &g_type_graph->types[elem_type_id];
                        if (elemType->kind == Elm::EcoTypeKind::Primitive) {
                            printPrimitive(hv, elemType->data.primitive.prim_kind);
                        } else if (elemType->kind == Elm::EcoTypeKind::Wrapper) {
                            print_typed_slot(hv, ubKind, elem_type_id, depth);
                        } else {
                            printPrimitive(hv, primKindOfSlotKind(ubKind));
                        }
                    } else {
                        print_typed_value(hv, elem_type_id, depth + 1);
                    }
                }
                current = hpBits(cv->next);
                continue;
            } else if (header->tag == Tag_Custom) {
                Custom* custom = static_cast<Custom*>(ptr);
                if (!is_list_cons(custom)) break;
                head_val = static_cast<uint64_t>(custom->values[0].i);
                head_kind = fieldKind(custom->unboxed, 0);
                tail_val = static_cast<uint64_t>(custom->values[1].i);
            } else {
                break;
            }

            if (!first) output_char(',');
            first = false;

            if (head_kind != 0) {
                const Elm::EcoTypeInfo* elemType = &g_type_graph->types[elem_type_id];
                if (elemType->kind == Elm::EcoTypeKind::Primitive) {
                    printPrimitive(head_val, elemType->data.primitive.prim_kind);
                } else if (elemType->kind == Elm::EcoTypeKind::Wrapper) {
                    print_typed_slot(head_val, head_kind, elem_type_id, depth);
                } else if (elemType->kind == Elm::EcoTypeKind::Polymorphic) {
                    // An element type left as a type variable: the cell's slot kind says what the head is.
                    printPrimitive(head_val, primKindOfSlotKind(head_kind));
                } else {
                    assert(false && "List head is unboxed but element type is not primitive");
                    output_format("<unboxed-non-prim:0x%llx>", (unsigned long long)head_val);
                }
            } else {
                print_typed_value(head_val, elem_type_id, depth + 1);
            }

            current = tail_val;
            count++;
        }

        if (count >= MAX_LIST_ITEMS) {
            output_text(", ...");
        }
        output_char(']');
        break;
    }

    case Elm::EcoTypeKind::Tuple: {
        uint16_t arity = typeInfo->data.tuple.arity;
        uint32_t first_field = typeInfo->data.tuple.first_field;

        assert(g_type_graph->fields && "Type graph has no fields array");
        assert(first_field + arity <= g_type_graph->field_count && "Tuple field indices out of bounds");

        for (uint16_t i = 0; i < arity; i++) {
            assert(g_type_graph->fields[first_field + i].type_id < g_type_graph->type_count &&
                   "Invalid field type_id in Tuple type graph");
        }

        void* ptr = hpointerToPtr(value);
        if (!ptr) {
            output_text("<null>");
            break;
        }

        Header* header = static_cast<Header*>(ptr);

        if (header->tag == Tag_Tuple2 && arity == 2) {
            Tuple2* tuple = static_cast<Tuple2*>(ptr);
            uint32_t type_a = g_type_graph->fields[first_field].type_id;
            uint32_t type_b = g_type_graph->fields[first_field + 1].type_id;
            uint8_t unboxed = tuple->header.unboxed;

            output_char('(');
            if (tupleFieldKind(unboxed, 0) != 0) {
                // A primitive, or an erased wrapper of one.
                print_typed_slot(static_cast<uint64_t>(tuple->a.i), tupleFieldKind(unboxed, 0), type_a, depth - 1);
            } else {
                print_typed_value(static_cast<uint64_t>(tuple->a.i), type_a, depth + 1);
            }
            output_char(',');
            if (tupleFieldKind(unboxed, 1) != 0) {
                // A primitive, or an erased wrapper of one.
                print_typed_slot(static_cast<uint64_t>(tuple->b.i), tupleFieldKind(unboxed, 1), type_b, depth - 1);
            } else {
                print_typed_value(static_cast<uint64_t>(tuple->b.i), type_b, depth + 1);
            }
            output_char(')');
        } else if (header->tag == Tag_Tuple3 && arity == 3) {
            Tuple3* tuple = static_cast<Tuple3*>(ptr);
            uint32_t type_a = g_type_graph->fields[first_field].type_id;
            uint32_t type_b = g_type_graph->fields[first_field + 1].type_id;
            uint32_t type_c = g_type_graph->fields[first_field + 2].type_id;
            uint8_t unboxed = tuple->header.unboxed;

            output_char('(');
            if (tupleFieldKind(unboxed, 0) != 0) {
                // A primitive, or an erased wrapper of one.
                print_typed_slot(static_cast<uint64_t>(tuple->a.i), tupleFieldKind(unboxed, 0), type_a, depth - 1);
            } else {
                print_typed_value(static_cast<uint64_t>(tuple->a.i), type_a, depth + 1);
            }
            output_char(',');
            if (tupleFieldKind(unboxed, 1) != 0) {
                // A primitive, or an erased wrapper of one.
                print_typed_slot(static_cast<uint64_t>(tuple->b.i), tupleFieldKind(unboxed, 1), type_b, depth - 1);
            } else {
                print_typed_value(static_cast<uint64_t>(tuple->b.i), type_b, depth + 1);
            }
            output_char(',');
            if (tupleFieldKind(unboxed, 2) != 0) {
                // A primitive, or an erased wrapper of one.
                print_typed_slot(static_cast<uint64_t>(tuple->c.i), tupleFieldKind(unboxed, 2), type_c, depth - 1);
            } else {
                print_typed_value(static_cast<uint64_t>(tuple->c.i), type_c, depth + 1);
            }
            output_char(')');
        } else {
            assert(false && "Tuple tag mismatch - value doesn't match type");
            output_text("<tuple-mismatch>");
        }
        break;
    }

    case Elm::EcoTypeKind::Record: {
        uint32_t first_field = typeInfo->data.record.first_field;
        uint32_t field_count = typeInfo->data.record.field_count;

        // The only constant of a record type is the empty record.
        if (isConstantBits(value)) {
            output_text("{}");
            break;
        }

        void* ptr = hpointerToPtr(value);
        if (!ptr) {
            output_text("<null>");
            break;
        }

        Header* header = static_cast<Header*>(ptr);
        if (header->tag != Tag_Record) {
            print_value(value, depth);
            break;
        }

        Record* record = static_cast<Record*>(ptr);
        uint32_t actual_size = record->header.size;
        uint32_t shown = std::min(actual_size, field_count);

        // Elm prints a record's fields sorted by name, but the slots are in layout order (unboxed fields first), so
        // visit them in name order. `strcmp` compares the names' UTF-8 bytes.
        std::vector<uint32_t> order(shown);
        for (uint32_t i = 0; i < shown; i++) order[i] = i;
        auto nameOf = [&](uint32_t i) -> const char* {
            if (!g_type_graph->fields || !g_type_graph->strings ||
                first_field + i >= g_type_graph->field_count) return nullptr;
            uint32_t n = g_type_graph->fields[first_field + i].name_index;
            return n < g_type_graph->string_count ? g_type_graph->strings[n] : nullptr;
        };
        bool named = true;
        for (uint32_t i = 0; i < shown; i++) named = named && nameOf(i) != nullptr;
        if (named) {
            std::sort(order.begin(), order.end(),
                      [&](uint32_t a, uint32_t b) { return std::strcmp(nameOf(a), nameOf(b)) < 0; });
        }

        output_text("{ ");
        for (uint32_t k = 0; k < shown; k++) {
            uint32_t i = order[k];
            if (k > 0) output_text(", ");

            if (g_type_graph->fields && first_field + i < g_type_graph->field_count) {
                const Elm::EcoFieldInfo* field = &g_type_graph->fields[first_field + i];

                if (g_type_graph->strings && field->name_index < g_type_graph->string_count) {
                    output_text(g_type_graph->strings[field->name_index]);
                } else {
                    output_format("f%u", i);
                }
                output_text(" = ");

                uint64_t field_val = static_cast<uint64_t>(record->values[i].i);
                bool is_unboxed = recordSlotKind(record, i) != 0;

                if (is_unboxed) {
                    // A primitive, or an erased wrapper of one.
                    print_typed_slot(field_val, recordSlotKind(record, i), field->type_id, depth - 1);
                } else {
                    print_typed_value(field_val, field->type_id, depth + 1);
                }
            } else {
                output_format("f%u = ", i);
                uint64_t field_val = static_cast<uint64_t>(record->values[i].i);
                print_value(field_val, depth + 1);
            }
        }
        output_text(" }");
        break;
    }

    case Elm::EcoTypeKind::Custom: {
        uint32_t first_ctor = typeInfo->data.custom.first_ctor;
        uint32_t ctor_count = typeInfo->data.custom.ctor_count;

        // A tensor, whatever the type declares. Only C++ code creates one, so the type's name decides the form.
        if (!isConstantBits(value)) {
            void* tp = hpointerToPtr(value);
            if (tp && !isViewBits(value) && static_cast<Header*>(tp)->tag == Tag_Tensor) {
                print_tensor(static_cast<const ElmTensor*>(tp), isMjsTypeName(Elm::tg::typeName(type_id)));
                break;
            }
        }

        // A value built by kernel code need not have the shape its declared type describes, so a mismatch
        // prints `<internals>` rather than asserting.
        if (ctor_count == 0) {
            void* bp = isConstantBits(value) ? nullptr : hpointerToPtr(value);
            uint32_t btag = bp ? static_cast<Header*>(bp)->tag : 0;
            if (bp && (btag == Tag_ByteBuffer || btag == Tag_LargeByteHeader || btag == Tag_ByteBufferSlice)) {
                // Bytes, which Elm prints as `<N bytes>`.
                output_format("<%u bytes>", static_cast<Header*>(bp)->size);
            } else {
                output_text("<internals>");
            }
            break;
        }

        BuiltinContainer builtin = builtin_container_of(type_id);
        if (builtin != BuiltinContainer::None) {
            print_builtin_container(value, type_id, builtin, depth);
            break;
        }

        // eco/system's Hash.Hashed prints as its value: its type is declared with one constructor whose one field is
        // the value's type, which the type graph records. The value is either in an ElmHashed, or is the word itself
        // with the view bit set.
        if (!isConstantBits(value)) {
            void* hp = hpointerToPtr(value);
            if (hp && (isViewBits(value) || static_cast<Header*>(hp)->tag == Tag_Hashed)) {
                // The value in its own kind: a raw Int, Float or Char is printed by that kind.
                const ElmHashed* hw = isViewBits(value) ? nullptr : static_cast<ElmHashed*>(hp);
                const uint32_t innerKind = hw ? hashedValueKind(hw) : 0;
                uint64_t inner = isViewBits(value) ? stripView(value) : 0;
                if (hw) std::memcpy(&inner, &hw->value, sizeof inner);
                const Elm::EcoCtorInfo* hInfo = (ctor_count == 1 && g_type_graph->ctors && g_type_graph->fields)
                    ? &g_type_graph->ctors[first_ctor] : nullptr;
                if (hInfo && hInfo->field_count == 1 && innerKind != 0) {
                    print_typed_slot(inner, innerKind, g_type_graph->fields[hInfo->first_field].type_id, depth);
                } else if (hInfo && hInfo->field_count == 1) {
                    print_typed_value(inner, g_type_graph->fields[hInfo->first_field].type_id, depth);
                } else if (innerKind != 0) {
                    printPrimitive(inner, primKindOfSlotKind(innerKind));
                } else {
                    print_value(inner, depth);
                }
                break;
            }
        }

        // A constant of a custom type is a constructor without fields. A null-cons word carries the constructor's id;
        // the Empty constant carries none, so it is named as the first constructor without fields.
        if (isConstantBits(value)) {
            assert(g_type_graph->ctors && "Type graph has no ctors array");
            if (isNullConsBits(value)) {
                uint32_t want = nullConsTagBits(value);
                bool found = false;
                for (uint32_t ci = 0; ci < ctor_count; ++ci) {
                    const Elm::EcoCtorInfo* nInfo = &g_type_graph->ctors[first_ctor + ci];
                    if (nInfo->ctor_id == want) {
                        output_text(g_type_graph->strings[nInfo->name_index]);
                        found = true;
                        break;
                    }
                }
                if (!found) output_format("<ctor %u>", want);
                break;
            }
            for (uint32_t ci = 0; ci < ctor_count; ++ci) {
                const Elm::EcoCtorInfo* nInfo = &g_type_graph->ctors[first_ctor + ci];
                if (nInfo->field_count == 0) {
                    output_text(g_type_graph->strings[nInfo->name_index]);
                    break;
                }
            }
            break;
        }

        print_custom_heap(value, first_ctor, ctor_count, depth);
        break;
    }

    case Elm::EcoTypeKind::Tagged: {
        // The word's bits 43-52 name the constructor; for one without fields, that is its null-cons word's index.
        const uint32_t first_ctor = typeInfo->data.custom.first_ctor;
        const uint32_t ctor_count = typeInfo->data.custom.ctor_count;
        const uint32_t want = wordTag(value);
        const Elm::EcoCtorInfo* info = nullptr;
        for (uint32_t ci = 0; ci < ctor_count; ++ci) {
            if (g_type_graph->ctors[first_ctor + ci].ctor_id == want) {
                info = &g_type_graph->ctors[first_ctor + ci];
                break;
            }
        }
        if (info == nullptr) {
            output_text("<internals>");
            break;
        }
        const bool bare = (info->field_count & 0x80000000u) != 0;
        const uint32_t nfields = info->field_count & 0x7FFFFFFFu;
        const uint64_t untagged = value & ~WORD_TAG_MASK;
        if (nfields == 0) {
            output_text(g_type_graph->strings[info->name_index]);
        } else if (bare) {
            output_text(g_type_graph->strings[info->name_index]);
            output_char(' ');
            const uint32_t field_type_id = g_type_graph->fields[info->first_field].type_id;
            print_ctor_arg([&] { print_typed_value(untagged, field_type_id, depth + 1); });
        } else {
            print_custom_heap(untagged, first_ctor, ctor_count, depth);
        }
        break;
    }

    case Elm::EcoTypeKind::Wrapper:
        print_wrapper(value, 0, typeInfo, depth);
        break;

    case Elm::EcoTypeKind::Nullable: {
        // The constructor without fields is exactly the type's null word (Empty, a null-cons word or a spare word); any
        // other value is the field itself.
        const auto& n = typeInfo->data.nullable;
        uint32_t nullName = n.null_name & 0xFFFFFu;
        bool isNull = value == nullableNullWord(n.null_name);
        if (!g_type_graph->strings || nullName >= g_type_graph->string_count ||
            n.value_name >= g_type_graph->string_count) {
            output_text("<internals>");
            break;
        }
        if (isNull) {
            output_text(g_type_graph->strings[nullName]);
        } else {
            output_text(g_type_graph->strings[n.value_name]);
            output_char(' ');
            print_ctor_arg([&] { print_typed_value(value, n.field_type_id, depth + 1); });
        }
        break;
    }

    case Elm::EcoTypeKind::Function:
        output_text("<function>");
        break;

    case Elm::EcoTypeKind::Polymorphic:
        // The heap tag says what the value is.
        print_value(value, depth);
        break;
    }
}

extern "C" void eco_output_text(const char* text) {
    output_text(text);
}

extern "C" void eco_print_value(HPtr value) {
    print_value(value.toBits(), 0);
}

extern "C" void eco_print_elm_value(HPtr value) {
    uint64_t value_bits = value.toBits();
    if (print_if_constant(value_bits)) {
        return;
    }

    void* ptr = hpointerToPtr(value_bits);
    if (!ptr) {
        output_text("<null>");
        return;
    }

    Header* header = static_cast<Header*>(ptr);

    if (header->tag == Tag_Custom) {
        Custom* custom = static_cast<Custom*>(ptr);
        if (custom->ctor == 0 && custom->header.size == 1) {
            uint32_t k = static_cast<uint32_t>(fieldKind(custom->unboxed, 0));
            if (k != 0) {
                print_unboxable_slot(custom->values[0], k, 0);
            } else {
                uint64_t inner = static_cast<uint64_t>(custom->values[0].i);
                if (inner < 0x10000) {
                    output_format("%lld", (long long)inner);
                } else if (!print_if_constant(inner)) {
                    eco_print_elm_value(HPtr::fromBits(inner));
                }
            }
            return;
        }
    }

    print_value(value_bits, 0);
}

extern "C" HPtr eco_value_to_string(HPtr value) {
    std::ostringstream capture;
    std::ostringstream* prev = tl_output_stream;
    tl_output_stream = &capture;

    print_value(value.toBits(), 0);

    tl_output_stream = prev;

    // Allocated only after printing, which reads `value`: the allocation may move it.
    std::string result = capture.str();
    HPointer strPtr = alloc::allocStringFromUTF8(result);

    return HPtr::fromHPointer(strPtr);
}

extern "C" HPtr eco_value_to_string_typed(HPtr value, int64_t type_id) {
    uint64_t value_bits = value.toBits();
    std::ostringstream capture;
    std::ostringstream* prev = tl_output_stream;
    tl_output_stream = &capture;

    if (type_id >= 0 && g_type_graph && g_type_graph->types &&
        static_cast<uint32_t>(type_id) < g_type_graph->type_count) {
        print_typed_value(value_bits, static_cast<uint32_t>(type_id), 0);
    } else {
        print_value(value_bits, 0);
    }

    tl_output_stream = prev;

    std::string result = capture.str();
    HPointer strPtr = alloc::allocStringFromUTF8(result);

    return HPtr::fromHPointer(strPtr);
}

extern "C" HPtr eco_value_to_string_typed_slot(uint64_t bits, uint8_t kind, int64_t type_id) {
    if (kind == 0) return eco_value_to_string_typed(HPtr::fromBits(bits), type_id);
    std::ostringstream capture;
    std::ostringstream* prev = tl_output_stream;
    tl_output_stream = &capture;

    if (type_id >= 0 && g_type_graph && g_type_graph->types &&
        static_cast<uint32_t>(type_id) < g_type_graph->type_count) {
        print_typed_slot(bits, kind, static_cast<uint32_t>(type_id), 0);
    } else {
        printPrimitive(bits, primKindOfSlotKind(kind));
    }

    tl_output_stream = prev;

    std::string result = capture.str();
    HPointer strPtr = alloc::allocStringFromUTF8(result);
    return HPtr::fromHPointer(strPtr);
}

//===----------------------------------------------------------------------===//
// GC Interface
//===----------------------------------------------------------------------===//

extern "C" void eco_safepoint() {
}

extern "C" void __eco_safepoint_poll() {
    auto& alloc = Elm::Allocator::instance();
    if (!alloc.shouldCollectAtSafepoint())
        return;
    alloc.collectAtSafepoint();
}

extern "C" void eco_minor_gc() {
    Allocator::instance().minorGC();
}

extern "C" void eco_major_gc() {
    Allocator::instance().majorGC();
}

extern "C" void eco_gc_add_root(uint64_t* root_ptr) {
    Allocator::instance().getRootSet().addJitRoot(root_ptr);
}

extern "C" void eco_gc_remove_root(uint64_t* root_ptr) {
    Allocator::instance().getRootSet().removeJitRoot(root_ptr);
}

extern "C" uint64_t eco_gc_jit_root_count() {
    return Allocator::instance().getRootSet().getJitRoots().size();
}

extern "C" void eco_gc_add_value_root(uint64_t* value_ptr) {
    Allocator::instance().getRootSet().addRoot(reinterpret_cast<HPointer*>(value_ptr));
}

extern "C" void eco_gc_remove_value_root(uint64_t* value_ptr) {
    Allocator::instance().getRootSet().removeRoot(reinterpret_cast<HPointer*>(value_ptr));
}

extern "C" size_t eco_gc_stack_range_point() {
    return Allocator::instance().getRootSet().stackRangePoint();
}

extern "C" void eco_gc_push_stack_range(uint64_t* base, size_t count, uint64_t hpointer_mask) {
    if (!base || count == 0) return;
    assert(count <= 64 && "stack root range exceeds 64-slot limit");
    Allocator::instance().getRootSet().pushStackRootRange(
        reinterpret_cast<HPointer*>(base), count, hpointer_mask);
}

extern "C" void eco_gc_restore_stack_range_point(size_t point) {
    Allocator::instance().getRootSet().restoreStackRangePoint(point);
}

//===----------------------------------------------------------------------===//
// Tag Extraction
//===----------------------------------------------------------------------===//

extern "C" uint32_t eco_get_header_tag(HPtr obj_hptr) {
    void* obj = hpointerToPtr(obj_hptr.toBits());
    if (!obj) return 0;

    Header* header = static_cast<Header*>(obj);
    return header->tag;
}

extern "C" uint32_t eco_get_custom_ctor(HPtr obj_hptr) {
    void* obj = hpointerToPtr(obj_hptr.toBits());
    if (!obj) return 0;

    Custom* custom = static_cast<Custom*>(obj);
    return custom->ctor;
}

/// Aborts in `ECO_HEAP_VALIDATE` builds, naming `where`, if `bits` is a heap word with a constructor index or the view
/// bit in its upper bits (`WORD_KEEP_MASK`). Does nothing in other builds.
///
/// Such a word is a value of a tagged union, or a `Hashed` that is its value's own word. The object it refers to need
/// not stand for the value itself: for a constructor stored as its field's word it is the field's value, and for a
/// `Hashed` it is the object that the hashed value's own word refers to.
static inline void assertUntaggedHeapWord([[maybe_unused]] uint64_t bits, [[maybe_unused]] const char* where) {
#if ECO_HEAP_VALIDATE
    if (!isConstantBits(bits) && (bits & WORD_KEEP_MASK) != 0) {
        std::fprintf(stderr, "%s: received a tagged or view heap word 0x%016llx (HEAP_086, HEAP_091)\n", where,
                     static_cast<unsigned long long>(bits));
        std::abort();
    }
#endif
}

extern "C" uint32_t eco_get_tag(HPtr val) {
    // A 0 word is not a value. It is no constant either, so the code below would take it for an object at address 0.
    assert(val.bits != 0 && "eco_get_tag: null HPointer");
    assertUntaggedHeapWord(val.bits, "eco_get_tag");
    HPointer hp = val.toHPointer();
    // Both tests must come before the last line, which reads the constant as a Bool.
    if (isConstantBits(val.bits)) {
        if (isNullConsBits(val.bits)) {
            return nullConsTagBits(val.bits);
        }
        if (isEmptyBits(val.bits)) {
            return CONSTANT_TAG;
        }
        return static_cast<uint32_t>(boolValueBits(val.bits));
    }

    void* obj = Allocator::resolveFast(hp);

    Header* header = static_cast<Header*>(obj);

    switch (header->tag) {
        case Tag_Cons:
        case Tag_ConsChunk:
            return 1;
        case Tag_Custom:
            return static_cast<Custom*>(obj)->ctor;
        default:
            return 0;
    }
}

//===----------------------------------------------------------------------===//
// List Element Access
//===----------------------------------------------------------------------===//

/// Writes the first element of the list node `obj` to `out` and its slot kind to `kind`, and returns true,
/// if `obj` is a cons cell or chunk view; otherwise returns false and writes nothing. Never allocates.
static inline bool listFirstElem(void* obj, Unboxable& out, uint32_t& kind) {
    Header* hdr = getHeader(obj);
    if (hdr->tag == Tag_Cons) {
        Cons* c = static_cast<Cons*>(obj);
        out = c->head;
        kind = tupleFieldKind(hdr->unboxed, 0);
        return true;
    }
    if (hdr->tag == Tag_ConsChunk) {
        ConsChunk* cv = static_cast<ConsChunk*>(obj);
        ListBacking* lb = static_cast<ListBacking*>(
            Allocator::resolveFast(cv->backing));
        out = lb->elems[cv->offset];
        kind = hdr->unboxed & 0x3;
        return true;
    }
    return false;
}

/// Returns the first element of the list node `cons`, whose element type is Int, Float or Char, as the raw slot. A node
/// that is no list node gives 0.
///
/// Such an element must be stored raw. In `ECO_HEAP_VALIDATE` builds a slot of kind 0 aborts with a message that names
/// `fn`. `cons` must not be an embedded constant.
static inline Unboxable primitiveListHead(HPtr cons, [[maybe_unused]] const char* fn) {
    void* obj = Allocator::resolveFast(cons.toHPointer());
    Unboxable head;
    uint32_t kind;
    if (!listFirstElem(obj, head, kind)) {
        head.i = 0;
        return head;
    }
#if ECO_HEAP_VALIDATE
    if (kind == 0) {
        std::fprintf(stderr, "[heap-validate] G1 (HEAP_046): %s read a primitive list head stored boxed\n", fn);
        std::fflush(stderr);
        std::abort();
    }
#endif
    return head;
}

extern "C" int64_t eco_cons_head_i64(HPtr cons) {
    return primitiveListHead(cons, "eco_cons_head_i64").i;
}

extern "C" double eco_cons_head_f64(HPtr cons) {
    return primitiveListHead(cons, "eco_cons_head_f64").f;
}

extern "C" uint32_t eco_cons_head_char(HPtr cons) {
    return primitiveListHead(cons, "eco_cons_head_char").c;
}

extern "C" HPtr eco_list_head_hybrid(HPtr list) {
    void* obj = Allocator::resolveFast(list.toHPointer());
    Unboxable head;
    uint32_t kind;
    if (!listFirstElem(obj, head, kind)) return HPtr::fromBits(0);
    return HPtr::fromBits(static_cast<uint64_t>(head.i));
}

extern "C" HPtr eco_list_tail_hybrid(HPtr list) {
    HPointer tail = alloc::listTailOf(list.toHPointer());
    return HPtr::fromBits(hpBits(tail));
}

extern "C" int32_t eco_string_uncons_char(HPtr s) {
    if (isConstantBits(s.bits)) return -1;
    return StringOps::unconsChar(Allocator::resolveFast(s.toHPointer()));
}

extern "C" HPtr eco_string_uncons_rest(HPtr s) {
    if (isConstantBits(s.bits)) return s;
    return HPtr::fromBits(hpBits(StringOps::unconsRest(Allocator::resolveFast(s.toHPointer()))));
}

//===----------------------------------------------------------------------===//
// String spans
//===----------------------------------------------------------------------===//

extern "C" void* eco_string_data(HPtr s) {
    if (isConstantBits(s.bits)) return nullptr;
    void* obj = Allocator::resolveFast(s.toHPointer());
    if (StringOps::isUtf8(obj))
        return const_cast<u8*>(StringOps::utf8Bytes(obj).first);
    return const_cast<u16*>(StringOps::singleSegmentView(obj).first);
}

extern "C" void eco_string_check_width([[maybe_unused]] HPtr s, [[maybe_unused]] int32_t width) {
    assert((isConstantBits(s.bits) ||
            (StringOps::isUtf8(Allocator::resolveFast(s.toHPointer())) ? 1 : 2) == width) &&
           "eco.span.cursor: the String is not of the cursor's width (plans/eco-span-04 D1)");
}

namespace {

/// One rope that `eco_string_flat` flattened and its flat copy. The root scanner of the cache keeps both current across
/// collections, and so keeps both alive while they are in the cache.
struct FlatEntry {
    uint64_t rope = 0;  ///< The rope's word; 0 in an unused entry.
    uint64_t flat = 0;  ///< The copy's word.
    uint64_t bytes = 0;  ///< The size of the copy's units.
    uint64_t stamp = 0;  ///< When the entry was last used, by `FlatCache::clock`.
};

/// The number of entries in a thread's flat cache.
constexpr int kFlatCacheEntries = 4;
/// The most bytes that the copies in a thread's flat cache may hold together, leaving out the newest.
constexpr uint64_t kFlatCacheBudget = 16ull << 20;

/// One thread's last ropes flattened by `eco_string_flat`.
///
/// A program that reads one rope step by step, as elm/parser does its source, would without a cache copy the rope at
/// every step, and with a single entry it would do so when it alternates between two sources. A rope is found by its
/// word. That is sound because an entry keeps its rope alive, so no other object can take the rope's address, and a
/// collection updates the word when the rope moves.
struct FlatCache {
    FlatEntry e[kFlatCacheEntries];  ///< The entries, in no order.
    uint64_t clock = 0;  ///< Counts the uses, for `FlatEntry::stamp`.
    bool registered = false;  ///< Whether a root scanner has been registered for this cache.
    uint64_t generation = 0;  ///< The `Allocator::heapGeneration` it was registered under.
};

/// Returns the calling thread's flat cache, first emptying it and registering its root scanner if that has not been
/// done since the heap was last reset. The cache lasts until the thread ends.
FlatCache& flatCache() {
    static thread_local FlatCache c;
    const uint64_t gen = Allocator::instance().heapGeneration();
    if (!c.registered || c.generation != gen) {
        c.registered = true;
        c.generation = gen;
        for (FlatEntry& x : c.e) x = FlatEntry{};
        c.clock = 0;
        FlatCache* cp = &c;
        Allocator::instance().getRootSet().addExternalRootScanner(
            [cp](RootSet::EvacuateFn evac) {
                for (FlatEntry& x : cp->e) {
                    if (x.rope != 0) evac(x.rope);
                    if (x.flat != 0) evac(x.flat);
                }
            }, "string-flat-cache");
    }
    return c;
}

} // namespace

extern "C" HPtr eco_string_flat(HPtr s) {
    if (isConstantBits(s.bits)) return s;
    HPointer hp = s.toHPointer();
    if (!StringOps::isRope(Allocator::resolveFast(hp))) return s;
    FlatCache& cache = flatCache();
    for (FlatEntry& x : cache.e) {
        if (x.rope == s.bits && x.flat != 0) {
            x.stamp = ++cache.clock;
            return HPtr::fromBits(x.flat);
        }
    }
    // The copy's allocation may collect and move the rope, so `hp` is rooted across it, and the entry below is keyed by
    // the rope's word after it.
    uint64_t flat;
    if (Allocator::instance().getConfig().utf8_strings_enabled &&
        StringOps::allUnitsAscii(Allocator::resolveFast(hp))) {
        // An all-ASCII rope flattens to a UTF-8 form, half the bytes of a UTF-16 copy. The rope is read after the
        // allocation.
        const u32 n = static_cast<Header*>(Allocator::resolveFast(hp))->size;
        // The rope stays rooted to the end: `finishAsciiOut` may collect too, when it makes a view of large Bytes.
        Elm::StackRootGuard guard(&hp);
        StringOps::AsciiOut out = StringOps::allocAsciiOut(n);
        u32 written = 0;
        StringOps::forEachSegmentEx(
            Allocator::resolveFast(hp),
            [&](const u16* p, u32 k) {
                for (u32 i = 0; i < k; ++i) out.dst[written + i] = static_cast<u8>(p[i]);
                written += k;
            },
            [&](const u8* p, u32 k) {
                std::memcpy(out.dst + written, p, k);
                written += k;
            });
        flat = hpBits(StringOps::finishAsciiOut(out));
    } else {
        // flattenToLeaf copies the units out before it allocates.
        Elm::StackRootGuard guard(&hp);
        flat = hpBits(StringOps::flattenToLeaf(hp));
    }
    // The new entry takes an empty slot or the least recently used one, then the oldest other entries go while the
    // others keep more than the budget alive. The copy's size is read now, after the last allocation.
    void* flatObj = Allocator::resolveFast(HPtr::fromBits(flat).toHPointer());
    const uint64_t bytes = static_cast<uint64_t>(static_cast<Header*>(flatObj)->size) *
                           (StringOps::isUtf8(flatObj) ? 1 : 2);
    FlatEntry* slot = &cache.e[0];
    for (FlatEntry& x : cache.e) {
        if (x.rope == 0) {
            slot = &x;
            break;
        }
        if (x.stamp < slot->stamp) slot = &x;
    }
    *slot = FlatEntry{hpBits(hp), flat, bytes, ++cache.clock};
    Elm::scopes::noteKept();
    for (;;) {
        uint64_t others = 0;
        FlatEntry* oldest = nullptr;
        for (FlatEntry& x : cache.e) {
            if (&x == slot || x.rope == 0) continue;
            others += x.bytes;
            if (!oldest || x.stamp < oldest->stamp) oldest = &x;
        }
        if (others <= kFlatCacheBudget || !oldest) break;
        *oldest = FlatEntry{};
    }
    return HPtr::fromBits(flat);
}

extern "C" uint64_t eco_string_flat_cached(uint64_t rope) {
    FlatCache& cache = flatCache();
    for (FlatEntry& x : cache.e) {
        if (x.rope == rope && x.flat != 0) {
            x.stamp = ++cache.clock;
            return x.flat;
        }
    }
    return 0;
}

extern "C" int64_t eco_string_eq(HPtr a, HPtr b) {
    if (a.bits == b.bits) return 1;
    const bool ca = isConstantBits(a.bits), cb = isConstantBits(b.bits);
    // The Empty constant is the only String constant: equal to a String of length 0 only.
    if (ca || cb) {
        if (ca && cb) return 0;
        return alloc::isZeroLengthString(Allocator::resolveFast((ca ? b : a).toHPointer())) ? 1 : 0;
    }
    return StringOps::equal(Allocator::resolveFast(a.toHPointer()), Allocator::resolveFast(b.toHPointer())) ? 1 : 0;
}

extern "C" HPtr eco_string_extract(HPtr s, int64_t start, int64_t n) {
    if (n <= 0 || isConstantBits(s.bits)) return HPtr::fromBits(hpBits(alloc::emptyString()));
    return HPtr::fromBits(hpBits(StringOps::sliceCopy(Allocator::resolveFast(s.toHPointer()), start, n)));
}

extern "C" HPtr eco_string_view(HPtr s, int64_t start, int64_t n) {
    if (n <= 0 || isConstantBits(s.bits)) return HPtr::fromBits(hpBits(alloc::emptyString()));
    return HPtr::fromBits(hpBits(StringOps::sliceShare(Allocator::resolveFast(s.toHPointer()), start, n)));
}

extern "C" uint8_t eco_utf8_strings_enabled() {
    return Allocator::instance().getConfig().utf8_strings_enabled ? 1 : 0;
}

extern "C" HPtr eco_string_builder_alloc(int64_t n, int32_t width) {
    assert(n >= 0 && n <= static_cast<int64_t>(UINT32_MAX) && "eco_string_builder_alloc: bad length");
    if (n == 0) return HPtr::fromBits(hpBits(alloc::emptyString()));
    if (width == 1 && Allocator::instance().getConfig().utf8_strings_enabled) {
        // For a large String this is a UTF-8 view over separately allocated bytes, made now, so the String is final and
        // the units are written into those bytes. A UTF-8 form must be all ASCII from the start, and neither kind of
        // storage is zeroed, so the bytes are set to 0 here.
        StringOps::AsciiOut out = StringOps::allocAsciiOut(static_cast<size_t>(n));
        std::memset(out.dst, 0, static_cast<size_t>(n));
        return HPtr::fromBits(hpBits(StringOps::finishAsciiOut(out)));
    }
    return HPtr::fromBits(hpBits(alloc::allocStringBlank(static_cast<size_t>(n)).hp));
}

namespace {

/// One thread's String unit scratch: the UTF-16 units pushed since the oldest open mark. It holds no heap pointers, so
/// it needs no root scanner.
///
/// Compiled code may push a code point inline, through the address `eco_string_scratch_state` returns: it stores one
/// unit when the code point is below 0x10000 and `len < cap`, and calls `eco_string_scratch_push_cp` otherwise. So the
/// layout of the first three members must not change. Such code must read all three again at every push, because a
/// nested accumulation may grow the buffer.
struct StringScratch {
    u16* data = nullptr;  ///< The units, `len` of them in a buffer from `realloc`; null until the first mark.
    uint64_t len = 0;  ///< The number of units pushed and not popped.
    uint64_t cap = 0;  ///< The number of units `data` has room for.
    uint64_t generation = ~uint64_t(0);  ///< The `Allocator::heapGeneration` of the last mark; all ones before it.
};
static_assert(offsetof(StringScratch, data) == 0 && offsetof(StringScratch, len) == 8 &&
                  offsetof(StringScratch, cap) == 16,
              "compiled code's inline push reads these offsets");

/// Returns the calling thread's String unit scratch, which lasts until the thread ends. Its buffer is never freed.
StringScratch& stringScratch() {
    static thread_local StringScratch s;
    return s;
}

/// Makes room for at least `extra` more units in `s`, doubling the buffer. Throws `std::bad_alloc` if that fails.
[[gnu::noinline]] void stringScratchGrow(StringScratch& s, uint64_t extra) {
    uint64_t want = s.len + extra;
    uint64_t cap = s.cap ? s.cap : 4096;
    while (cap < want) cap *= 2;
    u16* d = static_cast<u16*>(std::realloc(s.data, cap * sizeof(u16)));
    if (!d) throw std::bad_alloc();
    s.data = d;
    s.cap = cap;
}

} // namespace

namespace {

/// One thread's stack of rope leaves: the flat Strings of the ropes being walked, each rope's leaves in order above a
/// mark. A root scanner keeps its entries current across collections, so a walk may collect while leaves that it has
/// not reached yet wait here.
struct LeafStack {
    std::vector<uint64_t> leaves;  ///< The leaves' HPointer words.
    bool registered = false;  ///< Whether a root scanner has been registered for this stack.
    uint64_t generation = 0;  ///< The `Allocator::heapGeneration` it was registered under.
};

/// Returns the calling thread's leaf stack, first emptying it and registering its root scanner if that has not been
/// done since the heap was last reset. The stack lasts until the thread ends.
LeafStack& leafStack() {
    static thread_local LeafStack s;
    const uint64_t gen = Allocator::instance().heapGeneration();
    if (!s.registered || s.generation != gen) {
        s.registered = true;
        s.generation = gen;
        s.leaves.clear();
        s.leaves.reserve(256);
        LeafStack* sp = &s;
        Allocator::instance().getRootSet().addExternalRootScanner(
            [sp](RootSet::EvacuateFn evac) {
                for (uint64_t& w : sp->leaves)
                    if (w != 0) evac(w);
            }, "string-leaf-stack");
    }
    return s;
}

} // namespace

extern "C" int64_t eco_string_leaves_mark(void) {
    return static_cast<int64_t>(leafStack().leaves.size());
}

extern "C" int64_t eco_string_leaves_push(HPtr s) {
    LeafStack& st = leafStack();
    if (isConstantBits(s.bits)) return 0;
    const size_t before = st.leaves.size();
    // An in-order walk with an explicit stack of nodes, so that a tall rope cannot overflow the C++ stack. Nothing here
    // allocates on the Elm heap, so the node addresses stay valid during the walk.
    std::vector<void*> pending;
    pending.push_back(Allocator::resolveFast(s.toHPointer()));
    while (!pending.empty()) {
        void* obj = pending.back();
        pending.pop_back();
        if (!obj) continue;
        Header* h = static_cast<Header*>(obj);
        if (h->tag == Tag_StringRope) {
            ElmStringRope* r = static_cast<ElmStringRope*>(obj);
            // Right first, so the left child is visited first.
            if (!alloc::isEmbeddedConstant(r->right)) pending.push_back(Allocator::resolveFast(r->right));
            if (!alloc::isEmbeddedConstant(r->left)) pending.push_back(Allocator::resolveFast(r->left));
            continue;
        }
        if (h->size == 0) continue;
        st.leaves.push_back(hpBits(Allocator::instance().wrap(obj)));
    }
    return static_cast<int64_t>(st.leaves.size() - before);
}

extern "C" HPtr eco_string_leaf_at(int64_t mark, int64_t i) {
    LeafStack& st = leafStack();
    assert(mark >= 0 && i >= 0 && static_cast<size_t>(mark + i) < st.leaves.size() &&
           "eco_string_leaf_at: out of range");
    return HPtr::fromBits(st.leaves[static_cast<size_t>(mark + i)]);
}

extern "C" void eco_string_leaves_pop(int64_t mark) {
    LeafStack& st = leafStack();
    assert(mark >= 0 && static_cast<size_t>(mark) <= st.leaves.size() && "eco_string_leaves_pop: bad mark");
    st.leaves.resize(static_cast<size_t>(mark));
}

extern "C" void* eco_string_scratch_state(void) {
    return &stringScratch();
}

extern "C" int64_t eco_string_scratch_mark(void) {
    StringScratch& s = stringScratch();
    const uint64_t gen = Allocator::instance().heapGeneration();
    if (s.generation != gen) {
        s.generation = gen;
        s.len = 0;
    }
    if (s.cap < 4096) stringScratchGrow(s, 4096);
    return static_cast<int64_t>(s.len);
}

extern "C" void eco_string_scratch_push_cp(int64_t cp) {
    StringScratch& s = stringScratch();
    if (s.cap - s.len < 2) stringScratchGrow(s, 2);
    const uint32_t c = static_cast<uint32_t>(cp);
    if (c >= 0x10000) {
        const uint32_t v = c - 0x10000;
        s.data[s.len++] = static_cast<u16>(0xD800 + (v >> 10));
        s.data[s.len++] = static_cast<u16>(0xDC00 + (v & 0x3FF));
    } else {
        s.data[s.len++] = static_cast<u16>(c);
    }
}

extern "C" void eco_string_scratch_push_unit(int64_t unit) {
    StringScratch& s = stringScratch();
    if (s.len == s.cap) stringScratchGrow(s, 1);
    s.data[s.len++] = static_cast<u16>(unit);
}

extern "C" HPtr eco_string_scratch_finish(int64_t mark) {
    StringScratch& s = stringScratch();
    assert(mark >= 0 && static_cast<uint64_t>(mark) <= s.len && "eco_string_scratch_finish: bad mark");
    const size_t start = static_cast<size_t>(mark);
    const size_t n = static_cast<size_t>(s.len) - start;
    // The buffer is not on the heap, and nothing is pushed while this runs, so `units` stays valid across a collection
    // in the allocation below.
    const u16* units = s.data + start;
    HPointer result;
    if (n == 0) {
        result = alloc::emptyString();
    } else {
        u16 acc = 0;
        for (size_t i = 0; i < n; ++i) acc |= units[i];
        if (acc < 0x80 && Allocator::instance().getConfig().utf8_strings_enabled) {
            StringOps::AsciiOut out = StringOps::allocAsciiOut(n);
            u8* dst = out.dst;
            for (size_t i = 0; i < n; ++i) dst[i] = static_cast<u8>(units[i]);
            result = StringOps::finishAsciiOut(out);
        } else {
            result = alloc::allocString(units, n);
        }
    }
    s.len = start;
    return HPtr::fromBits(hpBits(result));
}

extern "C" HPtr eco_list_pos_view(HPtr node, int64_t idx) {
    if (idx == 0) return node;
    HPointer hp = node.toHPointer();
    ConsChunk* cv = static_cast<ConsChunk*>(Allocator::resolveFast(hp));
    assert(getHeader(cv)->tag == Tag_ConsChunk &&
           "eco_list_pos_view: idx > 0 on a non-chunk node");
    u8 kind = static_cast<u8>(getHeader(cv)->unboxed & 0x3);
    HPointer view = alloc::consChunkView(
        cv->backing, cv->offset + static_cast<u32>(idx),
        cv->len - static_cast<u32>(idx), cv->next, kind);
    return HPtr::fromBits(hpBits(view));
}

//===----------------------------------------------------------------------===//
// List scratch stack
//
// The stack lives outside the heap, so it can grow while the list it will become is not yet built. A root scanner keeps
// its boxed entries current.
//===----------------------------------------------------------------------===//

namespace {

/// One thread's list scratch stack: entry i, for i below `len`, is `bits[i]`, of slot kind `kinds[i]`.
///
/// Compiled code may push inline, through the address `eco_list_scratch_state` returns: it stores the entry when `len <
/// cap` and then writes `len + 1`, and calls a push function otherwise. So the layout of the first four members must
/// not change. Such code must read them again at every push, because a nested accumulation may grow the arrays.
struct ListScratch {
    /// The entries' words, in a buffer from `realloc`; null until the stack is first registered.
    uint64_t* bits = nullptr;
    u8* kinds = nullptr;  ///< The entries' slot kinds, in another buffer, null for as long.
    uint64_t len = 0;  ///< The number of entries pushed and not popped.
    uint64_t cap = 0;  ///< The number of entries that both arrays have room for.
    bool registered = false;  ///< Whether a root scanner has been registered for this stack.
    uint64_t generation = 0;  ///< The `Allocator::heapGeneration` it was registered under.
};
static_assert(offsetof(ListScratch, bits) == 0 && offsetof(ListScratch, kinds) == 8 &&
                  offsetof(ListScratch, len) == 16 && offsetof(ListScratch, cap) == 24,
              "compiled code's inline push reads these offsets");

/// Makes room for at least `extra` more entries in `s`, doubling both arrays. Throws `std::bad_alloc` if that fails.
[[gnu::noinline]] void listScratchGrow(ListScratch& s, uint64_t extra) {
    uint64_t want = s.len + extra;
    uint64_t cap = s.cap ? s.cap : 1024;
    while (cap < want) cap *= 2;
    auto* b = static_cast<uint64_t*>(std::realloc(s.bits, cap * sizeof(uint64_t)));
    if (!b) throw std::bad_alloc();
    s.bits = b;
    auto* k = static_cast<u8*>(std::realloc(s.kinds, cap));
    if (!k) throw std::bad_alloc();
    s.kinds = k;
    s.cap = cap;
}

/// Returns the calling thread's scratch stack, first registering its root scanner with the calling thread's root set if
/// none is registered under the current heap generation, and then emptying it. The stack lasts until the thread ends.
///
/// A heap reset destroys the root set and its scanners but not this thread-local stack, so without the generation check
/// entries pushed after a reset would never be kept current.
ListScratch& listScratchRegistered() {
    static thread_local ListScratch s;
    const uint64_t gen = Allocator::instance().heapGeneration();
    if (!s.registered || s.generation != gen) {
        s.registered = true;
        s.generation = gen;
        s.len = 0;
        if (s.cap < 1024) listScratchGrow(s, 1024);
        ListScratch* sp = &s;  // the lambda captures the address, valid for the thread's life
        Allocator::instance().getRootSet().addExternalRootScanner(
            [sp](RootSet::EvacuateFn evac) {
                for (size_t i = 0; i < sp->len; ++i) {
                    if (sp->kinds[i] == 0 && sp->bits[i] != 0) {
                        evac(sp->bits[i]);
                    }
                }
            }, "list-scratch");
    }
    return s;
}

/// Returns the calling thread's scratch stack without checking its registration, which `eco_scratch_mark` does at the
/// start of every accumulation. The first call on a thread registers it.
ListScratch& listScratch() {
    static thread_local ListScratch* s = &listScratchRegistered();
    return *s;
}

}  // namespace

/// Aborts in `ECO_HEAP_VALIDATE` builds, naming `where`, if a scratch entry pushed with kind `entryKind` is about to be
/// stored in a chunk chain of kind `chainKind`, which holds every element under that one kind. Does nothing in other
/// builds.
static inline void validateScratchKind([[maybe_unused]] u8 entryKind, [[maybe_unused]] u8 chainKind,
                                       [[maybe_unused]] const char* where) {
#if ECO_HEAP_VALIDATE
    if ((entryKind & 0x3) != (chainKind & 0x3)) {
        std::fprintf(stderr, "[heap-validate] G1 (HEAP_046): %s: entry of kind %u in a chunk chain of kind %u\n",
                     where, static_cast<unsigned>(entryKind & 0x3), static_cast<unsigned>(chainKind & 0x3));
        std::fflush(stderr);
        std::abort();
    }
#endif
}

/// Returns how many elements each chunk chain of a list of `n` elements should hold, or 0 when it should be built from
/// cons cells: when chunked lists are off, or `n` or what fits is below `LIST_CHUNK_MIN_ELEMS`.
///
/// It is `n`, halved until `alloc::chunkChainFits` allows it. A longer list takes several chains.
static u32 scratchChainSegment(size_t n) {
    if (!eco_g_list_chunks || n < LIST_CHUNK_MIN_ELEMS) return 0;
    u32 s = static_cast<u32>(std::min<size_t>(n, UINT32_MAX));
    while (s >= LIST_CHUNK_MIN_ELEMS && !alloc::chunkChainFits(s)) s /= 2;
    return s >= LIST_CHUNK_MIN_ELEMS ? s : 0;
}

/// Builds the scratch entries [lo, lo + cnt) of `s` into one chunk chain of kind `k` in front of `acc` and returns its
/// head: in list order the entries run from `lo + cnt - 1` down to `lo` when `reversed`, else from `lo` up. May
/// collect.
///
/// `where` names the caller in the message of `validateScratchKind`. The scanner keeps the entries current through the
/// chain's allocation, so they are read only after it. `acc` may be stale after the call, unless the caller has rooted
/// it.
static HPointer scratchChainSegmentBuild(ListScratch& s, size_t lo, u32 cnt, u8 k, HPointer acc, bool reversed,
                                         [[maybe_unused]] const char* where) {
    HPointer head = alloc::listChunkChain(cnt, k, acc);
    alloc::ListChainWriter w(head);
    for (u32 i = 0; i < cnt; ++i) {
        const size_t e = reversed ? lo + cnt - 1 - i : lo + i;
        Unboxable v;
        v.i = static_cast<i64>(s.bits[e]);
        validateScratchKind(s.kinds[e], k, where);
        w.put(v);
    }
    alloc::finishChunkChain(head, cnt);
    return head;
}

extern "C" int64_t eco_scratch_mark(void) {
    return static_cast<int64_t>(listScratchRegistered().len);
}

extern "C" void* eco_list_scratch_state(void) {
    return &listScratch();
}

extern "C" void eco_scratch_push_boxed(HPtr value) {
    ListScratch& s = listScratch();
    if (s.len == s.cap) listScratchGrow(s, 1);
    s.bits[s.len] = value.toBits();
    s.kinds[s.len] = 0;
    s.len++;
}

extern "C" void eco_scratch_push_scalar(uint64_t bits, int64_t kind) {
    ListScratch& s = listScratch();
    if (s.len == s.cap) listScratchGrow(s, 1);
    s.bits[s.len] = bits;
    s.kinds[s.len] = static_cast<u8>(kind & 0x3);
    s.len++;
}

extern "C" void eco_scratch_abandon(int64_t mark) {
    ListScratch& s = listScratch();
    size_t m = static_cast<size_t>(mark);
    if (m <= s.len) s.len = m;
}

extern "C" HPtr eco_scratch_finish_fwd(int64_t mark, HPtr rest,
                                       int64_t kind) {
    ListScratch& s = listScratch();
    size_t m = static_cast<size_t>(mark);
    size_t end = s.len;
    assert(m <= end && "eco_scratch_finish_fwd: unbalanced mark");
    size_t n = end - m;
    if (n == 0) return rest;

    HPointer acc = rest.toHPointer();
    u8 k = static_cast<u8>(kind & 0x3);

    // In list order the entries run from m up; the chains are built from the tail end, the last first.
    if (u32 seg = scratchChainSegment(n)) {
        StackRootGuard guard(&acc);
        size_t hi = end;
        while (hi - m >= LIST_CHUNK_MIN_ELEMS) {
            u32 cnt = static_cast<u32>(std::min<size_t>(seg, hi - m));
            acc = scratchChainSegmentBuild(s, hi - cnt, cnt, k, acc, /*reversed=*/false, "eco_scratch_finish_fwd");
            hi -= cnt;
        }
        for (size_t i = hi; i > m; --i) {
            Unboxable v;
            v.i = static_cast<i64>(s.bits[i - 1]);
            acc = alloc::cons(v, acc, s.kinds[i - 1]);
        }
        s.len = m;
        return HPtr::fromBits(hpBits(acc));
    }

    {
        StackRootGuard guard(&acc);
        for (size_t i = end; i > m; --i) {
            Unboxable v;
            v.i = static_cast<i64>(s.bits[i - 1]);
            acc = alloc::cons(v, acc, s.kinds[i - 1]);
        }
    }
    s.len = m;
    return HPtr::fromBits(hpBits(acc));
}

extern "C" HPtr eco_scratch_finish(int64_t mark, HPtr next, int64_t kind) {
    ListScratch& s = listScratch();
    size_t m = static_cast<size_t>(mark);
    size_t end = s.len;
    assert(m <= end && "eco_scratch_finish: unbalanced mark");
    size_t n = end - m;
    if (n == 0) return next;

    HPointer acc = next.toHPointer();
    u8 k = static_cast<u8>(kind & 0x3);

    // In list order the entries run from end - 1 down to m, so the tail end is m: the chains are built from
    // there, each in front of the one before.
    if (u32 seg = scratchChainSegment(n)) {
        StackRootGuard guard(&acc);
        size_t lo = m;
        while (end - lo >= LIST_CHUNK_MIN_ELEMS) {
            u32 cnt = static_cast<u32>(std::min<size_t>(seg, end - lo));
            acc = scratchChainSegmentBuild(s, lo, cnt, k, acc, /*reversed=*/true, "eco_scratch_finish");
            lo += cnt;
        }
        for (size_t i = lo; i < end; ++i) {
            Unboxable v;
            v.i = static_cast<i64>(s.bits[i]);
            acc = alloc::cons(v, acc, s.kinds[i]);
        }
        s.len = m;
        return HPtr::fromBits(hpBits(acc));
    }

    // Each cons may collect; the scanner keeps the entries current and `acc` is rooted, so each entry is
    // read after the previous collection.
    {
        StackRootGuard guard(&acc);
        for (size_t i = m; i < end; ++i) {
            Unboxable v;
            v.i = static_cast<i64>(s.bits[i]);
            acc = alloc::cons(v, acc, s.kinds[i]);
        }
    }
    s.len = m;
    return HPtr::fromBits(hpBits(acc));
}

//===----------------------------------------------------------------------===//
// Tuple / Record / Custom / Array unboxed-primitive field access.
//===----------------------------------------------------------------------===//

extern "C" int64_t eco_tuple2_get0_i64(HPtr tup) {
    void* obj = Allocator::resolveFast(tup.toHPointer());
    assert(obj != nullptr && "eco_tuple2_get0_i64: null resolve");
    return static_cast<Tuple2*>(obj)->a.i;
}

extern "C" int64_t eco_tuple2_get1_i64(HPtr tup) {
    void* obj = Allocator::resolveFast(tup.toHPointer());
    assert(obj != nullptr && "eco_tuple2_get1_i64: null resolve");
    return static_cast<Tuple2*>(obj)->b.i;
}

extern "C" double eco_tuple2_get0_f64(HPtr tup) {
    void* obj = Allocator::resolveFast(tup.toHPointer());
    assert(obj != nullptr && "eco_tuple2_get0_f64: null resolve");
    return static_cast<Tuple2*>(obj)->a.f;
}

extern "C" double eco_tuple2_get1_f64(HPtr tup) {
    void* obj = Allocator::resolveFast(tup.toHPointer());
    assert(obj != nullptr && "eco_tuple2_get1_f64: null resolve");
    return static_cast<Tuple2*>(obj)->b.f;
}

extern "C" uint32_t eco_tuple2_get0_char(HPtr tup) {
    void* obj = Allocator::resolveFast(tup.toHPointer());
    assert(obj != nullptr && "eco_tuple2_get0_char: null resolve");
    return static_cast<uint32_t>(static_cast<Tuple2*>(obj)->a.c);
}

extern "C" uint32_t eco_tuple2_get1_char(HPtr tup) {
    void* obj = Allocator::resolveFast(tup.toHPointer());
    assert(obj != nullptr && "eco_tuple2_get1_char: null resolve");
    return static_cast<uint32_t>(static_cast<Tuple2*>(obj)->b.c);
}

extern "C" int64_t eco_tuple3_get0_i64(HPtr tup) {
    void* obj = Allocator::resolveFast(tup.toHPointer());
    assert(obj != nullptr && "eco_tuple3_get0_i64: null resolve");
    return static_cast<Tuple3*>(obj)->a.i;
}

extern "C" int64_t eco_tuple3_get1_i64(HPtr tup) {
    void* obj = Allocator::resolveFast(tup.toHPointer());
    assert(obj != nullptr && "eco_tuple3_get1_i64: null resolve");
    return static_cast<Tuple3*>(obj)->b.i;
}

extern "C" int64_t eco_tuple3_get2_i64(HPtr tup) {
    void* obj = Allocator::resolveFast(tup.toHPointer());
    assert(obj != nullptr && "eco_tuple3_get2_i64: null resolve");
    return static_cast<Tuple3*>(obj)->c.i;
}

extern "C" double eco_tuple3_get0_f64(HPtr tup) {
    void* obj = Allocator::resolveFast(tup.toHPointer());
    assert(obj != nullptr && "eco_tuple3_get0_f64: null resolve");
    return static_cast<Tuple3*>(obj)->a.f;
}

extern "C" double eco_tuple3_get1_f64(HPtr tup) {
    void* obj = Allocator::resolveFast(tup.toHPointer());
    assert(obj != nullptr && "eco_tuple3_get1_f64: null resolve");
    return static_cast<Tuple3*>(obj)->b.f;
}

extern "C" double eco_tuple3_get2_f64(HPtr tup) {
    void* obj = Allocator::resolveFast(tup.toHPointer());
    assert(obj != nullptr && "eco_tuple3_get2_f64: null resolve");
    return static_cast<Tuple3*>(obj)->c.f;
}

extern "C" uint32_t eco_tuple3_get0_char(HPtr tup) {
    void* obj = Allocator::resolveFast(tup.toHPointer());
    assert(obj != nullptr && "eco_tuple3_get0_char: null resolve");
    return static_cast<uint32_t>(static_cast<Tuple3*>(obj)->a.c);
}

extern "C" uint32_t eco_tuple3_get1_char(HPtr tup) {
    void* obj = Allocator::resolveFast(tup.toHPointer());
    assert(obj != nullptr && "eco_tuple3_get1_char: null resolve");
    return static_cast<uint32_t>(static_cast<Tuple3*>(obj)->b.c);
}

extern "C" uint32_t eco_tuple3_get2_char(HPtr tup) {
    void* obj = Allocator::resolveFast(tup.toHPointer());
    assert(obj != nullptr && "eco_tuple3_get2_char: null resolve");
    return static_cast<uint32_t>(static_cast<Tuple3*>(obj)->c.c);
}

extern "C" int64_t eco_record_get_i64(HPtr rec, uint32_t field_index) {
    void* obj = Allocator::resolveFast(rec.toHPointer());
    assert(obj != nullptr && "eco_record_get_i64: null resolve");
    return static_cast<Record*>(obj)->values[field_index].i;
}

extern "C" double eco_record_get_f64(HPtr rec, uint32_t field_index) {
    void* obj = Allocator::resolveFast(rec.toHPointer());
    assert(obj != nullptr && "eco_record_get_f64: null resolve");
    return static_cast<Record*>(obj)->values[field_index].f;
}

extern "C" uint32_t eco_record_get_char(HPtr rec, uint32_t field_index) {
    void* obj = Allocator::resolveFast(rec.toHPointer());
    assert(obj != nullptr && "eco_record_get_char: null resolve");
    return static_cast<uint32_t>(static_cast<Record*>(obj)->values[field_index].c);
}

extern "C" int64_t eco_custom_get_i64(HPtr val, uint32_t field_index) {
    assertUntaggedHeapWord(val.bits, "eco_custom_get_i64");
    void* obj = Allocator::resolveFast(val.toHPointer());
    assert(obj != nullptr && "eco_custom_get_i64: null resolve");
    return static_cast<Custom*>(obj)->values[field_index].i;
}

extern "C" double eco_custom_get_f64(HPtr val, uint32_t field_index) {
    assertUntaggedHeapWord(val.bits, "eco_custom_get_f64");
    void* obj = Allocator::resolveFast(val.toHPointer());
    assert(obj != nullptr && "eco_custom_get_f64: null resolve");
    return static_cast<Custom*>(obj)->values[field_index].f;
}

extern "C" uint32_t eco_custom_get_char(HPtr val, uint32_t field_index) {
    assertUntaggedHeapWord(val.bits, "eco_custom_get_char");
    void* obj = Allocator::resolveFast(val.toHPointer());
    assert(obj != nullptr && "eco_custom_get_char: null resolve");
    return static_cast<uint32_t>(static_cast<Custom*>(obj)->values[field_index].c);
}

extern "C" int64_t eco_array_get_i64(HPtr arr, int64_t index) {
    void* obj = Allocator::resolveFast(arr.toHPointer());
    assert(obj != nullptr && "eco_array_get_i64: null resolve");
    return static_cast<ElmArray*>(obj)->elements[index].i;
}

extern "C" double eco_array_get_f64(HPtr arr, int64_t index) {
    void* obj = Allocator::resolveFast(arr.toHPointer());
    assert(obj != nullptr && "eco_array_get_f64: null resolve");
    return static_cast<ElmArray*>(obj)->elements[index].f;
}

extern "C" uint32_t eco_array_get_char(HPtr arr, int64_t index) {
    void* obj = Allocator::resolveFast(arr.toHPointer());
    assert(obj != nullptr && "eco_array_get_char: null resolve");
    return static_cast<uint32_t>(static_cast<ElmArray*>(obj)->elements[index].c);
}

//===----------------------------------------------------------------------===//
// Arithmetic Helpers
//===----------------------------------------------------------------------===//

extern "C" int64_t eco_int_pow(int64_t base, int64_t exp) {
    return Elm::ecoIntPow(base, exp);
}

//===----------------------------------------------------------------------===//
// HPointer Conversion
//===----------------------------------------------------------------------===//

extern "C" void* eco_resolve_hptr(HPtr hptr) {
    assertUntaggedHeapWord(hptr.bits, "eco_resolve_hptr");
    void* ptr = hpointerToPtr(hptr.toBits());
#if ECO_HEAP_VALIDATE
    assert(ptr && "eco_resolve_hptr: received an embedded constant (not a heap pointer)");
#endif
    return ptr;
}

extern "C" void* eco_follow_forward(HPtr hptr) {
    assertUntaggedHeapWord(hptr.bits, "eco_follow_forward");
    void* obj = Elm::hpToAddr(hptr.toHPointer());
    Elm::Header* hdr = static_cast<Elm::Header*>(obj);
    while (__builtin_expect(hdr->tag == Elm::Tag_Forward, 1)) {
        Elm::Forward* fwd = static_cast<Elm::Forward*>(obj);
        obj = Elm::decodeForwardPtr(fwd->header.forward_ptr, nullptr);
        hdr = static_cast<Elm::Header*>(obj);
    }
    return obj;
}

extern "C" void eco_array_check_kind([[maybe_unused]] HPtr array_hptr, [[maybe_unused]] uint32_t intended_kind) {
    HPointer hp;
    uint64_t bits = array_hptr.toBits();
    std::memcpy(&hp, &bits, sizeof(hp));
    if (hp.ptr_ind != 0) return;
    [[maybe_unused]] ElmArray* arr = static_cast<ElmArray*>(Allocator::resolveFast(hp));
    assert((arr->length == 0 || (arr->header.unboxed & 0x3) == (intended_kind & 0x3)) &&
           "eco.span.cursor: the array is not of the cursor's element kind (HEAP_046)");
    alloc::validateArrayKind(arr, "eco_array_check_kind");
}

extern "C" HPtr eco_array_builder_alloc(int64_t capacity, uint32_t kind) {
    assert(capacity >= 0 && capacity <= static_cast<int64_t>(UINT32_MAX) &&
           "eco_array_builder_alloc: capacity out of range");
    HPointer hp = alloc::allocArrayBuilder(static_cast<size_t>(capacity));
    if (capacity > 0) {
        auto* arr = static_cast<ElmArray*>(Allocator::resolveFast(hp));
        arr->header.unboxed = kind & 0x3;
    }
    return HPtr::fromHPointer(hp);
}

extern "C" void eco_array_builder_finish(HPtr array_hptr, int64_t length) {
    auto* arr = static_cast<ElmArray*>(hpointerToPtr(array_hptr.toBits()));
    assert(length >= 0 && static_cast<uint64_t>(length) <= arr->header.size &&
           "eco_array_builder_finish: length exceeds the capacity");
    arr->length = static_cast<u32>(length);
    alloc::clear_builder(&arr->header);
    alloc::validateArrayKind(arr, "eco_array_builder_finish");
}

extern "C" void eco_array_fill(HPtr array_hptr, int64_t pos, int64_t count, int64_t word) {
    auto* arr = static_cast<ElmArray*>(hpointerToPtr(array_hptr.toBits()));
    assert(pos >= 0 && count >= 0 && static_cast<uint64_t>(pos + count) <= arr->header.size &&
           "eco_array_fill: the fill runs past the capacity");
    for (int64_t i = 0; i < count; i++)
        arr->elements[pos + i].i = word;
    // The length of a boxed builder becomes the end of this fill, so that a collection traces the elements just
    // written.
    if ((arr->header.unboxed & 0x3) == 0 && count > 0)
        arr->length = static_cast<u32>(pos + count);
}

extern "C" HPtr eco_clone_array(HPtr array_hptr) {
    uint64_t array_bits = array_hptr.toBits();

    auto& rs = Allocator::instance().getRootSet();
    size_t saved = rs.stackRangePoint();
    rs.pushStackRootRange(reinterpret_cast<HPointer*>(&array_bits), 1, 1);

    void* srcPtr = hpointerToPtr(array_bits);
    ElmArray* src = static_cast<ElmArray*>(srcPtr);
    alloc::validateArrayKind(src, "eco_clone_array");
    uint32_t len = src->length;

    HPointer resultHp = alloc::allocArray(len);
    // The allocation may have moved the source; the root updated array_bits.
    srcPtr = hpointerToPtr(array_bits);
    src = static_cast<ElmArray*>(srcPtr);

    rs.restoreStackRangePoint(saved);

    void* dstPtr = Allocator::resolveFast(resultHp);
    ElmArray* dst = static_cast<ElmArray*>(dstPtr);

    dst->header.unboxed = src->header.unboxed;
    dst->length = len;
    for (uint32_t i = 0; i < len; i++) {
        dst->elements[i] = src->elements[i];
    }

#if ECO_HEAP_VALIDATE
    // Only a boxed array's elements are checked: a raw Int can look like a nursery address.
    if ((dst->header.unboxed & 0x3) == 0) {
        for (uint32_t i = 0; i < len; i++)
            alloc::validateNurseryHPtr(dst->elements[i].p);
    }
#endif

    return HPtr::fromHPointer(resultHp);
}
