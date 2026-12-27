// The first call of a function that the lazy JIT has not compiled takes a path of hand-written machine code: the
// function's stub jumps through its slot to its lazy entry, that jumps to the resolver, and the resolver has the body
// made and enters it (`EcoStubBlock.h` and `EcoJitResolver.h` explain these). A fault there can lose an argument, or
// leave a frame that a stack walk cannot step through, without a sign of where it went wrong.
// These tests check the path directly, at the level of registers, bytes and stack frames, without MLIR and without the
// lazy engine.
//
// The main fixture has three functions, `f`, `g` and `h`, each in a unit of its own, a unit being what the JIT
// compiles and links together. They are LLVM IR text. `f` calls `g` with 8 integers and 10 doubles, which on x86-64
// is two of each more than the argument registers hold. `TestTarget` stands in for the lazy engine: it asks a real
// `UnitScheduler` for the unit, and the scheduler's publish callback compiles the IR, links it with a real `EcoJIT`
// and points the slot at the body. The other tests write stub blocks, or their bytes, without an `EcoJIT`.
//
// What the tests establish:
//
// - `testLazyCallThroughResolver`: a call of `g` from `f` through the resolver returns the exact result, a second one
//   does not enter the resolve target, and a stack walk from inside `resolve` goes through the resolver to `f`.
// - `testStubUnwindBytesParse`: the unwind data of an x86-64 block decode to the expected rules, its stubs refer to
//   their slots, and its lazy entries load the right index.
// - `testResolverKeepsRaxR10`: `rax` and `r10` reach the body as the caller set them.
// - `testArm64BytesParse`: the arm64 code and unwind data decode to the expected instructions and rules.
// - `testRedirectNeedsPublishedSlot`: `StubBlock::redirect` changes a published slot and no other, and aborts in three
//   cases where it must not store.
//
// Not all of them check something everywhere. The first and the last are not registered on Windows. The second and the
// third have empty bodies, and so pass, unless the build is for x86-64 (and ELF, for the third).
//
// Among what is not tested: the upper halves of vector registers wider than 128 bits, a stub block that does not
// start at function 0 on x86-64, more than one group of arm64 lazy entries, and `failFromInitialiser`.
// `testArm64BytesParse` runs none of the code that it decodes.

#include "JitTests.hpp"
#include "JitTestSupport.hpp"

#include "../ForkedChild.hpp"
#include "../../runtime/src/allocator/StackMap.hpp"
#include "../../runtime/src/allocator/StackUnwind.hpp"
#include "../../runtime/src/allocator/StackUnwindCapture.hpp"
#include "../../runtime/src/jit/EcoJIT.h"
#include "../../runtime/src/jit/EcoJitResolver.h"
#include "../../runtime/src/jit/EcoStubBlock.h"
#include "../../runtime/src/jit/EcoUnitScheduler.h"

#include "llvm/BinaryFormat/Dwarf.h"
#include "llvm/DebugInfo/DWARF/DWARFDataExtractor.h"
#include "llvm/DebugInfo/DWARF/DWARFDebugFrame.h"
#include "llvm/TargetParser/Triple.h"

#include <atomic>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <vector>
#include <mutex>
#include <string>

namespace {

using JitTestSupport::compileIR;
using JitTestSupport::objectBuffer;

/// The LLVM IR of unit 0. `f(x)` returns what `g` returns for the integers x, 2, 3, ..., 8 and the doubles 1.5, 2.5,
/// ..., 10.5. It calls `g` by its public name, which is the address of the stub.
const char *kUnitF = R"ir(
declare hidden i64 @g(i64, i64, i64, i64, i64, i64, i64, i64, double, double, double, double,
                      double, double, double, double, double, double)
define i64 @__eco_body.f(i64 %x) {
  %r = call i64 @g(i64 %x, i64 2, i64 3, i64 4, i64 5, i64 6, i64 7, i64 8, double 1.5,
                   double 2.5, double 3.5, double 4.5, double 5.5, double 6.5, double 7.5,
                   double 8.5, double 9.5, double 10.5)
  ret i64 %r
}
)ir";

