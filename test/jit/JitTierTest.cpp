// A program under the JIT can have a function replaced by a better compiled body while it runs. A second object is
// linked, and then the word that calls go through is pointed at the new code. The one thread that runs JIT code does
// not stop for this: it may be executing code linked earlier, or walking its stack in a collection. A mistake would
// show as a rare crash or a wrong value in some program, so these tests make the dangerous overlaps happen on purpose.
//
// Terms. A *unit* is a group of functions that the JIT lowers and links together. Its *tier-0* object is the first one,
// compiled quickly, and its *tier-1* object is the optimised one that comes later. A function's *slot* is the word that
// holds the address of its current body, and until the unit is published it holds the *lazy entry*, which leads to the
// JIT's resolver. `LazyEngine::publishHot` links a tier-1 object and *redirects* the slots to it. An `EcoJIT` engine
// takes the memory for its objects from one `CodeSlab`. A link's `LinkPlacement` says whether its code goes directly
// after earlier code (`Packed`), whose page is then not executable for a while, or on pages of its own (`FreshPages`).
//
// The fixtures go from small to large: a bare slab with 16-byte functions, `EcoJIT` engines with objects compiled from
// LLVM IR, two small programs in the LLVM dialect (`loopProgram`, `kPinnedProgram`) loaded with the lazy engine, and
// test/jit/tier_redirect.mlir, a generated program of 1,005 one-function units that runs with a heap.
//
// What the tests establish:
//
// - PackedLinkFaultsRunningCode: a control. Packed links beside a running caller may end in a fault; see `faultControl`
//   for what passes.
// - FreshPagesKeepCodeRunning: a thread calls the functions of a slab during 10,000 links on fresh pages without a
//   fault, and the process gets at most 8 more mappings where they can be counted.
// - FreshPagesProtocol: by the slab's own record of its pages, no page with finished code was made writable by links on
//   fresh pages, and at least one was by packed links. Under both, no page with data was made executable.
// - LinkFreshWhileRunning: a thread calls linked functions and checks their results while 500 objects are linked on
//   fresh pages through `EcoJIT::linkObject`. There is no fault, and the lowest code address of each object is at a
//   page boundary. A run with packed links is again a control that need not fault.
// - FreshRefusesInitArray: an object with an initialiser is refused on fresh pages and accepted packed, and the room a
//   link asks for is one page more on fresh pages.
// - CoreSync: registration for the cross-core barrier succeeds and 10,000 barriers return, or, where the kernel has no
//   such barrier, registration fails. The recorded answer about the unwinder's lock is the build's.
// - LedgerRelower: how `GcLeafLedger` treats the report of a tier-1 object that loses or gains the mark of a function
//   that never collects, and what it records of such a report. Its rule for loop entries is not tried.
// - PublishHotBasic: what one successful `publishHot` leaves behind, and the order of the hook and the slot store.
// - PublishHotRefusals: each bad call it lists is refused with the expected text. Except for the call before the engine
//   has started, the slots are compared and must be unchanged.
// - PublishHotNeedsNoPark: `publishHot` works without a `MutatorParked` scope.
// - PublicUnwinderConcurrent: the public libunwind finds linked functions while another thread registers more.
// - PublicUnwinderCost: prints what such lookups cost, and checks only that they succeed.
// - RedirectWhileRunning and RedirectWithCounters: a program that computes, collects and makes first calls gives the
//   right results while another thread redirects its units; see `redirectWhileRunning`.
//
// Among what is not tested: that the barrier makes another core drop stale instructions; `publishHot` without the
// barrier, without the unwinder's lock or on another platform; its refusals of an object that names a counter, a swap
// word or a loop entry; and a link that fails after it has begun.
//
// Nothing here runs on Windows, and test/main.cpp leaves the JIT suites out on macOS. The `publishHot` and Redirect
// cases are registered on Linux x86-64 only, and fail there if the kernel lacks the barrier or the build did not find
// the unwinder's lock. A Redirect case runs in a spawned process of its own. FreshPagesProtocol and LedgerRelower run
// in the test process. The other cases run in forked children, so that a crash, a started lazy engine or a registration
// for the barrier does not reach a later case. The times that some cases print are for the developer. None is asserted.

#include "JitTests.hpp"
#include "JitTestSupport.hpp"

#include "../ForkedChild.hpp"
#include "../allocator/TestHelpers.hpp"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/StackMap.hpp"
#include "../../runtime/src/codegen/EcoUnitLowering.h"
#include "../../runtime/src/jit/CodeSlab.h"
#include "../../runtime/src/jit/EcoCoreSync.h"
#include "../../runtime/src/jit/EcoJIT.h"
#include "../../runtime/src/jit/EcoProgramLoader.h"
#include "../../runtime/src/jit/EcoStubBlock.h"
#include "../../runtime/src/jit/EcoTiering.h"
#include "../../runtime/src/platform/ProgramStart.hpp"

#include "llvm/Support/MemoryBuffer.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <libunwind.h>
#include <sys/resource.h>
#endif
#if defined(__linux__)
#include <sys/syscall.h>
#include <unistd.h>
#endif

#if !defined(_WIN32)
extern "C" void eco_register_all_effect_managers();
// Weak, so that the address is null in a binary without the kernel.
extern "C" __attribute__((weak)) void Eco_Kernel_register_all_gc_roots();
extern "C" __attribute__((weak)) void Eco_Kernel_Order_register_gc_roots();
#endif

namespace {

using namespace std::chrono_literals;
/// The clock of the deadlines and of the printed times.
using Clock = std::chrono::steady_clock;
using eco::jit::LinkPlacement;
using JitTestSupport::objectBuffer;

/// Makes the enclosing function return 1, after a message on stderr with the line number, if `cond` is false. It is for
/// a scenario that runs in a forked child, whose exit status is what the function returns. It returns at once, so a
/// thread that was started must have been joined.
#define CHILD_CHECK(cond)                                                                      \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::fprintf(stderr, "check failed: %s (line %d)\n", #cond, __LINE__);            \
            return 1;                                                                          \
        }                                                                                      \
    } while (0)

#if !defined(_WIN32)   // most cases fork a child or run in a spawned one: POSIX only

/// How long a case waits for another thread to make progress before it gives up. The case then fails, but only once
/// that thread has been joined, so a thread that is stuck for good hangs it. In a Redirect case the runner's limit of
/// 60 s, which counts from the start of the spawned process, normally ends the process first. The hold in
/// `ecoTierTestProbe` has a shorter bound of its own.
constexpr auto kWaitBound = 60s;

/// Runs `scenario` in a forked child. Fails the test, with the child's stderr in the message, unless the child exits
/// with status 0.
void inChild(const std::function<int()> &scenario) {
    ForkedChild::ChildResult r = ForkedChild::runInChild(scenario);
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("child failed (status " + std::to_string(r.status) + "): " + r.stderrText);
}

/// Runs `scenario`, which exposes running code to a hazard, in a forked child, and passes if the child dies by SIGSEGV
/// or SIGBUS. `what` names the control in messages.
///
/// It also passes, with a printed note, if the child ends with status 0. The fault needs timing that no test can force:
/// the other thread must run code on a page while a link has that page writable, which takes a second CPU or a
/// preemption at that moment. So a pass does not show that the hazard was seen. The packed half of
/// `testFreshPagesProtocol` is the control that must show it. Any other end of the child fails the test.
void faultControl(const char *what, const std::function<int()> &scenario) {
    ForkedChild::ChildResult r = ForkedChild::runInChild([&] {
        // The fault is expected, so it must reach no handler and leave no core file.
        signal(SIGSEGV, SIG_DFL);
        signal(SIGBUS, SIG_DFL);
        struct rlimit none = {0, 0};
        setrlimit(RLIMIT_CORE, &none);
        return scenario();
    });
    if (WIFSIGNALED(r.status) && (WTERMSIG(r.status) == SIGSEGV || WTERMSIG(r.status) == SIGBUS)) return;
    if (WIFEXITED(r.status) && WEXITSTATUS(r.status) == 0) {
        std::cout << "  " << what << ": control not observed (no fault; "
                  << std::thread::hardware_concurrency() << " CPUs)" << std::endl;
        return;
    }
    TEST_FAIL(std::string(what) + ": the control neither faulted nor ran to its end (status " +
              std::to_string(r.status) + "): " + r.stderrText);
}

/// The linker that the engines in this file use. A forked child inherits the value.
eco::jit::JITLinkerKind gLinker = eco::jit::JITLinkerKind::RuntimeDyld;
/// Returns a short name of `gLinker` for messages. The string is a literal.
const char *linkerName() {
    return gLinker == eco::jit::JITLinkerKind::JITLink ? "jitlink" : "rtdyld";
}
/// Runs `test` with `gLinker` set to RuntimeDyld and then, on Linux x86-64 only, again with JITLink.
void onEachLinker(void (*test)()) {
    gLinker = eco::jit::JITLinkerKind::RuntimeDyld;
    test();
#if defined(__linux__) && defined(__x86_64__)
    gLinker = eco::jit::JITLinkerKind::JITLink;
    test();
#endif
}

/// Returns the number of memory mappings of the process, as lines of /proc/self/maps, or 0 if that cannot be read.
size_t mappingCount() {
    std::ifstream in("/proc/self/maps");
    size_t n = 0;
    for (std::string line; std::getline(in, line);) ++n;
    return n;
}

/// Returns the nanoseconds from `t0` until now.
double nsSince(Clock::time_point t0) {
    return std::chrono::duration<double, std::nano>(Clock::now() - t0).count();
}

// ---------------------------------------------------------------------------------------------
// The slab's placements under a running thread
// ---------------------------------------------------------------------------------------------

/// Links 10,000 functions of 16 bytes into a slab with `placement`, one per link, while another thread calls those
/// linked so far. Returns 0 on success and 1, with a message on stderr, on a failure.
///
/// A function is an x86 `ret` and padding. Most sweeps of the caller cover the newest 300 functions, because packed
/// links make the page of the newest ones writable, and one in 64 covers all. The function returns after two full
/// sweeps that began once the last function was there. With `Packed` the process may die by a fault before that.
///
/// With `FreshPages` it also fails if the number of mappings grew by more than 8, if the slab used more than 10,000
/// pages of 4,096 bytes, one for each function, or if it used 9,999 pages or less.
int slabLinksUnderCaller(LinkPlacement placement) {
    constexpr int kLinks = 10000;
    auto slabOr = eco::jit::CodeSlab::create(64ull << 20);
    if (!slabOr) {
        std::fprintf(stderr, "CodeSlab::create: %s\n", llvm::toString(slabOr.takeError()).c_str());
        return 1;
    }
    eco::jit::CodeSlab &slab = **slabOr;
    static std::atomic<void (*)()> fns[kLinks];
    std::atomic<int> count{0};
    std::atomic<bool> stop{false};
    std::atomic<uint64_t> fullSweepsOfAll{0};
    std::thread caller([&] {
        for (uint64_t round = 0; !stop.load(std::memory_order_relaxed); ++round) {
            const int n = count.load(std::memory_order_acquire);
            const int from = round % 64 == 0 ? 0 : std::max(0, n - 300);
            for (int k = from; k < n; ++k) fns[k].load(std::memory_order_relaxed)();
            if (from == 0 && n == kLinks) fullSweepsOfAll.fetch_add(1);
        }
    });
    const size_t mapsBefore = mappingCount();
    int rc = 0;
    for (int j = 0; j < kLinks && rc == 0; ++j) {
        if (std::string error = slab.prepareLink(64, placement); !error.empty()) {
            std::fprintf(stderr, "prepareLink: %s\n", error.c_str());
            rc = 1;
            break;
        }
        uint8_t *p = slab.allocateCode(16, 16);
        if (!p) {
            std::fprintf(stderr, "allocateCode failed at link %d\n", j);
            rc = 1;
            break;
        }
        p[0] = 0xC3;   // ret
        std::memset(p + 1, 0xCC, 15);
        if (!slab.sealCode(p, 16) || !slab.endLink()) {
            std::fprintf(stderr, "cannot seal link %d\n", j);
            rc = 1;
            break;
        }
        fns[j].store(reinterpret_cast<void (*)()>(p), std::memory_order_relaxed);
        count.store(j + 1, std::memory_order_release);
    }
    const size_t mapsAfter = mappingCount();
    const auto bound = Clock::now() + kWaitBound;
    while (rc == 0 && fullSweepsOfAll.load() < 2) {
        if (Clock::now() > bound) {
            std::fprintf(stderr, "the caller never swept all %d functions\n", kLinks);
            rc = 1;
        }
        std::this_thread::yield();
    }
    stop = true;
    caller.join();
    if (rc == 0 && placement == LinkPlacement::FreshPages) {
        // Neighbouring pages with the same protection share a mapping, so the number does not grow with the links.
        if (mapsBefore != 0 && mapsAfter > mapsBefore + 8) {
            std::fprintf(stderr, "the mappings grew from %zu to %zu over %d links\n", mapsBefore,
                         mapsAfter, kLinks);
            rc = 1;
        }
        // Each link starts a page, and the last one fills only part of its own.
        CHILD_CHECK(slab.usedBytes() <= (uint64_t)kLinks * 4096);
        CHILD_CHECK(slab.usedBytes() > (uint64_t)(kLinks - 1) * 4096);
    }
    return rc;
}

