#include "StackUnwind.hpp"

#include <cstdio>
#include <cstdlib>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#define UNW_LOCAL_ONLY
#include <libunwind.h>
#include <pthread.h>
#endif

#if ECO_FP_WALK
// The private libunwind copy's four entry points (cmake/EcoPrivateUnwind.cmake). Weak: they resolve to
// null in every executable that does not link the copy (native executables, shared objects, the
// Stage D archives), and to the copy in the JIT hosts, which link its object directly. A weak
// reference never pulls an archive member, so the copy is never picked up by accident.
extern "C" {
__attribute__((weak)) int ecopu_init_local(unw_cursor_t*, unw_context_t*);
__attribute__((weak)) int ecopu_step(unw_cursor_t*);
__attribute__((weak)) int ecopu_get_reg(unw_cursor_t*, unw_regnum_t, unw_word_t*);
__attribute__((weak)) int ecopu_set_reg(unw_cursor_t*, unw_regnum_t, unw_word_t);
}
#endif

namespace Elm {
namespace StackUnwind {

// ============================================================================
// JitCode (HEAP_101)
// ============================================================================

namespace JitCode {
namespace {

struct Range {
    uintptr_t lo;
    uintptr_t hi;
    uint64_t id;
    Kind kind;
};

// [lo, hi) spanning every range of one kind; empty (0, 0) when there is none. A pc outside a kind's
// bound costs two compares, so a host frame outside the slab and outside the resolver costs six.
struct Bound {
    uintptr_t lo = 0;
    uintptr_t hi = 0;
};

constexpr size_t kKinds = 4;
Bound g_bounds[kKinds];
uint64_t g_lastId = 0;

// Never destroyed: a walk may run after static destructors started (the exit collection).
std::vector<Range>& ranges() {
    static std::vector<Range>* const r = new std::vector<Range>();
    return *r;
}

[[noreturn]] void fatal(const char* what, uintptr_t a, uintptr_t b) {
    std::fprintf(stderr, "[gc] FATAL: JitCode %s (%#lx, %#lx) (HEAP_101)\n", what,
                 static_cast<unsigned long>(a), static_cast<unsigned long>(b));
    std::fflush(stderr);
    std::abort();
}

void recomputeBounds() {
    for (Bound& b : g_bounds) b = Bound{};
    for (const Range& r : ranges()) {
        Bound& b = g_bounds[static_cast<size_t>(r.kind)];
        if (b.lo == b.hi) {
            b.lo = r.lo;
            b.hi = r.hi;
        } else {
            if (r.lo < b.lo) b.lo = r.lo;
            if (r.hi > b.hi) b.hi = r.hi;
        }
    }
}

bool inKind(uintptr_t pc, Kind kind) {
    const Bound& b = g_bounds[static_cast<size_t>(kind)];
    if (pc < b.lo || pc >= b.hi) return false;
    for (const Range& r : ranges())
        if (r.kind == kind && pc >= r.lo && pc < r.hi) return true;
    return false;
}

}  // namespace

uint64_t add(uintptr_t lo, uintptr_t hi, Kind kind) {
    if (lo >= hi) fatal("add of an empty range", lo, hi);
    if (kind == Kind::None) fatal("add of a range of kind None", lo, hi);
    const uint64_t id = ++g_lastId;
    ranges().push_back(Range{lo, hi, id, kind});
    recomputeBounds();
    return id;
}

void remove(uint64_t id) {
    std::vector<Range>& rs = ranges();
    for (size_t i = 0; i < rs.size(); ++i) {
        if (rs[i].id == id) {
            rs.erase(rs.begin() + static_cast<std::ptrdiff_t>(i));
            recomputeBounds();
            return;
        }
    }
    fatal("remove of an unknown id", static_cast<uintptr_t>(id), 0);
}

bool contains(uintptr_t pc) { return inKind(pc, Kind::Code); }

Kind kindAt(uintptr_t pc) {
    if (inKind(pc, Kind::Resolver)) return Kind::Resolver;
    if (inKind(pc, Kind::Stubs)) return Kind::Stubs;
    if (inKind(pc, Kind::Code)) return Kind::Code;
    return Kind::None;
}

bool any() {
    const Bound& b = g_bounds[static_cast<size_t>(Kind::Code)];
    return b.lo != b.hi;
}

}  // namespace JitCode

// ============================================================================
// Stack bounds
// ============================================================================

bool currentThreadStackBounds(StackBounds& out) {
#if defined(_WIN32)
    ULONG_PTR lo = 0, hi = 0;
    GetCurrentThreadStackLimits(&lo, &hi);
    if (lo >= hi) return false;
    out.lo = static_cast<uintptr_t>(lo);
    out.hi = static_cast<uintptr_t>(hi);
    return true;
#elif defined(__APPLE__)
    const uintptr_t hi = reinterpret_cast<uintptr_t>(pthread_get_stackaddr_np(pthread_self()));
    const size_t size = pthread_get_stacksize_np(pthread_self());
    if (hi == 0 || size == 0 || size > hi) return false;
    out.lo = hi - size;
    out.hi = hi;
    return true;
#else
    pthread_attr_t attr;
    if (pthread_getattr_np(pthread_self(), &attr) != 0) return false;
    void* addr = nullptr;
    size_t size = 0;
    const int rc = pthread_attr_getstack(&attr, &addr, &size);
    pthread_attr_destroy(&attr);
    if (rc != 0 || addr == nullptr || size == 0) return false;
    out.lo = reinterpret_cast<uintptr_t>(addr);
    out.hi = out.lo + size;
    return true;
#endif
}

#if defined(_WIN32)

// Win64 implementation. A cursor holds its own copy of the `CONTEXT`, which `RtlVirtualUnwind` rewrites
// in place to the caller's registers at each step.

// Returns the field of `c` that holds the register with AMD64 DWARF number `r`, or null for a number
// outside 0..16. The pointer is into `c`.
static const DWORD64* dwarfRegInContext(const CONTEXT* c, uint16_t r) {
    switch (r) {
    case 0:  return &c->Rax;
    case 1:  return &c->Rdx;
    case 2:  return &c->Rcx;
    case 3:  return &c->Rbx;
    case 4:  return &c->Rsi;
    case 5:  return &c->Rdi;
    case 6:  return &c->Rbp;
    case 7:  return &c->Rsp;
    case 8:  return &c->R8;
    case 9:  return &c->R9;
    case 10: return &c->R10;
    case 11: return &c->R11;
    case 12: return &c->R12;
    case 13: return &c->R13;
    case 14: return &c->R14;
    case 15: return &c->R15;
    case 16: return &c->Rip;
    default: return nullptr;
    }
}

static_assert(sizeof(CONTEXT) <= Context::kStorageSize && alignof(CONTEXT) <= 16,
              "Context's storage holds a CONTEXT");

/**
 * The registers of the current frame, a copy taken from the `Context` and then unwound.
 */
struct Cursor::Impl { CONTEXT ctx; };

// Windows has no Fast mode (M31 U2): `walk` is ignored.
Cursor::Cursor(Context& ctx, Walk) : impl_(std::make_unique<Impl>()) {
    impl_->ctx = *static_cast<const CONTEXT*>(ctx.storage());
}
Cursor::~Cursor() = default;

bool Cursor::fastMode() const { return false; }

FpStep Cursor::stepFramePointer(const StackBounds&) { return FpStep::Corrupt; }

HostStep Cursor::stepHost() {
    DWORD64 imageBase = 0;
    PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry(impl_->ctx.Rip, &imageBase, nullptr);
    if (!rf) {
#if ECO_GC_DEBUG
        fprintf(stderr, "[ECO_GC_DEBUG] RtlLookupFunctionEntry NULL at Rip=0x%llx\n",
                (unsigned long long)impl_->ctx.Rip);
#endif
        return HostStep::NoInfo;
    }
    PVOID handlerData = nullptr;
    DWORD64 estFrame = 0;
    RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, impl_->ctx.Rip, rf,
                     &impl_->ctx, &handlerData, &estFrame, nullptr);
    return impl_->ctx.Rip != 0 ? HostStep::Moved : HostStep::Outermost;
}

uintptr_t Cursor::ip() const {
    return static_cast<uintptr_t>(impl_->ctx.Rip);
}

uintptr_t Cursor::sp() const {
    return static_cast<uintptr_t>(impl_->ctx.Rsp);
}

uintptr_t Cursor::fp() const {
    return static_cast<uintptr_t>(impl_->ctx.Rbp);
}

const Cursor::Counters& Cursor::counters() const {
    static const Counters zero;
    return zero;
}

bool privateUnwinderLinked() { return false; }

bool Cursor::getRegister(uint16_t dwarfRegNum, uintptr_t& outValue) const {
    const DWORD64* p = dwarfRegInContext(&impl_->ctx, dwarfRegNum);
    if (!p) {
#if ECO_GC_DEBUG
        fprintf(stderr, "[ECO_GC_DEBUG] unknown DWARF reg %u\n", dwarfRegNum);
#endif
        return false;
    }
    outValue = static_cast<uintptr_t>(*p);
    return true;
}

#else  // POSIX libunwind backend

// Returns the libunwind register number for DWARF register `dwarfRegNum`. The mapping is the identity
// on every architecture. On x86-64, DWARF 0..15 coincide with `UNW_X86_64_RAX`..`UNW_X86_64_R15`.
static int mapDwarfToUnwindReg(uint16_t dwarfRegNum) {
    return static_cast<int>(dwarfRegNum);
}

static_assert(sizeof(unw_context_t) <= Context::kStorageSize && alignof(unw_context_t) <= 16,
              "Context's storage holds an unw_context_t");

#if defined(__aarch64__)
constexpr int kUnwFp = UNW_AARCH64_FP;
#else
constexpr int kUnwFp = UNW_X86_64_RBP;
#endif

#if ECO_FP_WALK
// One libunwind's four entry points: the public copy, or the private one.
struct UnwApi {
    int (*init)(unw_cursor_t*, unw_context_t*);
    int (*step)(unw_cursor_t*);
    int (*get)(unw_cursor_t*, unw_regnum_t, unw_word_t*);
    int (*set)(unw_cursor_t*, unw_regnum_t, unw_word_t);
};

const UnwApi kPublicApi = {&unw_init_local, &unw_step, &unw_get_reg, &unw_set_reg};

// The private copy's entry points, when it is linked; else null.
static const UnwApi* privateApi() {
    static const UnwApi api = {ecopu_init_local, ecopu_step, ecopu_get_reg, ecopu_set_reg};
    static const bool linked =
        ecopu_init_local != nullptr && ecopu_step != nullptr && ecopu_get_reg != nullptr && ecopu_set_reg != nullptr;
    return linked ? &api : nullptr;
}
#endif

bool privateUnwinderLinked() {
#if ECO_FP_WALK
    return privateApi() != nullptr;
#else
    return false;
#endif
}

/**
 * The libunwind cursor, initialised from the `Context`'s `unw_context_t`.
 *
 * In Fast mode the cursor is the host-frame cursor (of the private copy when it is linked) and the
 * current frame's ip, sp and fp are kept here: after a frame-record step the host cursor is stale
 * (`hostValid` false) until `reseed` builds a fresh one at the next host frame.
 */
struct Cursor::Impl {
    unw_cursor_t cursor;
    Counters counters;
#if ECO_FP_WALK
    bool fast = false;
    unw_context_t* base = nullptr;   // the start context, live for the cursor's lifetime
    const UnwApi* api = nullptr;
    uintptr_t ip = 0;
    uintptr_t sp = 0;
    uintptr_t fp = 0;
    bool hostValid = true;