/// Returns the LLVM IR of unit 1. Its `g(a1..a8, d1..d10)` returns 1000 times the sum of `a_i * 7^i`, plus the sum of
/// `d_j * 4j` cut off to a whole number. Each argument has a weight of its own, so in the calls `f(1)` and `f(2)` the
/// result changes if two unequal integers, or two unequal doubles, change places.
std::string unitG() {
    std::string ir = "define i64 @__eco_body.g(";
    for (int i = 1; i <= 8; ++i) ir += "i64 %a" + std::to_string(i) + ", ";
    for (int j = 1; j <= 10; ++j) ir += std::string("double %d") + std::to_string(j) + (j < 10 ? ", " : "");
    ir += ") {\n  %s0 = add i64 0, 0\n";
    long long m = 1;
    for (int i = 1; i <= 8; ++i) {
        m *= 7;
        ir += "  %m" + std::to_string(i) + " = mul i64 %a" + std::to_string(i) + ", " + std::to_string(m) + "\n";
        ir += "  %s" + std::to_string(i) + " = add i64 %s" + std::to_string(i - 1) + ", %m" + std::to_string(i) + "\n";
    }
    ir += "  %t0 = fadd double 0.0, 0.0\n";
    for (int j = 1; j <= 10; ++j) {
        ir += "  %w" + std::to_string(j) + " = fmul double %d" + std::to_string(j) + ", " + std::to_string(4 * j) + ".0\n";
        ir += "  %t" + std::to_string(j) + " = fadd double %t" + std::to_string(j - 1) + ", %w" + std::to_string(j) + "\n";
    }
    ir += "  %ti = fptosi double %t10 to i64\n  %k = mul i64 %s8, 1000\n  %r = add i64 %k, %ti\n  ret i64 %r\n}\n";
    return ir;
}

/// Returns the result that `f(x)` must have, computed in C++. The doubles that `f` passes make every term of the sum a
/// whole number, so nothing is rounded.
int64_t expectedG(int64_t x) {
    int64_t a[8] = {x, 2, 3, 4, 5, 6, 7, 8};
    int64_t s = 0, m = 1;
    for (int i = 0; i < 8; ++i) {
        m *= 7;
        s += a[i] * m;
    }
    double t = 0;
    for (int j = 1; j <= 10; ++j) t += (j + 0.5) * (4.0 * j);
    return s * 1000 + (int64_t)t;
}

/// The LLVM IR of unit 2. `h(x)` returns `3 * x`.
const char *kUnitH = R"ir(
define i64 @__eco_body.h(i64 %x) {
  %r = mul i64 %x, 3
  ret i64 %r
}
)ir";

/// A resolve target that stands in for the lazy engine, for functions whose index is also the number of their unit.
///
/// `resolve` walks the stack of the calling thread, then has the scheduler make the unit and waits for it. `stubs` and
/// `scheduler` must be set before the first call.
struct TestTarget : eco::jit::ResolveTarget {
    eco::jit::StubBlock *stubs = nullptr;           ///< Not owned. Must outlive every call of `resolve`.
    eco::jit::UnitScheduler *scheduler = nullptr;   ///< Not owned. Must outlive every call of `resolve`.
    std::atomic<int> resolves{0};                   ///< The number of calls of `resolve`.
    /// The start and the end of the addresses in which the walk expects the caller of the lazy function. `checkWalk`
    /// says which of the two ends count.
    std::pair<uint64_t, uint64_t> callerRange{0, 0};
    /// What the last walk found wrong, or empty if it found nothing wrong.
    std::string walkError = "the walk did not run";
    bool recordWalkFrame = false;                   ///< Not used.

    void *resolve(uint32_t i) override {
        ++resolves;
        checkWalk();
        scheduler->demand(i, i);
        eco::jit::serializeInstructionStream();
        return reinterpret_cast<void *>(stubs->slotValue(i));
    }
    [[noreturn]] void failFromInitialiser(uint32_t) override { std::abort(); }

    /// Walks the stack from here twice, with an unwinder cursor and with a Fast one, and sets `walkError` to what is
    /// wrong, or to an empty string. A Fast cursor is the one that a collection uses in a process with JIT code
    /// (HEAP_101). It steps the resolver's frame with the private libunwind where one is linked, and it can leave
    /// that frame for `f`'s only if `f`'s code is registered with `JitCode`.
    ///
    /// Within 16 steps each walk must reach the resolver and then a frame outside it, whose instruction pointer must
    /// be above the start of `callerRange` and not past its end. On x86-64, `rbp` at the resolver's frame must also
    /// point at a frame record: the word at `rbp + 8` must be in `callerRange`, where the start counts and the end does
    /// not.
    void checkWalk() {
        Elm::StackUnwind::Context ctx(Elm::StackUnwind::NoCapture{});
        Elm::StackUnwind::captureHere(ctx);
        walkError = walkFrom(ctx, Elm::StackUnwind::Cursor::Walk::Unwinder);
        if (!walkError.empty()) return;
        const std::string fast = walkFrom(ctx, Elm::StackUnwind::Cursor::Walk::Fast);
        if (!fast.empty()) walkError = "Fast cursor: " + fast;
    }