/// Runs `slabLinksUnderCaller` with packed links as a control. A fault is the expected end, but a run without one
/// passes too (`faultControl`).
void testPackedLinkFaultsRunningCode() {
    faultControl("packed links under a caller", [] { return slabLinksUnderCaller(LinkPlacement::Packed); });
}

/// Checks that `slabLinksUnderCaller` succeeds with links on fresh pages: the caller does not fault, each function is
/// called, and the mappings and the slab's use stay within the bounds given there.
void testFreshPagesKeepCodeRunning() {
    inChild([] { return slabLinksUnderCaller(LinkPlacement::FreshPages); });
}

/// Checks the slab's own record of its pages after 2,000 links with each placement, on one thread and without running
/// any of the code.
///
/// A link has 1 to 9,000 bytes of code and 0 to 2,999 of data, from a generator with a fixed seed. Two links in three
/// seal their code themselves, and the others leave it to `endLink`. Under both placements no page with data was made
/// executable, and at the end pages of code are read-execute and pages of data read-write. No page with finished code
/// was made writable under `FreshPages`. At least one must have been under `Packed`, which shows that the record can
/// tell.
void testFreshPagesProtocol() {
    for (LinkPlacement placement : {LinkPlacement::FreshPages, LinkPlacement::Packed}) {
        auto slabOr = eco::jit::CodeSlab::create(64ull << 20);
        if (!slabOr) TEST_FAIL("CodeSlab::create: " + llvm::toString(slabOr.takeError()));
        eco::jit::CodeSlab &slab = **slabOr;
        slab.trackPages();
        std::mt19937 rng(7);
        for (int j = 0; j < 2000; ++j) {
            const uint64_t code = 1 + rng() % 9000, data = rng() % 3000;
            if (std::string e = slab.prepareLink(code + data + 8192, placement); !e.empty())
                TEST_FAIL("prepareLink: " + e);
            uint8_t *c = slab.allocateCode(code, 16);
            uint8_t *d = data ? slab.allocateData(data, 8) : nullptr;
            if (!c || (data && !d)) TEST_FAIL("the slab is full");
            std::memset(c, 0xCC, code);
            if (d) std::memset(d, 1, data);
            if (j % 3 != 0 && !slab.sealCode(c, code)) TEST_FAIL("sealCode failed");
            if (!slab.endLink()) TEST_FAIL("endLink failed");
        }
        uint64_t codeWritten = 0, dataExecutable = 0, codePages = 0, wrongProtection = 0;
        for (const eco::jit::CodeSlab::PageState &p : slab.pageStates()) {
            codeWritten += p.codeMadeWritable;
            dataExecutable += p.dataMadeExecutable;
            codePages += p.code;
            wrongProtection += p.code && p.protection != eco::jit::CodeSlab::PageState::ReadExecute;
            wrongProtection += p.data && p.protection != eco::jit::CodeSlab::PageState::ReadWrite;
        }
        TEST_ASSERT(codePages > 2000);
        TEST_ASSERT(dataExecutable == 0);
        TEST_ASSERT(wrongProtection == 0);
        if (placement == LinkPlacement::FreshPages) {
            if (codeWritten != 0)
                TEST_FAIL("FreshPages made " + std::to_string(codeWritten) +
                          " pages holding finished code writable");
        } else if (codeWritten == 0) {
            TEST_FAIL("the control saw no page of finished code made writable by packed links");
        }
    }
}

// ---------------------------------------------------------------------------------------------
// Links through EcoJIT::linkObject
// ---------------------------------------------------------------------------------------------

/// Creates an engine with a slab of `slabBytes` that links with `gLinker` and adds its stack maps to `map`. Returns
/// null, with a message on stderr, on failure. The engine keeps a pointer to `map`, which must outlive it.
std::unique_ptr<eco::EcoJIT> makeJit(uint64_t slabBytes, Elm::StackMap &map) {
    JitTestSupport::initNativeTarget();
    eco::EcoJITOptions o;
    o.codeSlabBytes = slabBytes;
    o.stackMap = &map;
    o.linker = gLinker;
    auto jitOr = eco::EcoJIT::create(o);
    if (!jitOr) {
        std::fprintf(stderr, "EcoJIT::create: %s\n", llvm::toString(jitOr.takeError()).c_str());
        return nullptr;
    }
    return std::move(*jitOr);
}

/// Returns the address of the symbol `name` that `object` defines, or 0 if it defines none.
uint64_t symbolIn(const eco::jit::JitObject &object, const std::string &name) {
    for (const eco::jit::JitSymbol &s : object.symbols)
        if (s.name == name) return s.address;
    return 0;
}

/// Returns the bytes of an object that defines `i64 @<name>(i64 %x)`, which returns x + `add`. It gets there by a loop
/// of 64 additions, kept by compiling at level 0, so that a call spends some time in the code.
std::string adderObject(const std::string &name, int64_t add) {
    std::string ir = "define i64 @" + name + "(i64 %x) uwtable {\nentry:\n  br label %loop\n"
                     "loop:\n  %i = phi i64 [ 0, %entry ], [ %i1, %loop ]\n"
                     "  %a = phi i64 [ %x, %entry ], [ %a1, %loop ]\n"
                     "  %a1 = add i64 %a, 1\n  %i1 = add i64 %i, 1\n"
                     "  %more = icmp slt i64 %i1, 64\n  br i1 %more, label %loop, label %out\n"
                     "out:\n  %r = add i64 %a1, " + std::to_string(add - 64) + "\n  ret i64 %r\n}\n";
    return JitTestSupport::compileIR(ir, 0);
}

/// Links 500 objects with `placement` while another thread calls the functions linked so far and compares each result.
/// Returns 0 on success and 1, with a message on stderr, on a failure.
///
/// The thread also calls `spin`, a function linked packed before it starts. The function returns after two sweeps over
/// all 500. With `FreshPages` it also fails if the lowest code address of an object is not at a page boundary. With
/// `Packed` the process may die by a fault.
int linksUnderCaller(LinkPlacement placement) {
    constexpr int kObjects = 500;
    Elm::StackMap map;
    std::unique_ptr<eco::EcoJIT> jit = makeJit(256ull << 20, map);
    CHILD_CHECK(jit);
    auto spinObject = jit->linkObject(objectBuffer(adderObject("spin", 5), "spin"), {"spin"});
    if (!spinObject) {
        std::fprintf(stderr, "spin: %s\n", llvm::toString(spinObject.takeError()).c_str());
        return 1;
    }
    using Fn = int64_t (*)(int64_t);
    const Fn spin = reinterpret_cast<Fn>(symbolIn(*spinObject, "spin"));
    CHILD_CHECK(spin);
    // Compiled first, so that the loop below spends its time linking beside the caller.
    std::vector<std::string> objects;
    for (int j = 0; j < kObjects; ++j) objects.push_back(adderObject("k" + std::to_string(j), j));
    static std::atomic<Fn> ks[kObjects];
    std::atomic<int> count{0};
    std::atomic<bool> stop{false};
    std::atomic<int> wrong{0};
    std::atomic<uint64_t> sweepsOfAll{0};
    std::thread caller([&] {
        while (!stop.load(std::memory_order_relaxed)) {
            if (spin(1) != 6) wrong.fetch_add(1);
            const int n = count.load(std::memory_order_acquire);
            for (int k = 0; k < n; ++k)
                if (ks[k].load(std::memory_order_relaxed)(k) != 2 * k) wrong.fetch_add(1);
            if (n == kObjects) sweepsOfAll.fetch_add(1);
        }
    });
    int rc = 0;
    for (int j = 0; j < kObjects && rc == 0; ++j) {
        const std::string name = "k" + std::to_string(j);
        auto object = jit->linkObject(objectBuffer(objects[j], name), {name}, placement);
        if (!object) {
            std::fprintf(stderr, "%s: %s\n", name.c_str(), llvm::toString(object.takeError()).c_str());
            rc = 1;
            break;
        }
        const Fn k = reinterpret_cast<Fn>(symbolIn(*object, name));
        if (!k) {
            std::fprintf(stderr, "%s has no address\n", name.c_str());
            rc = 1;
            break;
        }
        if (placement == LinkPlacement::FreshPages) {
            uint64_t lowest = UINT64_MAX;
            for (auto [lo, hi] : object->code) {
                (void)hi;
                lowest = std::min(lowest, lo);
            }
            if (lowest % 4096 != 0) {
                std::fprintf(stderr, "%s: code at %llx is not on a fresh page\n", name.c_str(),
                             (unsigned long long)lowest);
                rc = 1;
            }
        }
        ks[j].store(k, std::memory_order_relaxed);
        count.store(j + 1, std::memory_order_release);
    }
    const auto bound = Clock::now() + kWaitBound;
    while (rc == 0 && sweepsOfAll.load() < 2) {
        if (Clock::now() > bound) {
            std::fprintf(stderr, "the caller never swept all objects\n");
            rc = 1;
        }
        std::this_thread::yield();
    }
    stop = true;
    caller.join();
    CHILD_CHECK(wrong.load() == 0);
    return rc;
}

/// Checks that `linksUnderCaller` succeeds with links on fresh pages, and runs it with packed links as a control, which
/// passes with or without a fault (`faultControl`).
void testLinkFreshWhileRunning() {
    inChild([] { return linksUnderCaller(LinkPlacement::FreshPages); });
    faultControl("packed linkObject under a caller", [] { return linksUnderCaller(LinkPlacement::Packed); });
}