    // Copies ip, sp and fp from the host cursor.
    void read() {
        unw_word_t v = 0;
        ip = api->get(&cursor, UNW_REG_IP, &v) == 0 ? static_cast<uintptr_t>(v) : 0;
        sp = api->get(&cursor, UNW_REG_SP, &v) == 0 ? static_cast<uintptr_t>(v) : 0;
        fp = api->get(&cursor, kUnwFp, &v) == 0 ? static_cast<uintptr_t>(v) : 0;
    }

    // A fresh host cursor at the current frame. IP is set to the return address minus one: setting
    // IP looks the pc up without backing up, and the call instruction's row is at ra - 1, so the
    // lookup lands in the right function also when the call is the last instruction of its function
    // (the step reads the caller's IP from the stack, not this one). IP before SP: setting IP adds the
    // old frame's args_size to SP, which the SP set then overwrites.
    void reseed() {
        api->init(&cursor, base);
        api->set(&cursor, UNW_REG_IP, static_cast<unw_word_t>(ip - 1));
        api->set(&cursor, UNW_REG_SP, static_cast<unw_word_t>(sp));
        api->set(&cursor, kUnwFp, static_cast<unw_word_t>(fp));
        hostValid = true;
        ++counters.reseeds;
    }

    // One step of the public libunwind, which holds the JIT's FDEs, over a JIT frame without a record.
    // Every attempt is counted, failed ones included (M27).
    HostStep publicStep() {
        unw_cursor_t pub;
        unw_init_local(&pub, base);
        unw_set_reg(&pub, UNW_REG_IP, static_cast<unw_word_t>(ip - 1));
        unw_set_reg(&pub, UNW_REG_SP, static_cast<unw_word_t>(sp));
        unw_set_reg(&pub, kUnwFp, static_cast<unw_word_t>(fp));
        ++counters.publicLookups;
        if (unw_step(&pub) <= 0) {
            ++counters.publicFailures;
            return HostStep::NoInfo;
        }
        unw_word_t v = 0;
        ip = unw_get_reg(&pub, UNW_REG_IP, &v) == 0 ? static_cast<uintptr_t>(v) : 0;
        sp = unw_get_reg(&pub, UNW_REG_SP, &v) == 0 ? static_cast<uintptr_t>(v) : 0;
        fp = unw_get_reg(&pub, kUnwFp, &v) == 0 ? static_cast<uintptr_t>(v) : 0;
        hostValid = false;
        return ip == 0 ? HostStep::Outermost : HostStep::Moved;
    }
#endif
};

Cursor::Cursor(Context& ctx, Walk walk) : impl_(std::make_unique<Impl>()) {
    unw_context_t* base = static_cast<unw_context_t*>(ctx.storage());
#if ECO_FP_WALK
    if (walk == Walk::Fast) {
        Impl& s = *impl_;
        s.fast = true;
        s.base = base;
        const UnwApi* priv = privateApi();
        s.api = priv != nullptr ? priv : &kPublicApi;
        s.api->init(&s.cursor, base);
        s.read();
        return;
    }
#else
    (void)walk;
#endif
    unw_init_local(&impl_->cursor, base);
}

Cursor::~Cursor() = default;

bool Cursor::fastMode() const {
#if ECO_FP_WALK
    return impl_->fast;
#else
    return false;
#endif
}

FpStep Cursor::stepFramePointer(const StackBounds& b) {
#if ECO_FP_WALK
    Impl& s = *impl_;
    if (!s.fast || !frameRecordPlausible(s.fp, s.sp, b)) return FpStep::Corrupt;
    const uintptr_t* rec = reinterpret_cast<const uintptr_t*>(s.fp);
    const uintptr_t ra = rec[1];
    if (ra == 0) return FpStep::Corrupt;   // a compiled frame always has a caller
    s.sp = s.fp + 16;
    s.fp = rec[0];
    s.ip = ra;
    s.hostValid = false;
    ++s.counters.fpSteps;
    return FpStep::Moved;
#else
    (void)b;
    return FpStep::Corrupt;
#endif
}

HostStep Cursor::stepHost() {
#if ECO_FP_WALK
    if (impl_->fast) {
        Impl& s = *impl_;
        if (!s.hostValid) {
            if (JitCode::contains(s.ip)) return s.publicStep();   // a JIT frame with no record
            s.reseed();
        }
        const uintptr_t oldSp = s.sp;
        const int rc = s.api->step(&s.cursor);
        if (rc < 0) return HostStep::NoInfo;
        s.read();
        if (rc > 0) return HostStep::Moved;
        if (s.ip == 0) return HostStep::Outermost;
        // The private copy has no unwind data of JIT code: arriving in it, the step moved the
        // registers and then found no information for the new pc. Arrival is decided by address.
        if (s.sp != oldSp && JitCode::contains(s.ip)) {
            s.hostValid = false;
            return HostStep::Moved;
        }
        return HostStep::NoInfo;
    }
#endif
    int rc = unw_step(&impl_->cursor);
    if (rc < 0) {
#if ECO_GC_DEBUG
        fprintf(stderr, "[ECO_GC_DEBUG] unw_step failed: %d\n", rc);
#endif
        return HostStep::NoInfo;
    }
    if (rc > 0) return HostStep::Moved;
    return ip() == 0 ? HostStep::Outermost : HostStep::NoInfo;
}

uintptr_t Cursor::ip() const {
#if ECO_FP_WALK
    if (impl_->fast) return impl_->ip;
#endif
    unw_word_t val;
    int rc = unw_get_reg(&impl_->cursor, UNW_REG_IP, &val);
    if (rc != 0) {
#if ECO_GC_DEBUG
        fprintf(stderr, "[ECO_GC_DEBUG] unw_get_reg(IP) failed: %d\n", rc);
#endif
        return 0;
    }
    return static_cast<uintptr_t>(val);
}

uintptr_t Cursor::sp() const {
#if ECO_FP_WALK
    if (impl_->fast) return impl_->sp;
#endif
    unw_word_t val;
    return unw_get_reg(&impl_->cursor, UNW_REG_SP, &val) == 0 ? static_cast<uintptr_t>(val) : 0;
}

uintptr_t Cursor::fp() const {
#if ECO_FP_WALK
    if (impl_->fast) return impl_->fp;
#endif
    unw_word_t val;
    return unw_get_reg(&impl_->cursor, kUnwFp, &val) == 0 ? static_cast<uintptr_t>(val) : 0;
}

const Cursor::Counters& Cursor::counters() const { return impl_->counters; }

bool Cursor::getRegister(uint16_t dwarfRegNum, uintptr_t& outValue) const {
#if ECO_FP_WALK
    if (impl_->fast) {
        if (dwarfRegNum == kDwarfSp) {
            outValue = impl_->sp;
            return true;
        }
        if (dwarfRegNum == kDwarfFp) {
            outValue = impl_->fp;
            return true;
        }
        return false;
    }
#endif
    int unwReg = mapDwarfToUnwindReg(dwarfRegNum);
    unw_word_t val;
    int rc = unw_get_reg(&impl_->cursor, unwReg, &val);
    if (rc != 0) {
#if ECO_GC_DEBUG
        fprintf(stderr, "[ECO_GC_DEBUG] unw_get_reg(dwarf=%u, unw=%d) failed: %d\n",
                dwarfRegNum, unwReg, rc);
#endif
        return false;
    }
    outValue = static_cast<uintptr_t>(val);
    return true;
}

#endif  // _WIN32 vs POSIX

} // namespace StackUnwind
} // namespace Elm