    /// Makes one walk for `checkWalk` from `ctx` with a cursor of kind `kind`, and returns what is wrong, or an empty
    /// string.
    std::string walkFrom(Elm::StackUnwind::Context &ctx, Elm::StackUnwind::Cursor::Walk kind) {
        Elm::StackUnwind::Cursor c(ctx, kind);
        const uint64_t rlo = reinterpret_cast<uint64_t>(&__eco_jit_resolver);
        const uint64_t rhi = reinterpret_cast<uint64_t>(&__eco_jit_resolver_end);
        bool sawResolver = false;
        for (int k = 0; k < 16 && c.step(); ++k) {
            uint64_t ip = c.ip();
            if (ip >= rlo && ip < rhi) {
                sawResolver = true;
#if defined(__x86_64__)
                uintptr_t rbp = 0;
                if (!c.getRegister(6, rbp))   // 6 is the DWARF number of rbp
                    return "no rbp at the resolver frame";
                uint64_t ret = *reinterpret_cast<uint64_t *>(rbp + 8);
                if (ret < callerRange.first || ret >= callerRange.second)
                    return "[rbp+8] at the resolver frame is not a return address into f";
#endif
                continue;
            }
            if (sawResolver)
                return (ip > callerRange.first && ip <= callerRange.second)
                           ? ""
                           : "the frame after the resolver is not f's body";
        }
        return sawResolver ? "the walk ended after the resolver" : "the walk never met the resolver";
    }
};

/// Tells the stack walker where the JIT code of a test is, as `LazyEngine::start` does for a program: the code slab is
/// `Kind::Code`, the code part of the stub block is `Kind::Stubs`, and on x86-64 ELF the resolver is `Kind::Resolver`.
/// The destructor removes the ranges.
///
/// `StackUnwind::JitCode` requires a range to be there before its code can run. Without the slab's range a Fast cursor
/// cannot leave the resolver's frame for the frame of the JIT function that made the lazy call, and check mode
/// (`ECO_GC_WALK_CHECK=1`, or an `ECO_HEAP_VALIDATE` build) aborts in `eco_jit_resolve` on a thread that has a heap.
///
/// Make it before any of the code runs, and let it be destroyed before the slab is freed and after every thread that
/// could run the code or walk a stack has stopped.
struct JitCodeRanges {
    std::vector<uint64_t> ids;   ///< What `JitCode::add` returned for each range.

    JitCodeRanges(std::pair<uint64_t, uint64_t> slab, std::pair<uint64_t, uint64_t> stubCode) {
        namespace JitCode = Elm::StackUnwind::JitCode;
        ids.push_back(JitCode::add(slab.first, slab.second, JitCode::Kind::Code));
        ids.push_back(JitCode::add(stubCode.first, stubCode.second, JitCode::Kind::Stubs));
#if defined(__x86_64__) && defined(__ELF__)
        ids.push_back(JitCode::add(reinterpret_cast<uintptr_t>(&__eco_jit_resolver),
                                   reinterpret_cast<uintptr_t>(&__eco_jit_resolver_end), JitCode::Kind::Resolver));
#endif
    }
    ~JitCodeRanges() {
        for (uint64_t id : ids) Elm::StackUnwind::JitCode::remove(id);
    }
    JitCodeRanges(const JitCodeRanges &) = delete;
    JitCodeRanges &operator=(const JitCodeRanges &) = delete;
};