/// Returns the bytes of an object that defines `i64 @<function>(i64 %x)`, which returns x, and has an initialiser that
/// does nothing. Fails the test if it cannot be made.
///
/// It is compiled with the options of a unit object, `unitCodegenOptions`, which on ELF put the initialiser in
/// `.init_array`. `JitTestSupport::compileIR` uses other options.
std::string initArrayObject(const std::string &function) {
    JitTestSupport::initNativeTarget();
    const std::string ir =
        "@llvm.global_ctors = appending global [1 x { i32, ptr, ptr }] "
        "[{ i32, ptr, ptr } { i32 65535, ptr @eco_test_ctor, ptr null }]\n"
        "define internal void @eco_test_ctor() {\n  ret void\n}\n"
        "define i64 @\"" + function + "\"(i64 %x) {\n  ret i64 %x\n}\n";
    llvm::LLVMContext ctx;
    llvm::SMDiagnostic diag;
    std::unique_ptr<llvm::Module> m = llvm::parseAssemblyString(ir, diag, ctx);
    if (!m) TEST_FAIL("test IR does not parse");
    std::unique_ptr<llvm::TargetMachine> tm =
        eco::createEcoTargetMachine(*m, 0, eco::unitCodegenOptions());
    if (!tm) TEST_FAIL("no target machine");
    llvm::SmallVector<char, 0> buffer;
    llvm::raw_svector_ostream os(buffer);
    llvm::legacy::PassManager pm;
    if (tm->addPassesToEmitFile(pm, os, nullptr, llvm::CodeGenFileType::ObjectFile))
        TEST_FAIL("the target cannot emit objects");
    pm.run(*m);
    return std::string(buffer.begin(), buffer.end());
}

/// Checks that an object with an initialiser is refused under `FreshPages`, with an error that names `.init_array`, and
/// takes nothing from the slab. The same object is then accepted under `Packed`, and the result reports its
/// `.init_array` section.
///
/// Also checks that `slabNeed` of an object without one is exactly a page more under `FreshPages`. No link into a full
/// slab is tried.
void testFreshRefusesInitArray() {
    inChild([] {
        Elm::StackMap map;
        std::unique_ptr<eco::EcoJIT> jit = makeJit(64ull << 20, map);
        CHILD_CHECK(jit);
        const std::string bytes = initArrayObject("withinit");
        const uint64_t usedBefore = jit->codeSlab().usedBytes();
        auto fresh = jit->linkObject(objectBuffer(bytes, "withinit"), {"withinit"},
                                     LinkPlacement::FreshPages);
        CHILD_CHECK(!fresh);
        const std::string text = llvm::toString(fresh.takeError());
        if (text.find(".init_array") == std::string::npos || text.find("HEAP_105") == std::string::npos) {
            std::fprintf(stderr, "wrong refusal: %s\n", text.c_str());
            return 1;
        }
        CHILD_CHECK(jit->codeSlab().usedBytes() == usedBefore);   // nothing was allocated
        auto packed = jit->linkObject(objectBuffer(bytes, "withinit"), {"withinit"});
        if (!packed) {
            std::fprintf(stderr, "packed: %s\n", llvm::toString(packed.takeError()).c_str());
            return 1;
        }
        CHILD_CHECK(packed->initArray.second > packed->initArray.first);
        const std::string plain = adderObject("plain", 1);
        auto buffer = objectBuffer(plain, "plain");
        auto needPacked = jit->slabNeed(*buffer, LinkPlacement::Packed);
        auto needFresh = jit->slabNeed(*buffer, LinkPlacement::FreshPages);
        CHILD_CHECK(needPacked && needFresh);
        CHILD_CHECK(*needFresh == *needPacked + 4096);
        return 0;
    });
}

// ---------------------------------------------------------------------------------------------
// The cross-core barrier
// ---------------------------------------------------------------------------------------------

/// Checks `CoreSync` in a fresh child. If the kernel offers the `membarrier` command that also serialises cores,
/// registration succeeds, also a second time, and 10,000 calls of `beforeRedirect` return while three threads spin.
/// Otherwise registration must fail, and the case prints that it was skipped.
///
/// The case does not check what the barrier does to the other cores. The time per call is printed only.
///
/// `publicUnwinderLocked` must equal the macro `ECO_PUBLIC_UNWIND_LOCKED`, which test/CMakeLists.txt sets for this file
/// from the result found at configure time. Without the macro the case fails.
void testCoreSync() {
    inChild([] {
        bool kernelHasIt = false;
#if defined(__linux__) && defined(SYS_membarrier)
        const long commands = syscall(SYS_membarrier, 0 /* MEMBARRIER_CMD_QUERY */, 0, 0);
        kernelHasIt = commands >= 0 && (commands & (1 << 5)) != 0;   // PRIVATE_EXPEDITED_SYNC_CORE
#endif
        CHILD_CHECK(!eco::jit::CoreSync::registered());
        if (!kernelHasIt) {
            CHILD_CHECK(!eco::jit::CoreSync::registerProcess());
            CHILD_CHECK(!eco::jit::CoreSync::registered());
            std::printf("    JitTier/CoreSync skipped: no SYNC_CORE\n");
        } else {
            CHILD_CHECK(eco::jit::CoreSync::registerProcess());
            CHILD_CHECK(eco::jit::CoreSync::registered());
            CHILD_CHECK(eco::jit::CoreSync::registerProcess());   // idempotent
            // Threads that run meanwhile, so that the barrier has cores to reach.
            std::atomic<bool> stop{false};
            std::atomic<uint64_t> spins{0};
            std::vector<std::thread> others;
            for (int t = 0; t < 3; ++t)
                others.emplace_back([&] {
                    while (!stop.load(std::memory_order_relaxed)) spins.fetch_add(1, std::memory_order_relaxed);
                });
            const auto t0 = Clock::now();
            for (int k = 0; k < 10000; ++k) eco::jit::CoreSync::beforeRedirect();
            const double ns = nsSince(t0) / 10000;
            stop = true;
            for (std::thread &t : others) t.join();
            std::printf("    JitTier/CoreSync: beforeRedirect %.0f ns per call (10,000 calls, 3 busy threads)\n", ns);
        }
#if defined(ECO_PUBLIC_UNWIND_LOCKED)
        CHILD_CHECK(eco::jit::CoreSync::publicUnwinderLocked() == (ECO_PUBLIC_UNWIND_LOCKED != 0));
#else
        std::fprintf(stderr, "the test target does not define ECO_PUBLIC_UNWIND_LOCKED\n");
        return 1;
#endif
        std::fflush(stdout);
        return 0;
    });
}

// ---------------------------------------------------------------------------------------------
// The record of functions that never collect
// ---------------------------------------------------------------------------------------------

/// Checks how `GcLeafLedger` treats the report of a tier-1 object. A *stamp* marks a function that never collects,
/// which lets a caller do without a stack map at the call.
///
/// The tier-0 report defines `f`, stamped, and `k`, unstamped. A tier-1 report with the same stamps passes. One without
/// the stamp of `f` is refused with an error that names `f`, because units linked since may rely on it. One that also
/// stamps `k` passes, but once it is committed a caller that relies on `k` is still refused. What it assumes about a
/// function that is not defined yet is recorded: a later report that defines `later` without a stamp is refused. The
/// rule for a tier-1 report that defines a loop entry is not tried.
void testLedgerRelower() {
    eco::GcLeafLedger ledger;
    eco::GcLeafPartitionReport tier0, same, lost, gained;
    tier0.allDefs = {"f", "k"};
    tier0.stampedDefs = {"f"};
    ledger.commit(tier0);
    same = tier0;
    if (auto e = ledger.checkRelower(same)) TEST_FAIL(llvm::toString(std::move(e)));
    lost.allDefs = {"f", "k"};
    llvm::Error err = ledger.checkRelower(lost);
    if (!err) TEST_FAIL("a tier-1 report that lost a stamp passed");
    const std::string text = llvm::toString(std::move(err));
    if (text.find("'f'") == std::string::npos || text.find("lost the gc-leaf stamp") == std::string::npos)
        TEST_FAIL("wrong text: " + text);
    gained.allDefs = {"f", "k"};
    gained.stampedDefs = {"f", "k"};
    gained.leafDecls = {"later"};
    if (auto e = ledger.checkRelower(gained)) TEST_FAIL(llvm::toString(std::move(e)));
    ledger.commitRelower(gained);
    eco::GcLeafPartitionReport callerOfK, laterUnstamped;
    callerOfK.leafDecls = {"k"};
    llvm::Error stillUnstamped = ledger.check(callerOfK);
    if (!stillUnstamped) TEST_FAIL("a stamp only the tier-1 body has was recorded");
    llvm::consumeError(std::move(stillUnstamped));
    laterUnstamped.allDefs = {"later"};
    llvm::Error pending = ledger.check(laterUnstamped);
    if (!pending) TEST_FAIL("the tier-1 report's leaf declaration was not recorded");
    llvm::consumeError(std::move(pending));
}

// ---------------------------------------------------------------------------------------------
// LazyEngine::publishHot
// ---------------------------------------------------------------------------------------------

/// Returns the MLIR text of a program whose main calls `@step` `n` times in a loop and returns 3 * `n`.
///
/// `@step` adds 3 to its argument and counts its calls in the global `@count`. Loaded with `tierLoadOptions` it is a
/// unit of its own, linked at its first call.
std::string loopProgram(uint64_t n) {
    return R"mlir(
module {
  llvm.mlir.global external @count(0 : i64) : i64
  llvm.func @step(%x: i64) -> i64 {
    %p = llvm.mlir.addressof @count : !llvm.ptr
    %c = llvm.load %p : !llvm.ptr -> i64
    %one = llvm.mlir.constant(1 : i64) : i64
    %c1 = llvm.add %c, %one : i64
    llvm.store %c1, %p : i64, !llvm.ptr
    %three = llvm.mlir.constant(3 : i64) : i64
    %r = llvm.add %x, %three : i64
    llvm.return %r : i64
  }
  llvm.func @main() -> i64 {
    %zero = llvm.mlir.constant(0 : i64) : i64
    %one = llvm.mlir.constant(1 : i64) : i64
    %n = llvm.mlir.constant()mlir" + std::to_string(n) + R"mlir( : i64) : i64
    llvm.br ^head(%zero, %zero : i64, i64)
  ^head(%i: i64, %acc: i64):
    %more = llvm.icmp "slt" %i, %n : i64
    llvm.cond_br %more, ^body, ^done(%acc : i64)
  ^body:
    %a = llvm.call @step(%acc) : (i64) -> i64
    %i1 = llvm.add %i, %one : i64
    llvm.br ^head(%i1, %a : i64, i64)
  ^done(%r: i64):
    llvm.return %r : i64
  }
}
)mlir";
}

/// The MLIR text of a program with a function `@vsum` that takes a vector. The resolver is not relied on to preserve
/// such an argument, so the function's unit is *pinned*: it is linked before main and never lowered again.
const char *kPinnedProgram = R"mlir(
module {
  llvm.func @vsum(%v: vector<4xi32>) -> i32 {
    %z = llvm.mlir.constant(0 : i64) : i64
    %o = llvm.mlir.constant(1 : i64) : i64
    %a = llvm.extractelement %v[%z : i64] : vector<4xi32>
    %b = llvm.extractelement %v[%o : i64] : vector<4xi32>
    %r = llvm.add %a, %b : i32
    llvm.return %r : i32
  }
  llvm.func @main() -> i64 {
    %v = llvm.mlir.constant(dense<[20, 22, 1, 1]> : vector<4xi32>) : vector<4xi32>
    %r = llvm.call @vsum(%v) : (vector<4xi32>) -> i32
    %r64 = llvm.sext %r : i32 to i64
    llvm.return %r64 : i64
  }
}
)mlir";