// Only x86-64 ELF and arm64 Mach-O have a resolver. On any other target `__eco_jit_resolver` is a stand-in that ends
// the process with status 125, but only Windows is excluded here.
#if !defined(_WIN32)
/// Checks first calls through the resolver, in the test process.
///
/// The unit of `f` is linked beforehand. `f(1)` then calls `g`, whose slot still holds its lazy entry: the result must
/// be exact, `resolve` must have run once, the walk inside it must have found nothing wrong, and the slot must have
/// changed. `f(2)` must be exact without another call of `resolve`. Last, `h`, called from C++ through its stub, must
/// return the right result after one more call of `resolve`, and its unit must be published. The walk during that call
/// is not checked.
///
/// The stub block's description must have the expected name and three slot symbols.
void testLazyCallThroughResolver() {
    JitTestSupport::initNativeTarget();
    Elm::StackMap map;
    eco::EcoJITOptions o;
    o.codeSlabBytes = 64u << 20;
    o.stackMap = &map;
    auto jitOr = eco::EcoJIT::create(o);
    if (!jitOr) TEST_FAIL("EcoJIT::create: " + llvm::toString(jitOr.takeError()));
    std::unique_ptr<eco::EcoJIT> jit = std::move(*jitOr);

    std::vector<eco::IndexedFunction> fns(3);
    fns[0].name = "f";
    fns[1].name = "g";
    fns[2].name = "h";
    for (uint32_t i = 0; i < 3; ++i) fns[i].unit = i;
    auto stubsOr = eco::jit::StubBlock::create(jit->codeSlab(), fns, 0, 3,
                                              reinterpret_cast<const void *>(&__eco_jit_resolver));
    if (!stubsOr) TEST_FAIL("StubBlock::create: " + llvm::toString(stubsOr.takeError()));
    std::unique_ptr<eco::jit::StubBlock> stubs = std::move(*stubsOr);
    // No code of the fixture can run yet. Declared after `jit` and `stubs`, and before the scheduler, so that the ranges
    // go after the scheduler's threads have stopped and before the slab is freed.
    JitCodeRanges ranges(jit->codeSlabRange(), stubs->codeRange());
    std::vector<std::pair<std::string, uint64_t>> stubSyms, slotSyms;
    for (uint32_t i = 0; i < 3; ++i) {
        stubSyms.push_back({fns[i].name, stubs->stubAddress(i)});
        slotSyms.push_back({"__eco_slot." + fns[i].name, stubs->slotAddress(i)});
    }
    if (auto err = jit->defineAbsolute(stubSyms, true)) TEST_FAIL(llvm::toString(std::move(err)));
    if (auto err = jit->defineAbsolute(slotSyms, false)) TEST_FAIL(llvm::toString(std::move(err)));

    eco::jit::JitObject stubObject = stubs->describe(fns);
    TEST_ASSERT(stubObject.name == "<eco stub object>");
    int slotsListed = 0;
    for (const auto &s : stubObject.symbols) slotsListed += s.name.rfind("__eco_slot.", 0) == 0;
    TEST_ASSERT(slotsListed == 3);
    jit->announceObject(stubObject);

    // The engine allows one link at a time, and the scheduler has two threads.
    std::mutex linkMutex;
    std::vector<std::string> unitIR = {kUnitF, unitG(), kUnitH};
    // Compiles and links unit `u` and publishes its function. Returns false on a failure to link or to find the body.
    auto makeUnit = [&](uint32_t u) -> bool {
        std::lock_guard<std::mutex> lock(linkMutex);
        std::string body = "__eco_body." + fns[u].name;
        auto obj = jit->linkObject(objectBuffer(compileIR(unitIR[u]), "unit-" + fns[u].name), {body});
        if (!obj) {
            std::fprintf(stderr, "unit %u: %s\n", u, llvm::toString(obj.takeError()).c_str());
            return false;
        }
        auto addr = jit->lookupAll({body});
        if (!addr) {
            llvm::consumeError(addr.takeError());
            return false;
        }
        stubs->publish(u, (*addr)[0]);
        return true;
    };
    TestTarget target;
    // The lower callback does nothing. All the work is in the publish callback.
    eco::jit::UnitScheduler scheduler(
        3, 2, eco::jit::kCompileThreadStackBytes, {},
        [](uint32_t, uint32_t, eco::jit::LowerReason, const std::atomic<bool> *) {
            return eco::jit::LowerOutcome{eco::jit::LowerResult::Lowered, 0};
        },
        [&](uint32_t u, uint32_t) {
            eco::jit::setOnCompileThread(true);
            bool ok = makeUnit(u);
            eco::jit::setOnCompileThread(false);
            return ok;
        });
    target.stubs = stubs.get();
    target.scheduler = &scheduler;
    // Unit f up front, as a start-up unit.
    std::vector<uint32_t> startUp{0};
    TEST_ASSERT(scheduler.runAll(startUp));
    eco::jit::serializeInstructionStream();
    auto fBody = jit->lookupAll({"__eco_body.f"});
    if (!fBody) TEST_FAIL(llvm::toString(fBody.takeError()));
    // The size of the body is not known here. 4096 bytes are allowed, so an address a little past it passes too.
    target.callerRange = {(*fBody)[0], (*fBody)[0] + 4096};
    if (!eco::jit::setResolveTarget(&target)) TEST_FAIL("another resolve target is set");
    // Clears the process-wide target also when an assertion below throws.
    struct Clear {
        ~Clear() { eco::jit::setResolveTarget(nullptr); }
    } clear;

    TEST_ASSERT(stubs->slotValue(1) == stubs->lazyEntryAddress(1));
    auto f = reinterpret_cast<int64_t (*)(int64_t)>(stubs->stubAddress(0));
    const int64_t first = f(1);
    if (first != expectedG(1))
        TEST_FAIL("f(1) through the resolver returned " + std::to_string(first) + ", not " +
                  std::to_string(expectedG(1)));
    TEST_ASSERT(target.resolves == 1);
    if (!target.walkError.empty()) TEST_FAIL("stack walk inside resolve: " + target.walkError);
    TEST_ASSERT(stubs->slotValue(1) != stubs->lazyEntryAddress(1));
    TEST_ASSERT(f(2) == expectedG(2));
    TEST_ASSERT(target.resolves == 1);
    auto h = reinterpret_cast<int64_t (*)(int64_t)>(stubs->stubAddress(2));
    target.callerRange = {0, 0};
    TEST_ASSERT(h(14) == 42);
    TEST_ASSERT(target.resolves == 2);
    TEST_ASSERT(scheduler.state(2) == eco::jit::UnitState::Published);
}
#endif