/// Returns options for loading a program at level 0 with `gLinker`, without speculation, so that a unit that is not
/// needed at the start is linked at its first call.
///
/// Also sets `ECO_JIT_UNIT_MAX_OPS` to 0 in the environment of the process, which gives each function a unit of its
/// own.
eco::jit::LoadOptions tierLoadOptions() {
    setenv("ECO_JIT_UNIT_MAX_OPS", "0", 1);
    eco::jit::LoadOptions o;
    o.optLevel = 0;
    o.speculate = eco::jit::SpeculatePolicy::Off;
    o.engine.linker = gLinker;
    o.fatalPrefix = "JitTier: ";
    return o;
}

/// Returns the number of the unit of the function `name` in the plan of `e`. The program must have the function, which
/// is not checked. A program's main is called `eco_main` there.
uint32_t unitOf(const eco::jit::LazyEngine &e, const std::string &name) {
    return e.plan().index.functions[e.plan().index.byName.lookup(name)].unit;
}

/// Lowers unit `u` of `e` with the request for a tier-1 object, `hotUnitRequestFor`, on the calling thread. Returns
/// null and sets `error` on failure.
///
/// The module is the one that `LazyEngine::buildUnitModule` makes for tier 0, so it can hold fewer functions to inline
/// than that of a tier-1 object the engine makes itself.
std::unique_ptr<eco::LoweredUnit> lowerHot(eco::jit::LazyEngine &e, uint32_t u, std::string &error) {
    auto module = e.buildUnitModule(u);
    if (!module) {
        error = "buildUnitModule: " + llvm::toString(module.takeError());
        return nullptr;
    }
    auto lowered = eco::lowerUnitModule(**module, eco::hotUnitRequestFor(e.plan(), u, e.request(u).lowering));
    if (!lowered) {
        error = "lowerUnitModule: " + llvm::toString(lowered.takeError());
        return nullptr;
    }
    return std::make_unique<eco::LoweredUnit>(std::move(*lowered));
}

/// Calls `e.publishHot(u, lowered)` on a new thread, waits for it, and returns the text of its error, or an empty
/// string on success.
std::string publishHotOnThread(eco::jit::LazyEngine &e, uint32_t u, eco::LoweredUnit lowered) {
    std::string text;
    std::thread t([&] {
        if (llvm::Error err = e.publishHot(u, std::move(lowered)))
            text = llvm::toString(std::move(err));
    });
    t.join();
    return text;
}

/// Returns the address that each function's slot holds now, by function index.
std::vector<uint64_t> allSlots(const eco::jit::LazyEngine &e) {
    std::vector<uint64_t> v;
    for (uint32_t i = 0; i < e.plan().index.functions.size(); ++i) v.push_back(e.stubs()->slotValue(i));
    return v;
}

/// A listener that keeps the names of the objects it is told of, in order. The vector has no lock, so read it only
/// while the engine links nothing.
struct NameListener : eco::jit::JitObjectListener {
    std::vector<std::string> names;
    void objectLinked(const eco::jit::JitObject &o) override { names.push_back(o.name); }
};

/// Runs `loopProgram(1000)`, publishes a tier-1 object of `@step`'s unit from another thread while the program is not
/// running, and runs the program again.
///
/// Checks that:
///
/// - `hotPublication` goes from `Off` to `Ready`;
/// - the slot changes from the tier-0 body to `__eco_hot.step`, and `__eco_body.step` keeps its address;
/// - the publication hook is called once more, with the unit, tier 1 and a range that starts at a page boundary and
///   holds the new body, and the slot still holds the tier-0 body at that time;
/// - the listener is told of `eco-hot-step` exactly once, and the slab's use grows;
/// - both runs return 3000, and `@count` ends at 2000, so the tier-1 body updates the same global.
void testPublishHotBasic() {
    inChild([] {
        struct Seen {
            uint32_t unit;
            int tier;
            uint64_t lo, hi, slotThen;
        };
        static std::vector<Seen> seen;
        static eco::jit::LazyEngine *engine = nullptr;
        static uint32_t stepIndex = 0;
        static NameListener listener;
        eco::jit::LoadOptions o = tierLoadOptions();
        o.engine.objectListeners.push_back(&listener);
        o.publishHooks.push_back([](uint32_t unit, int tier, uint64_t lo, uint64_t hi) {
            seen.push_back({unit, tier, lo, hi,
                            engine && tier == 1 ? engine->stubs()->slotValue(stepIndex) : 0});
        });
        auto p = eco::jit::loadProgram(llvm::MemoryBuffer::getMemBufferCopy(loopProgram(1000), "tier"), o);
        if (!p) {
            std::fprintf(stderr, "load: %s\n", llvm::toString(p.takeError()).c_str());
            return 1;
        }
        eco::jit::LazyEngine &e = *p->engine;
        engine = &e;
        stepIndex = e.plan().index.byName.lookup("step");
        const uint32_t u = unitOf(e, "step");
        CHILD_CHECK(u != unitOf(e, "eco_main"));
        CHILD_CHECK(e.hotPublication() == eco::jit::HotPublication::Off);
        p->engine->markMainStarted();
        CHILD_CHECK(p->entry() == 3000);
        const uint64_t tier0 = e.stubs()->slotValue(stepIndex);
        CHILD_CHECK(tier0 != e.stubs()->lazyEntryAddress(stepIndex));
        std::string error;
        std::unique_ptr<eco::LoweredUnit> hot = lowerHot(e, u, error);
        if (!hot) {
            std::fprintf(stderr, "%s\n", error.c_str());
            return 1;
        }
        CHILD_CHECK(hot->abiStable);
        const size_t hooksBefore = seen.size();
        const uint64_t usedBefore = e.jit().codeSlab().usedBytes();
        error = publishHotOnThread(e, u, std::move(*hot));
        if (!error.empty()) {
            std::fprintf(stderr, "publishHot: %s\n", error.c_str());
            return 1;
        }
        CHILD_CHECK(e.hotPublication() == eco::jit::HotPublication::Ready);
        auto hotAt = e.jit().lookupAll({"__eco_hot.step", "__eco_body.step"});
        CHILD_CHECK(!!hotAt);
        CHILD_CHECK((*hotAt)[1] == tier0);
        CHILD_CHECK(e.stubs()->slotValue(stepIndex) == (*hotAt)[0]);
        CHILD_CHECK(seen.size() == hooksBefore + 1);
        const Seen &s = seen.back();
        CHILD_CHECK(s.unit == u && s.tier == 1);
        CHILD_CHECK(s.lo <= (*hotAt)[0] && (*hotAt)[0] < s.hi);
        CHILD_CHECK(s.lo % 4096 == 0);
        CHILD_CHECK(s.slotThen == tier0);
        CHILD_CHECK(std::count(listener.names.begin(), listener.names.end(), "eco-hot-step") == 1);
        CHILD_CHECK(e.jit().codeSlab().usedBytes() > usedBefore);
        CHILD_CHECK(p->entry() == 3000);
        auto countAt = e.jit().lookupAll({"count"});
        CHILD_CHECK(!!countAt);
        CHILD_CHECK(*reinterpret_cast<int64_t *>((*countAt)[0]) == 2000);
        return 0;
    });
}

/// Returns 0 if `text`, an error of `publishHot`, is not empty and contains `reason`, and the slots of `e` still hold
/// `slots`. Returns 1 otherwise, with a message on stderr.
int expectRefusal(const std::string &text, const char *reason, const eco::jit::LazyEngine &e,
                  const std::vector<uint64_t> &slots) {
    if (text.empty()) {
        std::fprintf(stderr, "publishHot accepted where it must refuse (%s)\n", reason);
        return 1;
    }
    if (text.find(reason) == std::string::npos) {
        std::fprintf(stderr, "the refusal does not name '%s': %s\n", reason, text.c_str());
        return 1;
    }
    if (allSlots(e) != slots) {
        std::fprintf(stderr, "a refused publishHot changed a slot (%s)\n", reason);
        return 1;
    }
    return 0;
}

/// Checks that bad calls of `publishHot` return an error with the expected text and, but for the first below, change no
/// slot, in three programs.
///
/// The first program is `loopProgram(10)`. Refused are:
///
/// - a call before the engine has started, for which the slots are not compared;
/// - the data unit, a unit number that is too high, and a unit that main has not called yet;
/// - a lowering marked as having changed its calling interface, a tier-0 lowering, one with a body too many, one with a
///   second object, and one that refers to a body it does not define or to an unknown symbol;
/// - a lowering whose report breaks a rule of the `GcLeafLedger`;
/// - an object with an initialiser, which also takes nothing from the slab, and bytes that are no object;
/// - a good lowering of a unit that has been published hot already.
///
/// Before that last one the good lowering is accepted, so the refusals before it did not spoil the engine. The program
/// then still returns 30.
///
/// The second program has a pinned unit, which is refused. In the third the slab has at most a page free beyond
/// `kTierSlabReserve`, so the link is refused, and the program runs on.
void testPublishHotRefusals() {
    inChild([] {
        static std::string beforeStartText;
        eco::jit::LoadOptions o = tierLoadOptions();
        o.beforeStart = [](eco::jit::LazyEngine &e) {
            if (llvm::Error err = e.publishHot(0, eco::LoweredUnit{}))
                beforeStartText = llvm::toString(std::move(err));
        };
        auto p = eco::jit::loadProgram(llvm::MemoryBuffer::getMemBufferCopy(loopProgram(10), "tier"), o);
        if (!p) {
            std::fprintf(stderr, "load: %s\n", llvm::toString(p.takeError()).c_str());
            return 1;
        }
        eco::jit::LazyEngine &e = *p->engine;
        CHILD_CHECK(beforeStartText.find("has not started") != std::string::npos);
        const uint32_t step = e.plan().index.byName.lookup("step");
        const uint32_t u = unitOf(e, "step");
        std::vector<uint64_t> slots = allSlots(e);
        std::string error;
        auto fresh = [&]() -> eco::LoweredUnit {
            std::unique_ptr<eco::LoweredUnit> hot = lowerHot(e, u, error);
            if (!hot) {
                std::fprintf(stderr, "%s\n", error.c_str());
                std::_Exit(1);
            }
            return std::move(*hot);
        };
        int rc = 0;
        rc |= expectRefusal(publishHotOnThread(e, e.dataUnitId(), fresh()), "data unit", e, slots);
        rc |= expectRefusal(publishHotOnThread(e, e.dataUnitId() + 7, fresh()), "no such unit", e, slots);
        // Main has not run, so `@step` is not published.
        CHILD_CHECK(slots[step] == e.stubs()->lazyEntryAddress(step));
        rc |= expectRefusal(publishHotOnThread(e, u, fresh()), "not published", e, slots);
        CHILD_CHECK(rc == 0);

        p->engine->markMainStarted();
        CHILD_CHECK(p->entry() == 30);
        slots = allSlots(e);
        CHILD_CHECK(slots[step] != e.stubs()->lazyEntryAddress(step));
        {
            eco::LoweredUnit l = fresh();
            l.abiStable = false;
            rc |= expectRefusal(publishHotOnThread(e, u, std::move(l)), "abiStable", e, slots);
        }
        {
            // A tier-0 lowering, whose bodies have the prefix `__eco_body.`.
            auto module = e.buildUnitModule(u);
            CHILD_CHECK(!!module);
            auto cold = eco::lowerUnitModule(**module, e.request(u));
            CHILD_CHECK(!!cold);
            rc |= expectRefusal(publishHotOnThread(e, u, std::move(*cold)), "is not __eco_hot.step", e, slots);
        }
        {
            eco::LoweredUnit l = fresh();
            l.bodies.push_back("__eco_hot.other");
            rc |= expectRefusal(publishHotOnThread(e, u, std::move(l)), "2 bodies", e, slots);
        }
        {
            eco::LoweredUnit l = fresh();
            l.moreObjects.push_back(llvm::MemoryBuffer::getMemBufferCopy("x", "more"));
            rc |= expectRefusal(publishHotOnThread(e, u, std::move(l)), "one object", e, slots);
        }
        for (const char *other : {"__eco_hot.main", "__eco_body.main"}) {
            eco::LoweredUnit l = fresh();
            l.externalNames.push_back(other);
            rc |= expectRefusal(publishHotOnThread(e, u, std::move(l)), "a body it does not define", e, slots);
        }
        {
            eco::LoweredUnit l = fresh();
            l.externalNames.push_back("eco_no_such_runtime_symbol");
            rc |= expectRefusal(publishHotOnThread(e, u, std::move(l)), "eco_no_such_runtime_symbol", e, slots);
        }
        {
            // Which rule can be broken depends on the stamps that this program's tier-0 lowerings happen to have. For
            // an unstamped function the lowering claims to rely on its stamp. For a stamped one of `@step`'s unit it
            // drops the stamp. At least one of the two must have applied.
            int ledgerRefusals = 0;
            for (const char *fn : {"step", "eco_main"}) {
                const uint32_t owner = unitOf(e, fn);
                auto module = e.buildUnitModule(owner);
                CHILD_CHECK(!!module);
                auto cold = eco::lowerUnitModule(**module, e.request(owner));
                CHILD_CHECK(!!cold);
                for (const std::string &def : cold->gcReport.allDefs) {
                    const auto &stamped = cold->gcReport.stampedDefs;
                    const bool isStamped = std::find(stamped.begin(), stamped.end(), def) != stamped.end();
                    eco::LoweredUnit l = fresh();
                    if (!isStamped) {
                        l.gcReport.leafDecls.push_back(def);
                        rc |= expectRefusal(publishHotOnThread(e, u, std::move(l)), "unstamped owner", e, slots);
                        ++ledgerRefusals;
                    } else if (owner == u) {
                        l.gcReport.stampedDefs.clear();
                        rc |= expectRefusal(publishHotOnThread(e, u, std::move(l)), "lost the gc-leaf stamp", e, slots);
                        ++ledgerRefusals;
                    }
                }
            }
            CHILD_CHECK(ledgerRefusals > 0);
        }
        {
            eco::LoweredUnit l = fresh();
            l.object = objectBuffer(initArrayObject("__eco_hot.step"), "eco-hot-step");
            const uint64_t used = e.jit().codeSlab().usedBytes();
            rc |= expectRefusal(publishHotOnThread(e, u, std::move(l)), ".init_array", e, slots);
            CHILD_CHECK(e.jit().codeSlab().usedBytes() == used);
        }
        {
            eco::LoweredUnit l = fresh();
            l.object = llvm::MemoryBuffer::getMemBufferCopy("not an object", "eco-hot-step");
            rc |= expectRefusal(publishHotOnThread(e, u, std::move(l)), "not an object file", e, slots);
        }
        CHILD_CHECK(rc == 0);
        error = publishHotOnThread(e, u, fresh());
        if (!error.empty()) {
            std::fprintf(stderr, "publishHot after the refusals: %s\n", error.c_str());
            return 1;
        }
        slots = allSlots(e);
        auto hotAt = e.jit().lookupAll({"__eco_hot.step"});
        CHILD_CHECK(!!hotAt && slots[step] == (*hotAt)[0]);
        rc |= expectRefusal(publishHotOnThread(e, u, fresh()), "already published hot", e, slots);
        CHILD_CHECK(rc == 0);
        CHILD_CHECK(p->entry() == 30);
        return 0;
    });
    inChild([] {
        eco::jit::LoadOptions o = tierLoadOptions();
        auto p = eco::jit::loadProgram(llvm::MemoryBuffer::getMemBufferCopy(kPinnedProgram, "tier"), o);
        if (!p) {
            std::fprintf(stderr, "load: %s\n", llvm::toString(p.takeError()).c_str());
            return 1;
        }
        eco::jit::LazyEngine &e = *p->engine;
        CHILD_CHECK(p->pinnedUnits == 1);
        const uint32_t u = unitOf(e, "vsum");
        CHILD_CHECK(e.plan().units[u].pinned);
        const std::vector<uint64_t> slots = allSlots(e);
        // An empty lowering will do, because the unit is checked first.
        CHILD_CHECK(expectRefusal(publishHotOnThread(e, u, eco::LoweredUnit{}), "pinned", e, slots) == 0);
        return 0;
    });
    inChild([] {
        eco::jit::LoadOptions o = tierLoadOptions();
        o.engine.codeSlabBytes = eco::jit::kTierSlabReserve + (16ull << 20);
        auto p = eco::jit::loadProgram(llvm::MemoryBuffer::getMemBufferCopy(loopProgram(10), "tier"), o);
        if (!p) {
            std::fprintf(stderr, "load: %s\n", llvm::toString(p.takeError()).c_str());
            return 1;
        }
        eco::jit::LazyEngine &e = *p->engine;
        const uint32_t u = unitOf(e, "step");
        p->engine->markMainStarted();
        CHILD_CHECK(p->entry() == 30);
        eco::jit::CodeSlab &slab = e.jit().codeSlab();
        CHILD_CHECK(slab.freeBytes() > eco::jit::kTierSlabReserve + 8192);
        // At most the reserve and one page stay free, and a link on fresh pages needs more than a page.
        CHILD_CHECK(slab.allocateData(slab.freeBytes() - eco::jit::kTierSlabReserve - 4096, 16) != nullptr);
        const std::vector<uint64_t> slots = allSlots(e);
        std::string error;
        std::unique_ptr<eco::LoweredUnit> hot = lowerHot(e, u, error);
        CHILD_CHECK(hot);
        CHILD_CHECK(expectRefusal(publishHotOnThread(e, u, std::move(*hot)), "kTierSlabReserve", e, slots) == 0);
        CHILD_CHECK(p->entry() == 30);
        return 0;
    });
}

/// Checks that `publishHot` succeeds after the program has run, without a `MutatorParked` scope, and that the program
/// then still returns 30. `LazyEngine::linkAndPublish` needs such a scope at that point.
///
/// The call is made on the thread that ran the program, which is not running it at that moment.
void testPublishHotNeedsNoPark() {
    inChild([] {
        eco::jit::LoadOptions o = tierLoadOptions();
        auto p = eco::jit::loadProgram(llvm::MemoryBuffer::getMemBufferCopy(loopProgram(10), "tier"), o);
        if (!p) {
            std::fprintf(stderr, "load: %s\n", llvm::toString(p.takeError()).c_str());
            return 1;
        }
        eco::jit::LazyEngine &e = *p->engine;
        const uint32_t u = unitOf(e, "step");
        p->engine->markMainStarted();
        CHILD_CHECK(p->entry() == 30);
        std::string error;
        std::unique_ptr<eco::LoweredUnit> hot = lowerHot(e, u, error);
        CHILD_CHECK(hot);
        if (llvm::Error err = e.publishHot(u, std::move(*hot))) {
            std::fprintf(stderr, "publishHot: %s\n", llvm::toString(std::move(err)).c_str());
            return 1;
        }
        CHILD_CHECK(p->entry() == 30);
        return 0;
    });
}

// ---------------------------------------------------------------------------------------------
// The public libunwind beside registrations
// ---------------------------------------------------------------------------------------------

/// Returns the bytes of an object that defines `i64 @<name>(i64 %x)`, which returns x + 1 and has a stack frame and
/// unwind data. `name` must have 9 characters if `renamed` is to replace it.
std::string framedObject(const std::string &name) {
    return JitTestSupport::compileIR("declare void @llvm.donothing()\n"
                                     "define i64 @" + name + "(i64 %x) uwtable {\n"
                                     "  %slot = alloca i64\n  store volatile i64 %x, ptr %slot\n"
                                     "  %v = load volatile i64, ptr %slot\n  %r = add i64 %v, 1\n"
                                     "  ret i64 %r\n}\n",
                                     0);
}

/// Returns `object` with each occurrence of the bytes `from` replaced by `to`. With symbol names it gives the same
/// object under another name without compiling it again. The two must have the same length, or the object is damaged,
/// and `from` must not occur in it by chance.
std::string renamed(std::string object, const std::string &from, const std::string &to) {
    for (size_t at = object.find(from); at != std::string::npos; at = object.find(from, at + to.size()))
        object.replace(at, from.size(), to);
    return object;
}

/// Returns the symbol name `k` and `j` in 8 decimal digits. `j` must be from 0 to 99,999,999.
std::string nineChars(int j) {
    char name[16];
    std::snprintf(name, sizeof name, "k%08d", j);
    return name;
}

/// Returns whether the public libunwind, the copy that C++ exceptions use, finds a function around the address 4 bytes
/// after `function`, by a cursor whose instruction pointer is set there.
bool publicUnwinderFinds(uint64_t function) {
    unw_context_t context;
    unw_cursor_t cursor;
    unw_getcontext(&context);
    unw_init_local(&cursor, &context);
    unw_set_reg(&cursor, UNW_REG_IP, static_cast<unw_word_t>(function + 4));
    unw_proc_info_t info;
    if (unw_get_proc_info(&cursor, &info) != 0) return false;
    return info.start_ip <= function + 4 && function + 4 < info.end_ip;
}

/// Checks that the public libunwind finds a linked function at each lookup while another thread registers the unwind
/// data of 2,000 more objects, linked on fresh pages.
///
/// One thread looks up a function linked before it started, the newest one and one in the middle, over and over. It
/// must get through 100 rounds after the last link, which shows that no deadlock stopped it, and must have made more
/// than 2,000 lookups. This guards against a libunwind that does not lock its cache of unwind data, but it cannot prove
/// the lock. The target `check-public-unwind` looks for the lock in the library itself.
void testPublicUnwinderConcurrent() {
    inChild([] {
        constexpr int kObjects = 2000;
        Elm::StackMap map;
        std::unique_ptr<eco::EcoJIT> jit = makeJit(256ull << 20, map);
        CHILD_CHECK(jit);
        const std::string placeholder = "kXXXXXXXX";
        const std::string bytes = framedObject(placeholder);
        auto first = jit->linkObject(objectBuffer(renamed(bytes, placeholder, "leafyleaf"), "leafy"),
                                     {"leafyleaf"});
        if (!first) {
            std::fprintf(stderr, "leafy: %s\n", llvm::toString(first.takeError()).c_str());
            return 1;
        }
        const uint64_t leafy = symbolIn(*first, "leafyleaf");
        CHILD_CHECK(leafy && publicUnwinderFinds(leafy));
        static std::atomic<uint64_t> published[kObjects];
        std::atomic<int> count{0};
        std::atomic<bool> stop{false};
        std::atomic<uint64_t> lookups{0}, failures{0}, lookupsAfterLast{0};
        std::thread reader([&] {
            while (!stop.load(std::memory_order_relaxed)) {
                const int n = count.load(std::memory_order_acquire);
                uint64_t bad = !publicUnwinderFinds(leafy);
                if (n > 0) {
                    bad += !publicUnwinderFinds(published[n - 1].load(std::memory_order_relaxed));
                    bad += !publicUnwinderFinds(published[n / 2].load(std::memory_order_relaxed));
                }
                failures.fetch_add(bad, std::memory_order_relaxed);
                lookups.fetch_add(n > 0 ? 3 : 1, std::memory_order_relaxed);
                if (n == kObjects) lookupsAfterLast.fetch_add(1, std::memory_order_relaxed);
            }
        });
        int rc = 0;
        for (int j = 0; j < kObjects && rc == 0; ++j) {
            const std::string name = nineChars(j);
            auto object = jit->linkObject(objectBuffer(renamed(bytes, placeholder, name), name), {name},
                                          LinkPlacement::FreshPages);
            if (!object) {
                std::fprintf(stderr, "%s: %s\n", name.c_str(), llvm::toString(object.takeError()).c_str());
                rc = 1;
                break;
            }
            published[j].store(symbolIn(*object, name), std::memory_order_relaxed);
            count.store(j + 1, std::memory_order_release);
        }
        const auto bound = Clock::now() + kWaitBound;
        while (rc == 0 && lookupsAfterLast.load() < 100) {
            if (Clock::now() > bound) {
                std::fprintf(stderr, "the reader stopped making progress (a deadlock?)\n");
                rc = 1;
            }
            std::this_thread::yield();
        }
        stop = true;
        reader.join();
        if (failures.load() != 0) {
            std::fprintf(stderr, "%llu of %llu lookups failed\n", (unsigned long long)failures.load(),
                         (unsigned long long)lookups.load());
            rc = 1;
        }
        CHILD_CHECK(lookups.load() > (uint64_t)kObjects);
        return rc;
    });
}