/// Checks the bytes of an x86-64 stub block for five functions. Checks nothing in a build for another architecture.
///
/// LLVM's `DWARFDebugFrame` must read the unwind part as one CIE and one FDE. The CIE must say that the canonical frame
/// address (the caller's stack pointer before the call) is `rsp + 8` and that the return address, column 16, is saved
/// at an offset from it. The offset itself is not checked. The FDE must cover exactly the code part and add no rule.
///
/// Each stub must be a jump through its own slot, each slot must hold its lazy entry, and each lazy entry must start by
/// loading its function's index into `r11d`. The entry's jump to the resolver is not checked here.
void testStubUnwindBytesParse() {
#if defined(__x86_64__)
    JitTestSupport::initNativeTarget();
    auto slab = eco::jit::CodeSlab::create(16u << 20);
    if (!slab) TEST_FAIL(llvm::toString(slab.takeError()));
    std::vector<eco::IndexedFunction> fns(5);
    for (int i = 0; i < 5; ++i) fns[i].name = "fn" + std::to_string(i);
    auto stubs = eco::jit::StubBlock::create(**slab, fns, 0, 5,
                                             reinterpret_cast<const void *>(&__eco_jit_resolver));
    if (!stubs) TEST_FAIL(llvm::toString(stubs.takeError()));
    auto [ulo, uhi] = (*stubs)->unwindRange();
    auto [clo, chi] = (*stubs)->codeRange();
    llvm::StringRef bytes(reinterpret_cast<const char *>(ulo), uhi - ulo);
    llvm::DWARFDataExtractor data(bytes, /*IsLittleEndian=*/true, /*AddressSize=*/8);
    llvm::DWARFDebugFrame frame(llvm::Triple::x86_64, /*IsEH=*/true, ulo);
    if (auto err = frame.parse(data)) TEST_FAIL("DWARFDebugFrame: " + llvm::toString(std::move(err)));
    int cies = 0, fdes = 0;
    for (const llvm::dwarf::FrameEntry &e : frame.entries()) {
        if (e.getLength() == 0)
            continue;   // the terminator, which has length 0
        if (const auto *cie = llvm::dyn_cast<llvm::dwarf::CIE>(&e)) {
            ++cies;
            if (cie->getCodeAlignmentFactor() != 1)
                TEST_FAIL("CIE code alignment " + std::to_string(cie->getCodeAlignmentFactor()) +
                          " data " + std::to_string(cie->getDataAlignmentFactor()) + " ra " +
                          std::to_string(cie->getReturnAddressRegister()) + " aug '" +
                          cie->getAugmentationString().str() + "'");
            TEST_ASSERT(cie->getDataAlignmentFactor() == -8);
            TEST_ASSERT(cie->getReturnAddressRegister() == 16);
            std::vector<std::pair<uint8_t, std::vector<uint64_t>>> prog;
            for (const auto &inst : cie->cfis())
                if (inst.Opcode != llvm::dwarf::DW_CFA_nop)
                    prog.push_back({inst.Opcode, std::vector<uint64_t>(inst.Ops.begin(), inst.Ops.end())});
            if (prog.size() != 2) TEST_FAIL("the CIE program has " + std::to_string(prog.size()) + " instructions");
            TEST_ASSERT(prog[0].first == llvm::dwarf::DW_CFA_def_cfa);
            TEST_ASSERT(prog[0].second.size() >= 2 && prog[0].second[0] == 7 && prog[0].second[1] == 8);
            TEST_ASSERT(prog[1].first == llvm::dwarf::DW_CFA_offset);
            TEST_ASSERT(prog[1].second.size() >= 2 && prog[1].second[0] == 16);
        } else if (const auto *fde = llvm::dyn_cast<llvm::dwarf::FDE>(&e)) {
            ++fdes;
            TEST_ASSERT(fde->getInitialLocation() == clo);
            TEST_ASSERT(fde->getAddressRange() == chi - clo);
            for (const auto &inst : fde->cfis()) TEST_ASSERT(inst.Opcode == llvm::dwarf::DW_CFA_nop);
        }
    }
    TEST_ASSERT(cies == 1 && fdes == 1);
    for (uint32_t i = 0; i < 5; ++i) {
        const auto *s = reinterpret_cast<const uint8_t *>((*stubs)->stubAddress(i));
        TEST_ASSERT(s[0] == 0xff && s[1] == 0x25);   // jmp *disp(%rip)
        int32_t disp;
        std::memcpy(&disp, s + 2, 4);
        TEST_ASSERT((*stubs)->stubAddress(i) + 6 + disp == (*stubs)->slotAddress(i));
        TEST_ASSERT((*stubs)->slotValue(i) == (*stubs)->lazyEntryAddress(i));
        const auto *e = reinterpret_cast<const uint8_t *>((*stubs)->lazyEntryAddress(i));
        uint32_t idx;
        std::memcpy(&idx, e + 2, 4);
        TEST_ASSERT(e[0] == 0x41 && e[1] == 0xbb && idx == i);   // mov $idx, %r11d
    }
#endif
}