/// Prints the time of a lookup by the public libunwind, for the first function linked and for the newest, with 0,
/// 1,000, 5,000 and 20,000 further objects registered, and the time and slab bytes of a link on fresh pages.
///
/// It shows how far tier-1 objects slow down later lookups. It checks only that the links and the lookups succeed, and
/// sets no limit on a time. It uses JITLink on Linux x86-64 and RuntimeDyld elsewhere, and leaves `gLinker` so.
void testPublicUnwinderCost() {
    gLinker = eco::jit::JITLinkerKind::JITLink;
#if !(defined(__linux__) && defined(__x86_64__))
    gLinker = eco::jit::JITLinkerKind::RuntimeDyld;
#endif
    inChild([] {
        Elm::StackMap map;
        std::unique_ptr<eco::EcoJIT> jit = makeJit(1024ull << 20, map);
        CHILD_CHECK(jit);
        const std::string placeholder = "kXXXXXXXX";
        const std::string bytes = framedObject(placeholder);
        auto first = jit->linkObject(objectBuffer(renamed(bytes, placeholder, "leafyleaf"), "leafy"),
                                     {"leafyleaf"});
        CHILD_CHECK(!!first);
        const uint64_t leafy = symbolIn(*first, "leafyleaf");
        uint64_t newest = leafy;
        int linked = 0;
        const uint64_t usedAtStart = jit->codeSlab().usedBytes();
        double linkNs = 0;
        for (int target : {0, 1000, 5000, 20000}) {
            const auto l0 = Clock::now();
            for (; linked < target; ++linked) {
                const std::string name = nineChars(linked);
                auto object = jit->linkObject(objectBuffer(renamed(bytes, placeholder, name), name),
                                              {name}, LinkPlacement::FreshPages);
                if (!object) {
                    std::fprintf(stderr, "%s: %s\n", name.c_str(), llvm::toString(object.takeError()).c_str());
                    return 1;
                }
                newest = symbolIn(*object, name);
            }
            linkNs += nsSince(l0);
            constexpr int kLookups = 100000;
            uint64_t failed = 0;
            auto t0 = Clock::now();
            for (int k = 0; k < kLookups; ++k) failed += !publicUnwinderFinds(leafy);
            const double oldest = nsSince(t0) / kLookups;
            t0 = Clock::now();
            for (int k = 0; k < kLookups; ++k) failed += !publicUnwinderFinds(newest);
            const double newestNs = nsSince(t0) / kLookups;
            CHILD_CHECK(failed == 0);
            std::printf("    JitTier/PublicUnwinderCost (%s): %5d objects registered: lookup of the first "
                        "function %.0f ns, of the newest %.0f ns\n",
                        linkerName(), target, oldest, newestNs);
        }
        std::printf("    JitTier/PublicUnwinderCost (%s): %d FreshPages links of a one-function object: "
                    "%.1f us per link, %.0f slab bytes per link\n",
                    linkerName(), linked, linkNs / linked / 1000,
                    (double)(jit->codeSlab().usedBytes() - usedAtStart) / linked);
        std::fflush(stdout);
        return 0;
    });
}

// ---------------------------------------------------------------------------------------------
// A running program whose units are redirected
// ---------------------------------------------------------------------------------------------

/// The shape of the program in test/jit/tier_redirect.mlir. These numbers must equal those in gen_tier_redirect.py,
/// which writes that file and describes the program: the number of `f` functions, and as many `g`; the depth of a chain
/// of `f` calls, which has one frame more; the number of `h` functions, which call each other in a ring; and the depth
/// of that chain.
constexpr int kNF = 500, kDepth = 6, kNH = 3, kHDepth = 9;

/// What the probe and the driver of `redirectWhileRunning` share.
///
/// The *probe*, `ecoTierTestProbe`, runs on the program's thread, called from JIT code. The *driver* is the thread that
/// publishes. The members that change while both run are atomic, apart from the entries of `ranges`, which are written
/// before `rangeCount` counts them. The others are set before the program starts.
struct Redirect {
    /// The code range [lo, hi) of one published object.
    struct Range {
        uint32_t unit;
        int tier;
        uint64_t lo, hi;
    };
    /// The capacity of `ranges`. The program needs at most two entries for each of its 1,005 units, and the publication
    /// hook aborts if there are more than this.
    static constexpr size_t kMaxRanges = 4096;
    // The publication hook appends to `ranges`, one call at a time under the engine's link lock, and the probe reads
    // it.
    Range ranges[kMaxRanges];
    std::atomic<size_t> rangeCount{0};

    // The probe calls from each unit, by the tier of the calling body and by whether a collection follows, without the
    // calls at the hold point: the count is at [unit * 4 + tier * 2 + gc].
    std::unique_ptr<std::atomic<uint64_t>[]> hits;
    // The unit of each probe id. The id of `f<i>` is i and that of `h<j>` is kNF + j.
    std::vector<int32_t> unitOfId;
    uint32_t mainUnit = 0;

    // Faults that the probe found: a caller outside every published range, a caller in another unit than its id's, and
    // a chain of frame records that does not lead to main or has the wrong length.
    std::atomic<uint64_t> unknownPc{0}, wrongUnit{0}, brokenChain{0};
    // Probe calls before a collection; and, of those whose chain of frame records passed the check, the ones with
    // frames of both tiers on the stack, main's frame left out, and the ones with both bodies of one unit on it.
    std::atomic<uint64_t> gcWalks{0}, mixedWalks{0}, mixedSameUnit{0};
    // The hold point: the driver sets `holdWanted` to j, and the probe sets `holding` to j while it waits in `h<j>`. -1
    // means none.
    std::atomic<int> holdWanted{-1}, holding{-1};
    std::atomic<uint64_t> holdTimeouts{0};
    // Copies of `StackWalkStats` counts of the program's heap, taken when main returns; 0 in a build without
    // `ENABLE_GC_STATS`.
    std::atomic<uint64_t> checkedWalks{0}, resolverChecks{0}, publicLookups{0};
};
/// The state that the probe uses, because JIT code cannot pass it. Null until `redirectWhileRunning` sets it, and then
/// valid for the rest of the process.
Redirect *gRedirect = nullptr;

/// Returns the unit and the tier of the published object whose code range holds `pc`, or {-1, 0} if there is none.
/// `gRedirect` must be set. The search is linear and starts at the newest object.
std::pair<int32_t, int> classifyPc(uint64_t pc) {
    Redirect &r = *gRedirect;
    for (size_t k = r.rangeCount.load(std::memory_order_acquire); k-- > 0;)
        if (pc >= r.ranges[k].lo && pc < r.ranges[k].hi) return {(int32_t)r.ranges[k].unit, r.ranges[k].tier};
    return {-1, 0};
}