#if defined(__x86_64__) && defined(__ELF__)
// A body that reads `rax` and `r10`, and a caller that sets them, in assembly because C++ cannot fix what these
// registers hold at a call. A variadic call passes an upper bound on its vector registers in the low byte of `rax`, and
// `r10` carries the static chain.
__asm__(R"(
    .pushsection .text
    .globl  eco_test_rax_r10_body
    .type   eco_test_rax_r10_body,@function
eco_test_rax_r10_body:
    leaq    (%rax,%r10,2), %rax
    retq
    .globl  eco_test_call_rax_r10
    .type   eco_test_call_rax_r10,@function
eco_test_call_rax_r10:
    pushq   %rbp
    movq    %rsp, %rbp
    movl    $0x1234, %eax
    movl    $0x77, %r10d
    callq   *%rdi
    popq    %rbp
    retq
    .popsection
)");
/// Returns `rax + 2 * r10`, with the two registers as they are on entry.
extern "C" int64_t eco_test_rax_r10_body();
/// Sets `rax` to 0x1234 and `r10` to 0x77, calls the code at `stub`, and returns what that returns.
extern "C" int64_t eco_test_call_rax_r10(uint64_t stub);

/// A resolve target that gives `eco_test_rax_r10_body` as the body of every function. It does not change the slot.
struct RaxTarget : eco::jit::ResolveTarget {
    int resolves = 0;   ///< The number of calls of `resolve`.
    void *resolve(uint32_t) override {
        ++resolves;
        return reinterpret_cast<void *>(&eco_test_rax_r10_body);
    }
    [[noreturn]] void failFromInitialiser(uint32_t) override { std::abort(); }
};
#endif

/// Checks that `rax` and `r10` pass unchanged through the stub, the lazy entry and the resolver into the body, and that
/// `resolve` ran once. `testLazyCallThroughResolver` covers only the registers that carry ordinary arguments. Checks
/// nothing in a build that is not for x86-64 ELF.
void testResolverKeepsRaxR10() {
#if defined(__x86_64__) && defined(__ELF__)
    auto slab = eco::jit::CodeSlab::create(16u << 20);
    if (!slab) TEST_FAIL(llvm::toString(slab.takeError()));
    std::vector<eco::IndexedFunction> fns(1);
    fns[0].name = "rax_r10";
    auto stubs = eco::jit::StubBlock::create(**slab, fns, 0, 1,
                                             reinterpret_cast<const void *>(&__eco_jit_resolver));
    if (!stubs) TEST_FAIL(llvm::toString(stubs.takeError()));
    RaxTarget target;
    if (!eco::jit::setResolveTarget(&target)) TEST_FAIL("another resolve target is set");
    const int64_t r = eco_test_call_rax_r10((*stubs)->stubAddress(0));
    eco::jit::setResolveTarget(nullptr);
    TEST_ASSERT(target.resolves == 1);
    if (r != 0x1234 + 2 * 0x77)
        TEST_FAIL("rax/r10 through the resolver gave " + std::to_string(r) + ", not " +
                  std::to_string(0x1234 + 2 * 0x77));
#endif
}

/// Returns the 32-bit word in the 4 bytes at `p`, in the host's byte order. `p` need not be aligned.
uint32_t word(const uint8_t *p) {
    uint32_t w;
    std::memcpy(&w, p, 4);
    return w;
}

/// Checks the arm64 code and unwind data that `stublayout` writes for the five functions 100 to 104, at made-up
/// addresses. It runs on any host that the tests run on, and executes none of the code.
///
/// Each stub must load `x16` from its own slot and branch to it. There must be five lazy entries, in the order of the
/// functions. Each must load its function's index into `w17`, load `x16` from a cell within the code that holds the
/// resolver's address, and branch to it. The instructions are decoded by hand, so that the test does not need an LLVM
/// built with the AArch64 target.
///
/// `DWARFDebugFrame` must read the unwind data as one CIE and one FDE. The CIE must say that the canonical frame
/// address is `sp` and that `x30`, the return address, still has its value. The FDE must cover exactly the code.
/// Whether the FDE adds rules is not checked.
void testArm64BytesParse() {
    constexpr uint32_t kCount = 5, kFirst = 100;
    const uint64_t codeAddr = 0x7f0000100000ull, slotsAddr = 0x7f0000203000ull,
                   unwindAddr = 0x7f0000102000ull, resolver = 0x5500aabbccddull;
    const uint64_t lazyOffset = kCount * 16;
    std::vector<uint8_t> code(lazyOffset + eco::jit::stublayout::arm64LazyBytes(kCount), 0);
    eco::jit::stublayout::writeArm64Code(code.data(), codeAddr, lazyOffset, slotsAddr, kFirst,
                                         kCount, resolver);
    for (uint32_t k = 0; k < kCount; ++k) {
        const uint8_t *s = code.data() + 16 * k;
        const uint64_t sAddr = codeAddr + 16 * k, slot = slotsAddr + 8 + 8 * k;
        const uint32_t adrp = word(s), ldr = word(s + 4);
        TEST_ASSERT((adrp & 0x9f00001f) == 0x90000010);   // adrp x16
        int64_t imm = (int64_t)(((adrp >> 5) & 0x7ffff) << 2 | ((adrp >> 29) & 3));
        if (imm & (1 << 20)) imm -= 1 << 21;   // sign-extend the 21 bits
        TEST_ASSERT((uint64_t)(((int64_t)(sAddr >> 12) + imm) << 12) == (slot & ~0xfffull));
        TEST_ASSERT((ldr & 0xffc003ff) == 0xf9400210);    // ldr x16, [x16, #imm]
        TEST_ASSERT(((ldr >> 10) & 0xfff) * 8 == (slot & 0xfff));
        TEST_ASSERT(word(s + 8) == 0xd61f0200);           // br x16
    }
    int entries = 0;
    // Searches for the entries, and does not take them to be adjacent: in a large enough block, copies of the cell
    // stand between them.
    for (uint64_t off = lazyOffset; off + 16 <= code.size(); off += 4) {
        const uint8_t *e = code.data() + off;
        if ((word(e) & 0xffe0001f) != 0x52800011) continue;   // movz w17, #imm
        const uint32_t movk = word(e + 4), ldr = word(e + 8);
        TEST_ASSERT((movk & 0xffe0001f) == 0x72a00011);       // movk w17, #imm, lsl 16
        const uint32_t index = ((word(e) >> 5) & 0xffff) | (((movk >> 5) & 0xffff) << 16);
        TEST_ASSERT(index == kFirst + (uint32_t)entries);
        TEST_ASSERT((ldr & 0xff00001f) == 0x58000010);        // ldr x16, literal
        int64_t words = (ldr >> 5) & 0x7ffff;
        if (words & (1 << 18)) words -= 1 << 19;   // sign-extend the 19 bits
        const uint64_t cell = codeAddr + off + 8 + 4 * words;
        TEST_ASSERT(cell >= codeAddr && cell + 8 <= codeAddr + code.size());
        uint64_t target;
        std::memcpy(&target, code.data() + (cell - codeAddr), 8);
        TEST_ASSERT(target == resolver);
        TEST_ASSERT(word(e + 12) == 0xd61f0200);              // br x16
        ++entries;
        off += 12;   // with the loop's own step, past the entry
    }
    TEST_ASSERT(entries == (int)kCount);

    uint8_t unwind[56];
    eco::jit::stublayout::writeArm64Unwind(unwind, unwindAddr, codeAddr, code.size());
    llvm::StringRef bytes(reinterpret_cast<const char *>(unwind), sizeof unwind);
    llvm::DWARFDataExtractor data(bytes, /*IsLittleEndian=*/true, /*AddressSize=*/8);
    llvm::DWARFDebugFrame frame(llvm::Triple::aarch64, /*IsEH=*/true, unwindAddr);
    if (auto err = frame.parse(data)) TEST_FAIL("DWARFDebugFrame (aarch64): " + llvm::toString(std::move(err)));
    int cies = 0, fdes = 0;
    for (const llvm::dwarf::FrameEntry &e : frame.entries()) {
        if (e.getLength() == 0) continue;
        if (const auto *cie = llvm::dyn_cast<llvm::dwarf::CIE>(&e)) {
            ++cies;
            TEST_ASSERT(cie->getCodeAlignmentFactor() == 1);
            TEST_ASSERT(cie->getDataAlignmentFactor() == -8);
            TEST_ASSERT(cie->getReturnAddressRegister() == 30);
            std::vector<std::pair<uint8_t, std::vector<uint64_t>>> prog;
            for (const auto &inst : cie->cfis())
                if (inst.Opcode != llvm::dwarf::DW_CFA_nop)
                    prog.push_back({inst.Opcode, std::vector<uint64_t>(inst.Ops.begin(), inst.Ops.end())});
            TEST_ASSERT(prog.size() == 2);
            TEST_ASSERT(prog[0].first == llvm::dwarf::DW_CFA_def_cfa);
            TEST_ASSERT(prog[0].second.size() >= 2 && prog[0].second[0] == 31 && prog[0].second[1] == 0);
            TEST_ASSERT(prog[1].first == llvm::dwarf::DW_CFA_same_value);
            TEST_ASSERT(prog[1].second.size() >= 1 && prog[1].second[0] == 30);
        } else if (const auto *fde = llvm::dyn_cast<llvm::dwarf::FDE>(&e)) {
            ++fdes;
            TEST_ASSERT(fde->getInitialLocation() == codeAddr);
            TEST_ASSERT(fde->getAddressRange() == code.size());
        }
    }
    TEST_ASSERT(cies == 1 && fdes == 1);
}

#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
/// Which redirect `redirectScenario` makes. `StubBlock::redirect` accepts only the first.
///
/// `Published` redirects a published function to another body in the slab, `LazyEntry` a function that was never
/// published, `OutsideSlab` a published function to an address outside the code slab, and `NotCovered` the function
/// just past the end of the block.
enum class RedirectCase { Published, LazyEntry, OutsideSlab, NotCovered };