/// Checks and counts one call from the JIT code of tier_redirect.mlir, which calls it through its global `@probe_ptr`
/// on the program's thread. `id` names the calling function as `Redirect::unitOfId` does. `what` is 0 for a plain call,
/// 1 if the calling frame collects next, and 2 at the hold point of an `h` function.
///
/// The return address must lie in a published object, and that object must belong to the unit of `id`. At a hold point
/// that the driver has asked for, the call then waits until the driver withdraws the request, or gives up after 10
/// seconds and counts a timeout.
///
/// Before a collection the call also follows the frame records up to main. It checks that the chain has the length that
/// the program gives it and lies in published code, and counts the mixtures of tiers on it, main's frame left out. The
/// findings go to `gRedirect`. A call that fails a check only counts it, and the program goes on.
extern "C" void ecoTierTestProbe(int64_t id, int64_t what) {
    Redirect &r = *gRedirect;
    const uint64_t ret = reinterpret_cast<uint64_t>(__builtin_return_address(0));
    const auto [unit, tier] = classifyPc(ret);
    if (unit < 0) {
        r.unknownPc.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (id < 0 || id >= (int64_t)r.unitOfId.size() || r.unitOfId[id] != unit)
        r.wrongUnit.fetch_add(1, std::memory_order_relaxed);
    if (what == 2) {
        const int j = (int)(id - kNF);
        if (r.holdWanted.load() == j) {
            // Two frames of `h<j>` are on the stack here, with 9 and 6 levels still to go. The next call of it, with 3,
            // comes after the redirect and enters its tier-1 body, so both bodies are then on one stack.
            r.holding.store(j);
            const auto bound = Clock::now() + 10s;
            while (r.holdWanted.load() == j) {
                if (Clock::now() > bound) {
                    r.holdTimeouts.fetch_add(1);
                    break;
                }
                std::this_thread::yield();
            }
            r.holding.store(-1);
        }
        return;
    }
    r.hits[(size_t)unit * 4 + (size_t)tier * 2 + (what == 1)].fetch_add(1, std::memory_order_relaxed);
    if (what != 1) return;
    // JIT code keeps frame pointers at both tiers, so the frames can be found by their records.
    r.gcWalks.fetch_add(1, std::memory_order_relaxed);
    constexpr int kMaxFrames = 16;
    int32_t units[kMaxFrames];
    int tiers[kMaxFrames];
    int n = 0;
    units[n] = unit;
    tiers[n++] = tier;
    auto *frame = static_cast<uint64_t *>(__builtin_frame_address(0));
    const uint64_t start = reinterpret_cast<uint64_t>(frame);
    bool reachedMain = false;
    // `frame[0]` is the address of the caller's frame record, which holds the caller's saved frame pointer and then the
    // return address into the caller's own caller. An address that is not further out, is over 1 MiB away or is not
    // aligned to 16 bytes ends the walk.
    for (int k = 0; k < kMaxFrames && n < kMaxFrames; ++k) {
        auto *caller = reinterpret_cast<uint64_t *>(frame[0]);
        const uint64_t at = reinterpret_cast<uint64_t>(caller);
        if (at <= reinterpret_cast<uint64_t>(frame) || at - start > (1u << 20) || (at & 15) != 0) break;
        const auto [u, t] = classifyPc(caller[1]);
        if (u < 0) break;
        if ((uint32_t)u == r.mainUnit) {
            reachedMain = true;
            break;
        }
        units[n] = u;
        tiers[n++] = t;
        frame = caller;
    }
    const int expected = id < kNF ? kDepth + 1 : kHDepth + 1;
    if (!reachedMain || n != expected) {
        r.brokenChain.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    bool has0 = false, has1 = false, sameUnit = false;
    for (int a = 0; a < n; ++a) {
        (tiers[a] ? has1 : has0) = true;
        for (int b = 0; b < a; ++b) sameUnit |= units[a] == units[b] && tiers[a] != tiers[b];
    }
    if (has0 && has1) r.mixedWalks.fetch_add(1, std::memory_order_relaxed);
    if (sameUnit) r.mixedSameUnit.fetch_add(1, std::memory_order_relaxed);
}

/// Returns the contents of the file at `path`, or an empty string if it cannot be read.
std::string readFile(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

/// Registers the GC roots of the kernels that this binary links, for the calling thread's heap.
void registerKernelRootsForTest() {
    if (Eco_Kernel_register_all_gc_roots) Eco_Kernel_register_all_gc_roots();
    if (Eco_Kernel_Order_register_gc_roots) Eco_Kernel_Order_register_gc_roots();
}

/// Returns the number of units to redirect: the value of `ECO_JIT_TIER_ROUNDS`, or `fallback` if that is unset or does
/// not start with a number above 0. The program needs at least 4 (see `redirectWhileRunning`).
int tierRounds(int fallback) {
    const char *e = std::getenv("ECO_JIT_TIER_ROUNDS");
    if (!e || !*e) return fallback;
    const long v = std::strtol(e, nullptr, 10);
    return v > 0 ? (int)v : fallback;
}

/// Runs the program of test/jit/tier_redirect.mlir with a heap on a thread of its own, while a driver thread publishes
/// a tier-1 object of one unit after another. Returns an empty string if every check passed, or else what went wrong.
/// It must be called at most once in a process.
///
/// The program makes passes until the driver stops it. In each pass main calls every `f` and `h` function and compares
/// the results with their closed forms. An `f` function calls a chain of 6 others, whose last one builds a tuple, may
/// collect, may call a `g` function, and checks the tuple. The `h` functions call each other in a ring, so
/// that one of them is several times on one stack, and the last one always collects.
///
/// The driver takes the `f` and `g` units in an order shuffled with a fixed seed, with the `h` units at places 4, 11
/// and 18, and stops after `tierRounds(1000)` of the 1,003. It never takes the units of main or of `mk`, which builds
/// the tuples. In each round it waits until the unit runs at tier 0, for which it may first have to let the program
/// call a `g` function. It lowers the unit, publishes it, and checks that the slot holds the tier-1 body. An `h` unit
/// is published while the program waits inside one of its tier-0 frames. After the last round the program goes on until
/// each redirected `f` unit has collected in a tier-1 frame and both bodies of one unit were met on one stack, for at
/// most 10,000 passes or `kWaitBound`.
///
/// The checks are that:
///
/// - the plan has one unit for each function, and all rounds succeeded;
/// - main ran and counted no wrong tuple and no wrong result;
/// - the probe found no fault (see `ecoTierTestProbe`), and no hold timed out;
/// - a collection was made in a tier-1 frame, on a stack with frames of both tiers, main's frame left out, and on one
///   with both bodies of one unit. Only a redirected `h` unit can give the last, so a run of fewer than 4 rounds fails;
/// - in a build with `ENABLE_GC_STATS`, if `ECO_GC_WALK_CHECK` starts with `1`, at least one collection was checked by
///   a second walk with the public libunwind.
///
/// With `counted`, the run tiers with the detector that counts calls, at the largest threshold, so that tier-0 code
/// counts its entries but no unit should become hot by itself. The checks are then also that each redirected unit has
/// counted an entry and that the detector found no unit hot.
///
/// On another platform than Linux x86-64 it does nothing and returns an empty string.
std::string redirectWhileRunning(bool counted = false) {
#if !(defined(__linux__) && defined(__x86_64__))
    return "";
#else
    static Redirect r;
    gRedirect = &r;
    setenv("ECO_JIT_UNIT_MAX_OPS", "0", 1);
    eco::jit::LoadOptions o;
    o.optLevel = 0;
    o.speculate = eco::jit::SpeculatePolicy::Off;
    o.jitThreads = 2;
    o.engine.linker = gLinker;
    o.fatalPrefix = "JitTier: ";
    if (counted) {
        for (const char *v : {"ECO_RUN_TIER", "ECO_RUN_TIER_HOT_MS", "ECO_CALL_CENSUS"}) unsetenv(v);
        o.tier = eco::jit::TierPolicy::On;
        o.tierDetect = eco::jit::TierDetect::Count;
        o.tierHotCalls = eco::jit::kTierHotCallsMax;
    }
    o.publishHooks.push_back([](uint32_t unit, int tier, uint64_t lo, uint64_t hi) {
        const size_t k = r.rangeCount.load(std::memory_order_relaxed);
        if (k >= Redirect::kMaxRanges) std::abort();
        r.ranges[k] = {unit, tier, lo, hi};
        r.rangeCount.store(k + 1, std::memory_order_release);
    });
    eco::jit::installDefaultFatalHandlers("JitTier: ");
    const std::string text = readFile(std::string(REPO_ROOT) + "/test/jit/tier_redirect.mlir");
    if (text.empty()) return "cannot read test/jit/tier_redirect.mlir";
    auto loaded = eco::jit::loadProgram(llvm::MemoryBuffer::getMemBufferCopy(text, "tier-redirect"), o);
    if (!loaded) return "load: " + llvm::toString(loaded.takeError());
    static eco::jit::LinkedProgram linked;
    linked = std::move(*loaded);
    eco::jit::LazyEngine &e = *linked.engine;
    const eco::UnitPlan &plan = e.plan();
    if (counted && (!e.counterPage() || e.tierDetect() != eco::jit::TierDetect::Count))
        return "the engine did not take the counting detector (tiering off: " +
               std::string(eco::jit::tierOffName(e.tierOff())) + ")";

    const size_t expectedUnits = 2 * kNF + kNH + 2;   // f, g, h, mk, main
    if (plan.units.size() != expectedUnits)
        return "the plan has " + std::to_string(plan.units.size()) + " units, the fixture needs " +
               std::to_string(expectedUnits);
    std::vector<uint32_t> fUnits, gUnits, hUnits;
    r.unitOfId.assign(kNF + kNH, -1);
    for (int i = 0; i < kNF; ++i) {
        fUnits.push_back(unitOf(e, "f" + std::to_string(i)));
        gUnits.push_back(unitOf(e, "g" + std::to_string(i)));
        r.unitOfId[i] = (int32_t)fUnits.back();
    }
    for (int j = 0; j < kNH; ++j) {
        hUnits.push_back(unitOf(e, "h" + std::to_string(j)));
        r.unitOfId[kNF + j] = (int32_t)hUnits.back();
    }
    r.mainUnit = unitOf(e, "eco_main");
    r.hits = std::make_unique<std::atomic<uint64_t>[]>(plan.units.size() * 4);
    for (size_t k = 0; k < plan.units.size() * 4; ++k) r.hits[k].store(0);

    auto globals = e.jit().lookupAll({"enabled", "stop", "probe_ptr", "errors", "passes"});
    if (!globals) return "lookup: " + llvm::toString(globals.takeError());
    static std::atomic_ref<int64_t> enabled(*reinterpret_cast<int64_t *>((*globals)[0]));
    static std::atomic_ref<int64_t> stop(*reinterpret_cast<int64_t *>((*globals)[1]));
    static std::atomic_ref<int64_t> passes(*reinterpret_cast<int64_t *>((*globals)[4]));
    *reinterpret_cast<void (**)(int64_t, int64_t)>((*globals)[2]) = &ecoTierTestProbe;

    // The `h` units come early, so that a run cut short by `ECO_JIT_TIER_ROUNDS` still has one if it has 4 rounds.
    const int rounds = tierRounds(1000);
    const unsigned seed = 20261218;
    std::vector<uint32_t> order = fUnits;
    order.insert(order.end(), gUnits.begin(), gUnits.end());
    std::mt19937 rng(seed);
    std::shuffle(order.begin(), order.end(), rng);
    for (int j = 0; j < kNH; ++j)
        order.insert(order.begin() + std::min<size_t>(order.size(), (size_t)(3 + 7 * j)), hUnits[j]);
    if ((size_t)rounds < order.size()) order.resize((size_t)rounds);

    // What the driver thread did. The program's thread does not touch it, and it is read once the driver is joined.
    struct Driver {
        std::string error;
        int done = 0;
        std::vector<double> lowerNs, publishNs;
        uint64_t slabBefore = 0, slabAfter = 0;
        int64_t passesAtEnd = 0;
        double seconds = 0;
    };
    static Driver d;
    static std::thread driver;
    static std::vector<uint32_t> *orderPtr = nullptr;
    orderPtr = &order;
    static bool waitForCount = false;
    waitForCount = counted;
    static std::vector<uint32_t> *fUnitsPtr = nullptr, *hUnitsPtr = nullptr;
    fUnitsPtr = &fUnits;
    hUnitsPtr = &hUnits;

    auto drive = [] {
        eco::jit::LazyEngine &e = *linked.engine;
        const eco::UnitPlan &plan = e.plan();
        const auto t0 = Clock::now();
        // Waits until `done()` is true. At the bound it sets `d.error` and returns false.
        auto waitFor = [](const std::function<bool()> &done, const char *what) {
            const auto bound = Clock::now() + kWaitBound;
            while (!done()) {
                if (Clock::now() > bound) {
                    d.error = std::string("timed out waiting for ") + what;
                    return false;
                }
                std::this_thread::sleep_for(50us);
            }
            return true;
        };
        d.slabBefore = e.jit().codeSlab().usedBytes();
        std::vector<uint32_t> publishedF;
        for (uint32_t u : *orderPtr) {
            const std::vector<uint32_t> &members = plan.units[u].members;
            const std::string &name = plan.index.functions[members[0]].name;
            // `g<i>` is called only once `@enabled` is above i.
            if (name[0] == 'g') {
                const int64_t need = std::atoi(name.c_str() + 1) + 1;
                if (enabled.load() < need) enabled.store(need);
            }
            // `publishHot` refuses a unit that is not published at tier 0. With the counting detector, the unit must
            // have counted an entry too: the program's thread can be held up between publishing a unit and entering it,
            // and would then enter the tier-1 body first, which counts nothing.
            if (!waitFor(
                    [&] {
                        for (uint32_t m : members)
                            if (e.stubs()->slotValue(m) == e.stubs()->lazyEntryAddress(m)) return false;
                        return !waitForCount || e.counterPage()->read(u) != 0;
                    },
                    "a unit's first call"))
                break;
            std::string error;
            auto l0 = Clock::now();
            std::unique_ptr<eco::LoweredUnit> hot = lowerHot(e, u, error);
            d.lowerNs.push_back(nsSince(l0));
            if (!hot) {
                d.error = name + ": " + error;
                break;
            }
            const auto hAt = std::find(hUnitsPtr->begin(), hUnitsPtr->end(), u);
            const int holdAt = hAt == hUnitsPtr->end() ? -1 : (int)(hAt - hUnitsPtr->begin());
            if (holdAt >= 0) {
                r.holdWanted.store(holdAt);
                if (!waitFor([&] { return r.holding.load() == holdAt; }, "the mutator at the hold point")) break;
            }
            l0 = Clock::now();
            llvm::Error err = e.publishHot(u, std::move(*hot));
            d.publishNs.push_back(nsSince(l0));
            if (holdAt >= 0) r.holdWanted.store(-1);
            if (err) {
                d.error = name + ": publishHot: " + llvm::toString(std::move(err));
                break;
            }
            std::vector<std::string> hotNames;
            for (uint32_t m : members) hotNames.push_back(std::string("__eco_hot.") + plan.index.functions[m].name);
            auto at = e.jit().lookupAll(hotNames);
            if (!at) {
                d.error = name + ": " + llvm::toString(at.takeError());
                break;
            }
            for (size_t k = 0; k < members.size(); ++k)
                if (e.stubs()->slotValue(members[k]) != (*at)[k]) d.error = name + ": the slot does not hold the tier-1 body";
            if (!d.error.empty()) break;
            if (name[0] == 'f') publishedF.push_back(u);
            ++d.done;
        }
        d.slabAfter = e.jit().codeSlab().usedBytes();
        // A unit redirected late may not have been called since, so the program goes on until the evidence is there.
        if (d.error.empty()) {
            const int64_t passBound = passes.load() + 10000;
            const auto bound = Clock::now() + kWaitBound;
            for (;;) {
                size_t missing = 0;
                for (uint32_t u : publishedF) missing += r.hits[(size_t)u * 4 + 3].load() == 0;
                const bool sameUnitSeen = r.mixedSameUnit.load() > 0 || hUnitsPtr->empty();
                if (missing == 0 && sameUnitSeen) break;
                if (Clock::now() > bound || passes.load() > passBound) {
                    d.error = std::to_string(missing) + " f units never collected inside a tier-1 frame" +
                              (sameUnitSeen ? "" : "; no walk met both bodies of one unit");
                    break;
                }
                std::this_thread::sleep_for(200us);
            }
        }
        d.passesAtEnd = passes.load();
        d.seconds = nsSince(t0) / 1e9;
        r.holdWanted.store(-1);
        stop.store(1);
    };

    eco::ProgramHooks hooks;
    hooks.registerKernelGcRoots = &registerKernelRootsForTest;
    hooks.installStackMap = [](void *) { return linked.stackMapsComplete(); };
    hooks.initGlobals = linked.initGlobals;
    hooks.registerEffectManagers = &eco_register_all_effect_managers;
    static std::function<void()> driveFn;
    driveFn = drive;
    hooks.beforeMain = [](void *) {
        linked.engine->markMainStarted();
        driver = std::thread([] { driveFn(); });
        return true;
    };
    hooks.callMain = [](void *, int64_t *v) {
        *v = linked.entry();
#if ENABLE_GC_STATS
        // The heap, and its statistics with it, is gone once `runProgram` returns.
        if (Elm::ThreadLocalHeap *heap = Elm::Allocator::instance().getCurrentThreadHeap()) {
            const auto &walk = heap->getStats().stack_walk;
            r.checkedWalks.store(walk.checked_walks);
            r.resolverChecks.store(walk.resolver_checks);
            r.publicLookups.store(walk.public_lookups);
        }
#endif
        return true;
    };
    hooks.newThread = true;
    hooks.honourExitMajorGc = false;
    const eco::ProgramResult pr = eco::runProgram(hooks);
    if (driver.joinable()) driver.join();
    linked.finishForExit();

    auto stat = [](std::vector<double> v, double &mean, double &median, double &max) {
        mean = median = max = 0;
        if (v.empty()) return;
        std::sort(v.begin(), v.end());
        for (double x : v) mean += x;
        mean /= (double)v.size();
        median = v[v.size() / 2];
        max = v.back();
    };
    double lm, lmed, lmax, pm, pmed, pmax;
    stat(d.lowerNs, lm, lmed, lmax);
    stat(d.publishNs, pm, pmed, pmax);
    uint64_t tier1Hits = 0, tier1Gc = 0, tier0Hits = 0;
    for (size_t u = 0; u < plan.units.size(); ++u) {
        tier0Hits += r.hits[u * 4].load() + r.hits[u * 4 + 1].load();
        tier1Hits += r.hits[u * 4 + 2].load() + r.hits[u * 4 + 3].load();
        tier1Gc += r.hits[u * 4 + 3].load();
    }
    const bool walkCheck = std::getenv("ECO_GC_WALK_CHECK") && *std::getenv("ECO_GC_WALK_CHECK") == '1';
    std::printf("    JitTier/RedirectWhileRunning (%s): seed %u, %d of %zu rounds in %.2f s, %lld passes; "
                "walk check %s, heap config %s\n"
                "      publishHot per object: mean %.1f us, median %.1f us, max %.1f us; tier-1 lowering: "
                "mean %.2f ms, median %.2f ms, max %.2f ms\n"
                "      slab: %.0f bytes per tier-1 object (%llu bytes for %d objects)\n"
                "      probe hits tier-0 %llu, tier-1 %llu (with a collection %llu); walks with a collection %llu, "
                "mixed %llu, mixed within one unit %llu\n"
                "      public libunwind: %llu whole-stack check walks at collections, %llu check walks at resolver "
                "entries, %llu fast-walk steps of a frame without a record\n",
                linkerName(), seed, d.done, order.size(), d.seconds, (long long)d.passesAtEnd,
                walkCheck ? "on" : "off", std::getenv("ECO_HEAP_CONFIG") ? std::getenv("ECO_HEAP_CONFIG") : "default",
                pm / 1e3, pmed / 1e3, pmax / 1e3, lm / 1e6, lmed / 1e6, lmax / 1e6,
                d.done ? (double)(d.slabAfter - d.slabBefore) / d.done : 0.0,
                (unsigned long long)(d.slabAfter - d.slabBefore), d.done, (unsigned long long)tier0Hits,
                (unsigned long long)tier1Hits, (unsigned long long)tier1Gc, (unsigned long long)r.gcWalks.load(),
                (unsigned long long)r.mixedWalks.load(), (unsigned long long)r.mixedSameUnit.load(),
                (unsigned long long)r.checkedWalks.load(), (unsigned long long)r.resolverChecks.load(),
                (unsigned long long)r.publicLookups.load());
    std::fflush(stdout);

    if (!d.error.empty()) return d.error;
    if (pr.status != eco::ProgramStatus::Ran) return "the program did not run";
    if (pr.mainValue != 0) return "main returned " + std::to_string(pr.mainValue) + " errors (wrong tuples or results)";
    if (d.done != (int)order.size()) return "only " + std::to_string(d.done) + " rounds ran";
    if (r.unknownPc.load() || r.wrongUnit.load() || r.brokenChain.load())
        return "the probe was called from code no publication hook reported (" + std::to_string(r.unknownPc.load()) +
               "), from another unit than its id's (" + std::to_string(r.wrongUnit.load()) +
               "), or met a broken frame chain (" + std::to_string(r.brokenChain.load()) + ")";
    if (r.holdTimeouts.load()) return "the hold point timed out";
    if (tier1Gc == 0) return "no collection ran inside a tier-1 frame";
    if (r.mixedWalks.load() == 0) return "no walk met tier-0 frames below tier-1 frames";
    if (r.mixedSameUnit.load() == 0) return "no walk met both bodies of one unit";
    if (counted) {
        uint64_t zero = 0, total = 0;
        for (uint32_t u : order) {
            const uint64_t c = e.counterPage()->read(u);
            zero += c == 0;
            total += c;
        }
        std::printf("      counters: %llu entries counted in the %zu redirected units\n",
                    (unsigned long long)total, order.size());
        if (zero != 0) return std::to_string(zero) + " redirected units counted no entry";
        if (e.tierUnitsOver() != 0) return "the detector found a unit hot below the largest threshold";
    }
#if ENABLE_GC_STATS
    // In check mode each walk of the stack by frame records is repeated with the public libunwind, which looks up the
    // unwind data that the driver's links register meanwhile. `public_lookups` would not show this: it counts only
    // steps that the frame-record walk makes with that library.
    if (walkCheck && r.checkedWalks.load() == 0) return "the walk check walked no stack with the public libunwind";
#endif
    return "";
#endif
}

/// Fails with the text of `redirectWhileRunning` if a run linked with RuntimeDyld goes wrong.
void testRedirectWhileRunningRtDyld() {
    gLinker = eco::jit::JITLinkerKind::RuntimeDyld;
    if (std::string error = redirectWhileRunning(); !error.empty()) TEST_FAIL(error);
}

/// Fails with the text of `redirectWhileRunning` if a run linked with JITLink goes wrong.
void testRedirectWhileRunningJitLink() {
    gLinker = eco::jit::JITLinkerKind::JITLink;
    if (std::string error = redirectWhileRunning(); !error.empty()) TEST_FAIL(error);
}

/// Fails with the text of `redirectWhileRunning` if a run linked with RuntimeDyld, with counting tier-0 code, goes
/// wrong.
void testRedirectWithCountersRtDyld() {
    gLinker = eco::jit::JITLinkerKind::RuntimeDyld;
    if (std::string error = redirectWhileRunning(true); !error.empty()) TEST_FAIL(error);
}

/// Fails with the text of `redirectWhileRunning` if a run linked with JITLink, with counting tier-0 code, goes wrong.
void testRedirectWithCountersJitLink() {
    gLinker = eco::jit::JITLinkerKind::JITLink;
    if (std::string error = redirectWhileRunning(true); !error.empty()) TEST_FAIL(error);
}

#endif   // !_WIN32

}  // namespace

void registerJitTierTests(Testing::TestSuite &suite) {
#if !defined(_WIN32)   // forks a child (ForkedChild.hpp): POSIX only
    suite.add(Testing::TestCase("JitTier/PackedLinkFaultsRunningCode", testPackedLinkFaultsRunningCode));
    suite.add(Testing::TestCase("JitTier/FreshPagesKeepCodeRunning", testFreshPagesKeepCodeRunning));
    suite.add(Testing::TestCase("JitTier/FreshPagesProtocol", testFreshPagesProtocol));
    suite.add(Testing::TestCase("JitTier/LinkFreshWhileRunning", [] { onEachLinker(testLinkFreshWhileRunning); }));
    suite.add(Testing::TestCase("JitTier/FreshRefusesInitArray", [] { onEachLinker(testFreshRefusesInitArray); }));
    suite.add(Testing::TestCase("JitTier/CoreSync", testCoreSync));
    suite.add(Testing::TestCase("JitTier/LedgerRelower", testLedgerRelower));
#if defined(__linux__) && defined(__x86_64__)   // publishHot refuses elsewhere (HotPublication::Platform)
    suite.add(Testing::TestCase("JitTier/PublishHotBasic", [] { onEachLinker(testPublishHotBasic); }));
    suite.add(Testing::TestCase("JitTier/PublishHotRefusals", [] { onEachLinker(testPublishHotRefusals); }));
    suite.add(Testing::TestCase("JitTier/PublishHotNeedsNoPark", [] { onEachLinker(testPublishHotNeedsNoPark); }));
#endif
    suite.add(Testing::TestCase("JitTier/PublicUnwinderConcurrent",
                                [] { onEachLinker(testPublicUnwinderConcurrent); }));
    suite.add(Testing::TestCase("JitTier/PublicUnwinderCost", testPublicUnwinderCost));
#else
    (void)suite;
#endif
}

void registerJitTierRunTests(IsolatedTestRunner::IsolatedTestCaseSuite &suite) {
#if defined(__linux__) && defined(__x86_64__)
    suite.add(Testing::TestCase("JitTier/RedirectWhileRunning (RuntimeDyld)", testRedirectWhileRunningRtDyld));
    suite.add(Testing::TestCase("JitTier/RedirectWhileRunning (JITLink)", testRedirectWhileRunningJitLink));
    // The same with tier-0 code that counts its entries.
    suite.add(Testing::TestCase("JitCount/RedirectWithCounters (RuntimeDyld)", testRedirectWithCountersRtDyld));
    suite.add(Testing::TestCase("JitCount/RedirectWithCounters (JITLink)", testRedirectWithCountersJitLink));
#else
    (void)suite;
#endif
}