/// Makes a stub block for three functions in a slab of its own, and redirects a function as `which` says.
///
/// For `Published`, returns 0 if afterwards the slot holds the new body and the other two slots their lazy entries, and
/// 1 if not. For the other cases returns 0 if the redirect returns, which it should not. Returns 1 if the slab, the
/// block or a body cannot be made. The bodies are only addresses here, and none is called.
int redirectScenario(RedirectCase which) {
    auto slabOr = eco::jit::CodeSlab::create(16u << 20);
    if (!slabOr) {
        std::fprintf(stderr, "CodeSlab::create: %s\n", llvm::toString(slabOr.takeError()).c_str());
        return 1;
    }
    eco::jit::CodeSlab &slab = **slabOr;
    std::vector<eco::IndexedFunction> fns(3);
    for (uint32_t i = 0; i < 3; ++i) {
        fns[i].name = std::string(1, static_cast<char>('f' + i));
        fns[i].unit = i;
    }
    auto stubsOr = eco::jit::StubBlock::create(slab, fns, 0, 3,
                                              reinterpret_cast<const void *>(&__eco_jit_resolver));
    if (!stubsOr) {
        std::fprintf(stderr, "StubBlock::create: %s\n", llvm::toString(stubsOr.takeError()).c_str());
        return 1;
    }
    eco::jit::StubBlock &stubs = **stubsOr;
    uint64_t bodies[2];
    for (uint64_t &body : bodies) {
        if (!slab.prepareLink(4096).empty()) return 1;
        uint8_t *p = slab.allocateCode(16, 16);
        if (!p) return 1;
        p[0] = 0xC3;   // x86-64 `ret`
        if (!slab.sealCode(p, 16) || !slab.endLink()) return 1;
        body = reinterpret_cast<uint64_t>(p);
    }
    // A body in the test binary's own memory, which is not in the slab.
    static const uint8_t outside[16] = {0xC3};
    switch (which) {
    case RedirectCase::Published:
        stubs.publish(1, bodies[0]);
        stubs.redirect(1, bodies[1]);
        if (stubs.slotValue(1) != bodies[1]) return 1;
        return stubs.slotValue(0) == stubs.lazyEntryAddress(0) &&
                       stubs.slotValue(2) == stubs.lazyEntryAddress(2)
                   ? 0
                   : 1;
    case RedirectCase::LazyEntry:
        stubs.redirect(1, bodies[1]);
        return 0;
    case RedirectCase::OutsideSlab:
        stubs.publish(1, bodies[0]);
        stubs.redirect(1, reinterpret_cast<uint64_t>(&outside[0]));
        return 0;
    case RedirectCase::NotCovered:
        stubs.redirect(3, bodies[1]);
        return 0;
    }
    return 1;
}

/// Checks `StubBlock::redirect`, each case in a forked child.
///
/// For a published function it must store the new body and leave the other slots alone. For a slot that still holds its
/// lazy entry, a body outside the code slab, and a function that the block does not cover, it must end the child with
/// `SIGABRT`, after a message on stderr that gives that reason and the identifier of the rule.
void testRedirectNeedsPublishedSlot() {
    ForkedChild::ChildResult ok =
        ForkedChild::runInChild([] { return redirectScenario(RedirectCase::Published); });
    if (!WIFEXITED(ok.status) || WEXITSTATUS(ok.status) != 0)
        TEST_FAIL("redirect of a published slot failed (status " + std::to_string(ok.status) +
                  "): " + ok.stderrText);
    const std::pair<RedirectCase, const char *> refusals[] = {
        {RedirectCase::LazyEntry, "whose slot holds its lazy entry"},
        {RedirectCase::OutsideSlab, "to a body outside the code slab"},
        {RedirectCase::NotCovered, "which this stub block does not cover"},
    };
    for (const auto &[which, why] : refusals) {
        const RedirectCase w = which;
        ForkedChild::ChildResult r = ForkedChild::runInChild([w] { return redirectScenario(w); });
        if (!WIFSIGNALED(r.status) || WTERMSIG(r.status) != SIGABRT)
            TEST_FAIL(std::string("redirect ") + why + " did not abort (status " +
                      std::to_string(r.status) + "): " + r.stderrText);
        if (r.stderrText.find("HEAP_105") == std::string::npos ||
            r.stderrText.find(why) == std::string::npos)
            TEST_FAIL("wrong message: " + r.stderrText);
    }
}
#endif

}  // namespace

void registerJitStubTests(Testing::TestSuite& suite) {
#if !defined(_WIN32)
    suite.add(Testing::TestCase("JitStub: an 18-argument call through stub, lazy entry and resolver",
                                testLazyCallThroughResolver));
#endif
    suite.add(Testing::TestCase("JitStub: the stub block's CIE and FDE parse to Design 7's program",
                                testStubUnwindBytesParse));
    suite.add(Testing::TestCase("JitStub: rax and r10 survive the resolver", testResolverKeepsRaxR10));
    suite.add(Testing::TestCase("JitStub: the arm64 stub, lazy entry and unwind bytes decode",
                                testArm64BytesParse));
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
    suite.add(Testing::TestCase("JitStub/RedirectNeedsPublishedSlot", testRedirectNeedsPublishedSlot));
#endif
}
