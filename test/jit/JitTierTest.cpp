// Publication while the mutator runs (plans/eco-run-tiering-03-concurrent-publication.md,
// HEAP_105): JitTier/*. A tier-up links a second object of a published unit on fresh pages of the
// code slab and redirects the unit's slots while the one thread that runs JIT code keeps running
// and may be walking its stack in a collection. The cases below go from the bottom up: the slab's
// two link placements under a thread that executes the code already there (with the packed
// placement as the control that must fault), the same through `EcoJIT::linkObject` on both
// linkers, the cross-core barrier, `LazyEngine::publishHot` and its refusals, the public
// libunwind beside registrations, and last a program that runs, collects and resolves while
// another thread publishes a tier-1 object of every one of its units.
//
// Every case that links runs in a forked child (ForkedChild.hpp): one engine per process, and
// the controls end in a signal. JitTier/RedirectWhileRunning needs a heap, so it runs in a
// spawned process of its own (the JitTierRun suite, IsolatedTestRunner.hpp). No case asserts a
// time: where a thread has to be observed running, the other side waits for it (bounded only so
// that a broken build fails instead of hanging). The numbers the cases print are for the
// developer. See JitTests.hpp.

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
// As EcoRunner declares them: weak, so the address is null where a kernel is not linked.
extern "C" __attribute__((weak)) void Eco_Kernel_register_all_gc_roots();
extern "C" __attribute__((weak)) void Eco_Kernel_Order_register_gc_roots();
#endif

namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using eco::jit::LinkPlacement;
using JitTestSupport::objectBuffer;

#define CHILD_CHECK(cond)                                                                      \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::fprintf(stderr, "check failed: %s (line %d)\n", #cond, __LINE__);            \
            return 1;                                                                          \
        }                                                                                      \
    } while (0)

#if !defined(_WIN32)   // every case forks or spawns a child: POSIX only

// The bound of every wait for another thread. Reaching it fails the case; no case passes or
// fails by how long something took below it.
constexpr auto kWaitBound = 60s;

// Runs `scenario` in a forked child and fails with its stderr when it does not exit 0.
void inChild(const std::function<int()> &scenario) {
    ForkedChild::ChildResult r = ForkedChild::runInChild(scenario);
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("child failed (status " + std::to_string(r.status) + "): " + r.stderrText);
}

// Runs `scenario` in a forked child as a control: it is expected to die by SIGSEGV or SIGBUS, which
// shows that the hazard a case guards against is real on this machine.
//
// The fault needs timing no test can force: the other thread must run code on a page while a link
// has that page writable, which takes a second CPU or a preemption inside that window. A child
// that ends normally therefore means only that the control was not observed (a host with one CPU,
// or a heavily loaded one); the case says so and passes. The deterministic control for the same
// hazard is the packed half of FreshPagesProtocol. A child that ends any other way fails the case.
void faultControl(const char *what, const std::function<int()> &scenario) {
    ForkedChild::ChildResult r = ForkedChild::runInChild([&] {
        // The fault is the expected outcome: no handler, no core file.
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

// The linker the current case runs on: a per-linker case runs once with each.
eco::jit::JITLinkerKind gLinker = eco::jit::JITLinkerKind::RuntimeDyld;
const char *linkerName() {
    return gLinker == eco::jit::JITLinkerKind::JITLink ? "jitlink" : "rtdyld";
}
void onEachLinker(void (*test)()) {
    gLinker = eco::jit::JITLinkerKind::RuntimeDyld;
    test();
#if defined(__linux__) && defined(__x86_64__)
    gLinker = eco::jit::JITLinkerKind::JITLink;
    test();
#endif
}

// The number of mappings of the process (lines of /proc/self/maps); 0 where there is no such file.
size_t mappingCount() {
    std::ifstream in("/proc/self/maps");
    size_t n = 0;
    for (std::string line; std::getline(in, line);) ++n;
    return n;
}

double nsSince(Clock::time_point t0) {
    return std::chrono::duration<double, std::nano>(Clock::now() - t0).count();
}

// ---------------------------------------------------------------------------------------------
// The slab's placements under a running thread (Step 2; W1)
// ---------------------------------------------------------------------------------------------

// A thread calls the functions published so far while the main thread links 10,000 more, one
// 16-byte function per link, with `placement`. Each function is `ret` and padding. The caller
// spends most of its sweeps on the newest functions, the ones on the page a packed link makes
// writable, and sweeps all of them now and then. Returns 0 once every function was called after
// the last link; under the packed placement the caller faults before that.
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
    // Every function called at least once: wait for two sweeps of all of them.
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
        // Fresh code pages end up read-execute next to each other, so they merge into one
        // mapping: the number of mappings does not grow with the links.
        if (mapsBefore != 0 && mapsAfter > mapsBefore + 8) {
            std::fprintf(stderr, "the mappings grew from %zu to %zu over %d links\n", mapsBefore,
                         mapsAfter, kLinks);
            rc = 1;
        }
        // One page per link, and nothing else.
        CHILD_CHECK(slab.usedBytes() <= (uint64_t)kLinks * 4096);
        CHILD_CHECK(slab.usedBytes() > (uint64_t)(kLinks - 1) * 4096);
    }
    return rc;
}

// PackedLinkFaultsRunningCode: the hazard HEAP_102 states is real, and this machine shows it when
// the caller gets to run during a link's writable window (`faultControl`).
void testPackedLinkFaultsRunningCode() {
    faultControl("packed links under a caller", [] { return slabLinksUnderCaller(LinkPlacement::Packed); });
}

// FreshPagesKeepCodeRunning: with FreshPages the caller never faults, every function runs, and
// the mappings do not grow.
void testFreshPagesKeepCodeRunning() {
    inChild([] { return slabLinksUnderCaller(LinkPlacement::FreshPages); });
}

// FreshPagesProtocol: the page-level record of the same thing, single-threaded and exact
// (`CodeSlab::trackPages`). Under FreshPages no page that holds finished code ever becomes
// writable and no page that holds data ever becomes executable, across links with code and data
// of many sizes; under Packed the first is violated (the control).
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
// The same through EcoJIT::linkObject, both linkers (Step 3; W1, W2, W4)
// ---------------------------------------------------------------------------------------------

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

// The address of `name` in `object`, or 0.
uint64_t symbolIn(const eco::jit::JitObject &object, const std::string &name) {
    for (const eco::jit::JitSymbol &s : object.symbols)
        if (s.name == name) return s.address;
    return 0;
}

// An object defining `i64 @<name>(i64 %x)`, which returns x + `add` after a loop of 64 additions
// that the optimiser is not asked to remove (the callers compile at -O0).
std::string adderObject(const std::string &name, int64_t add) {
    std::string ir = "define i64 @" + name + "(i64 %x) uwtable {\nentry:\n  br label %loop\n"
                     "loop:\n  %i = phi i64 [ 0, %entry ], [ %i1, %loop ]\n"
                     "  %a = phi i64 [ %x, %entry ], [ %a1, %loop ]\n"
                     "  %a1 = add i64 %a, 1\n  %i1 = add i64 %i, 1\n"
                     "  %more = icmp slt i64 %i1, 64\n  br i1 %more, label %loop, label %out\n"
                     "out:\n  %r = add i64 %a1, " + std::to_string(add - 64) + "\n  ret i64 %r\n}\n";
    return JitTestSupport::compileIR(ir, 0);
}

// Object 0 (`spin`) is linked packed; then a thread calls it and every `k<j>` published so far,
// checking each value, while the main thread links 500 more objects with `placement`.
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
    // The objects are compiled first, so that the linking loop does nothing but link.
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
            // Its code starts on a page of its own.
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

// LinkFreshWhileRunning: FreshPages links through either linker never disturb running code. The
// packed control faults where the machine lets it (`faultControl`).
void testLinkFreshWhileRunning() {
    inChild([] { return linksUnderCaller(LinkPlacement::FreshPages); });
    faultControl("packed linkObject under a caller", [] { return linksUnderCaller(LinkPlacement::Packed); });
}

// An object with one function and an initialiser in `.init_array`, as a unit with the call census
// has (`unitCodegenOptions`).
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

// FreshRefusesInitArray: an object with initialisers is refused under FreshPages, before the
// link window opens, and accepted under Packed. A full slab is refused with one page less room.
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
        // slabNeed: the bound of a FreshPages link is one page above the packed one.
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
// CoreSync (Step 5)
// ---------------------------------------------------------------------------------------------

// CoreSync: where the kernel has membarrier SYNC_CORE the process registers and the barrier
// returns, 10,000 times; elsewhere registration fails and the case says so. The unwinder flag is
// the configure-time result.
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
            // Other threads run meanwhile, so that the barrier has cores to reach.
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
// The GC-leaf ledger's relower rule
// ---------------------------------------------------------------------------------------------

// LedgerRelower: a tier-1 report that leaves unstamped a function its tier-0 report stamped is
// refused (a unit linked since may call it without a safepoint); a tier-1 report commits its leaf
// declarations only, so a stamp only tier 1 has is never relied on.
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
    // Tier 1 stamps k, which tier 0 did not: accepted, and not recorded.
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
    // Its leaf declaration of a function not yet defined was recorded.
    laterUnstamped.allDefs = {"later"};
    llvm::Error pending = ledger.check(laterUnstamped);
    if (!pending) TEST_FAIL("the tier-1 report's leaf declaration was not recorded");
    llvm::consumeError(std::move(pending));
}

// ---------------------------------------------------------------------------------------------
// publishHot (Step 7; W12)
// ---------------------------------------------------------------------------------------------

// main calls @step n times in a loop; @step counts its calls in @count and returns x + 3, so main
// returns 3 * n. With ECO_JIT_UNIT_MAX_OPS=0 @step is a unit of its own, linked on its first call.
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

// A function with a vector parameter: its unit is pinned (JitLazyTest's kPinned).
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

eco::jit::LoadOptions tierLoadOptions() {
    setenv("ECO_JIT_UNIT_MAX_OPS", "0", 1);
    eco::jit::LoadOptions o;
    o.optLevel = 0;
    o.speculate = eco::jit::SpeculatePolicy::Off;
    o.engine.linker = gLinker;
    o.fatalPrefix = "JitTier: ";
    return o;
}

// The unit of the function `name` in `e`'s plan.
uint32_t unitOf(const eco::jit::LazyEngine &e, const std::string &name) {
    return e.plan().index.functions[e.plan().index.byName.lookup(name)].unit;
}

// The tier-1 lowering of unit `u`: the unit's module as the engine builds it (the base facts),
// lowered with `hotUnitRequestFor`. Fills `error` and returns null on a failure.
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

// Calls `e.publishHot(u, lowered)` on a second thread, as a tier link runs, and returns its
// error text (empty on success).
std::string publishHotOnThread(eco::jit::LazyEngine &e, uint32_t u, eco::LoweredUnit lowered) {
    std::string text;
    std::thread t([&] {
        if (llvm::Error err = e.publishHot(u, std::move(lowered)))
            text = llvm::toString(std::move(err));
    });
    t.join();
    return text;
}

// Every slot value of `e`'s functions.
std::vector<uint64_t> allSlots(const eco::jit::LazyEngine &e) {
    std::vector<uint64_t> v;
    for (uint32_t i = 0; i < e.plan().index.functions.size(); ++i) v.push_back(e.stubs()->slotValue(i));
    return v;
}

/**
 * Records the names of the objects linked.
 */
struct NameListener : eco::jit::JitObjectListener {
    std::vector<std::string> names;
    void objectLinked(const eco::jit::JitObject &o) override { names.push_back(o.name); }
};

// PublishHotBasic: after a run, the tier-1 object of @step's unit is published from a second
// thread with no MutatorParked scope. The slot then holds `__eco_hot.step`, the hook saw the
// object with tier 1 before the slot changed, the listeners saw `eco-hot-step`, and a second run
// through the tier-1 body gives the same value.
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
        CHILD_CHECK((*hotAt)[1] == tier0);                         // tier 0 stays defined
        CHILD_CHECK(e.stubs()->slotValue(stepIndex) == (*hotAt)[0]);
        CHILD_CHECK(seen.size() == hooksBefore + 1);
        const Seen &s = seen.back();
        CHILD_CHECK(s.unit == u && s.tier == 1);
        CHILD_CHECK(s.lo <= (*hotAt)[0] && (*hotAt)[0] < s.hi);
        CHILD_CHECK(s.lo % 4096 == 0);                              // fresh pages
        CHILD_CHECK(s.slotThen == tier0);                           // the hook ran before the store
        CHILD_CHECK(std::count(listener.names.begin(), listener.names.end(), "eco-hot-step") == 1);
        CHILD_CHECK(e.jit().codeSlab().usedBytes() > usedBefore);
        CHILD_CHECK(p->entry() == 3000);
        auto countAt = e.jit().lookupAll({"count"});
        CHILD_CHECK(!!countAt);
        CHILD_CHECK(*reinterpret_cast<int64_t *>((*countAt)[0]) == 2000);
        return 0;
    });
}

// Checks that `text` is a refusal naming `reason`, and that no slot changed.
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

// PublishHotRefusals: every refusal returns an error naming its reason, changes no slot, and
// neither aborts nor ends the run; after them all the real object is still published.
void testPublishHotRefusals() {
    // Before start() returned; the data unit; an unknown unit; an unpublished unit; then every
    // shape of a bad lowering; then the same unit twice.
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
        // Not published yet: main has not called @step.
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
            // A tier-0 lowering: bodies named __eco_body.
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
            // The GC-leaf ledger, by whichever stamps this program's tier-0 lowerings have: a
            // leaf declaration of a function whose committed owner is unstamped, and a tier-1
            // body that lost the stamp its tier-0 body has. At least one of the two applies.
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
            // An object with an initialiser: refused by the link, before its window opens.
            eco::LoweredUnit l = fresh();
            l.object = objectBuffer(initArrayObject("__eco_hot.step"), "eco-hot-step");
            const uint64_t used = e.jit().codeSlab().usedBytes();
            rc |= expectRefusal(publishHotOnThread(e, u, std::move(l)), ".init_array", e, slots);
            CHILD_CHECK(e.jit().codeSlab().usedBytes() == used);
        }
        {
            // Not an object at all.
            eco::LoweredUnit l = fresh();
            l.object = llvm::MemoryBuffer::getMemBufferCopy("not an object", "eco-hot-step");
            rc |= expectRefusal(publishHotOnThread(e, u, std::move(l)), "not an object file", e, slots);
        }
        CHILD_CHECK(rc == 0);
        // After every refusal the real object still publishes, once.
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
    // A pinned unit.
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
        // The refusal comes before the lowering is looked at.
        CHILD_CHECK(expectRefusal(publishHotOnThread(e, u, eco::LoweredUnit{}), "pinned", e, slots) == 0);
        return 0;
    });
    // The slab's reserve: a link that would leave less than kTierSlabReserve free.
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
        // Leave the reserve and one page: less than any object's bound above it.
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

// PublishHotNeedsNoPark: the contrast of JitLazy/LinkNeedsParkedMutator. The same call shape
// (a link after the load, on the test thread, with no MutatorParked scope) aborts through
// linkAndPublish and succeeds through publishHot with a hot lowering.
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
// The public libunwind beside registrations (Step 9; W5)
// ---------------------------------------------------------------------------------------------

// An object defining `i64 @<name>(i64)` with a frame and an FDE. `name` must be 9 characters:
// `renamed` writes another name of that length over it.
std::string framedObject(const std::string &name) {
    return JitTestSupport::compileIR("declare void @llvm.donothing()\n"
                                     "define i64 @" + name + "(i64 %x) uwtable {\n"
                                     "  %slot = alloca i64\n  store volatile i64 %x, ptr %slot\n"
                                     "  %v = load volatile i64, ptr %slot\n  %r = add i64 %v, 1\n"
                                     "  ret i64 %r\n}\n",
                                     0);
}

// `object` with every occurrence of the 9-character symbol name `from` replaced by `to`: the same
// object under another name, without compiling it again.
std::string renamed(std::string object, const std::string &from, const std::string &to) {
    for (size_t at = object.find(from); at != std::string::npos; at = object.find(from, at + to.size()))
        object.replace(at, from.size(), to);
    return object;
}

std::string nineChars(int j) {
    char name[16];
    std::snprintf(name, sizeof name, "k%08d", j);
    return name;
}

// Whether the public libunwind finds unwind information for a pc inside the function at
// `function`: a cursor seeded as the GC walk's public step seeds one, then the lookup.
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

// PublicUnwinderConcurrent: while the main thread links 2,000 objects on fresh pages, each
// registering an FDE, another thread looks up the first object's function, the newest object's
// function and a middle one, over and over. A function linked before the lookup is always found.
// (A regression check: the lock's proof is check-public-unwind.)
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
        CHILD_CHECK(lookups.load() > (uint64_t)kObjects);   // the reader ran beside the links
        return rc;
    });
}

// PublicUnwinderCost: a characterisation, with no bar (step 09 sets one). The FDE cache is
// searched linearly, so every registered tier object lengthens later lookups: prints the time of
// a lookup of the first function and of the newest one with 0, 1,000, 5,000 and 20,000 further
// objects registered. Asserts only that every lookup succeeds.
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
// RedirectWhileRunning (Step 8; W1-W11)
// ---------------------------------------------------------------------------------------------

// The shape of test/jit/tier_redirect.mlir (gen_tier_redirect.py).
constexpr int kNF = 500, kDepth = 6, kNH = 3, kHDepth = 9;

/**
 * What the probe and the driver share. The probe runs on the mutator, called from JIT code; the
 * driver is the thread that publishes. Everything both touch is atomic.
 */
struct Redirect {
    struct Range {
        uint32_t unit;
        int tier;
        uint64_t lo, hi;
    };
    // The code range of every object published, appended by the publication hook (one writer at
    // a time: the hook runs under the link lock) and read by the probe.
    static constexpr size_t kMaxRanges = 4096;
    Range ranges[kMaxRanges];
    std::atomic<size_t> rangeCount{0};

    // Per unit: probe calls from its tier-0 and tier-1 body, without and with a collection.
    std::unique_ptr<std::atomic<uint64_t>[]> hits;   // [unit * 4 + tier * 2 + gc]
    std::vector<int32_t> unitOfId;                   // f<i>: i; h<j>: kNF + j
    uint32_t mainUnit = 0;

    std::atomic<uint64_t> unknownPc{0}, wrongUnit{0}, brokenChain{0};
    std::atomic<uint64_t> gcWalks{0}, mixedWalks{0}, mixedSameUnit{0};
    // The hold point: the driver asks for h<j>, the probe says when it holds there.
    std::atomic<int> holdWanted{-1}, holding{-1};
    std::atomic<uint64_t> holdTimeouts{0};
    // From the mutator's walk statistics (builds with ENABLE_GC_STATS): collections whose stack was
    // also walked by the public libunwind alone (check mode), check walks at resolver entries, and
    // single public-libunwind steps the fast walk made over a JIT frame without a record.
    std::atomic<uint64_t> checkedWalks{0}, resolverChecks{0}, publicLookups{0};
};
Redirect *gRedirect = nullptr;

// The unit and tier of the published object whose code holds `pc`: {-1, 0} for none. Newest
// first: a lookup right after a tier-1 publication finds it at once.
std::pair<int32_t, int> classifyPc(uint64_t pc) {
    Redirect &r = *gRedirect;
    for (size_t k = r.rangeCount.load(std::memory_order_acquire); k-- > 0;)
        if (pc >= r.ranges[k].lo && pc < r.ranges[k].hi) return {(int32_t)r.ranges[k].unit, r.ranges[k].tier};
    return {-1, 0};
}

// The probe JIT code calls through @probe_ptr: probe(id, what), what 0 plain, 1 a collection
// follows in the calling frame, 2 the hold point of h<id - kNF>.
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
            // The mutator stays here, inside a frame of h<j>'s tier-0 body with another frame of
            // it further out, until the driver has redirected h<j>.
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
    // A collection follows: classify every Elm frame the walk will meet, by following the frame
    // records (JIT code keeps them at both tiers, CGEN_073) up to main.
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
    // frame[0] is the caller's frame record: [saved fp, return address into its caller].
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

std::string readFile(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void registerKernelRootsForTest() {
    if (Eco_Kernel_register_all_gc_roots) Eco_Kernel_register_all_gc_roots();
    if (Eco_Kernel_Order_register_gc_roots) Eco_Kernel_Order_register_gc_roots();
}

// The number of redirect rounds: ECO_JIT_TIER_ROUNDS, read only here, else `fallback`.
int tierRounds(int fallback) {
    const char *e = std::getenv("ECO_JIT_TIER_ROUNDS");
    if (!e || !*e) return fallback;
    const long v = std::strtol(e, nullptr, 10);
    return v > 0 ? (int)v : fallback;
}

// Runs test/jit/tier_redirect.mlir with a heap on a program thread while a driver thread
// publishes a tier-1 object of one unit per round. Returns an empty string, or what went wrong.
// `counted`: the same with tiering on under the counting detector at the largest threshold
// (CGEN_108), so every tier-0 body counts its entries while its unit is redirected and the
// detector itself never tiers anything; the tier-0 code must then have counted.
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

    // One unit per function, as the fixture needs (the generator's premise).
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

    // The order of the rounds: the f and g units shuffled, with the three h units spread over
    // the first rounds so that every run, however short, redirects a unit held on the stack.
    const int rounds = tierRounds(1000);
    const unsigned seed = 20261218;
    std::vector<uint32_t> order = fUnits;
    order.insert(order.end(), gUnits.begin(), gUnits.end());
    std::mt19937 rng(seed);
    std::shuffle(order.begin(), order.end(), rng);
    for (int j = 0; j < kNH; ++j)
        order.insert(order.begin() + std::min<size_t>(order.size(), (size_t)(3 + 7 * j)), hUnits[j]);
    if ((size_t)rounds < order.size()) order.resize((size_t)rounds);

    /**
     * What the driver thread did.
     */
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
    static std::vector<uint32_t> *fUnitsPtr = nullptr, *hUnitsPtr = nullptr;
    fUnitsPtr = &fUnits;
    hUnitsPtr = &hUnits;

    auto drive = [] {
        eco::jit::LazyEngine &e = *linked.engine;
        const eco::UnitPlan &plan = e.plan();
        const auto t0 = Clock::now();
        // Waits until `done()`; false (with `d.error`) at the bound.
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
            // A g unit is first called once @enabled is above its index.
            if (name[0] == 'g') {
                const int64_t need = std::atoi(name.c_str() + 1) + 1;
                if (enabled.load() < need) enabled.store(need);
            }
            // Tier 0 first: every member's slot has left its lazy entry.
            if (!waitFor(
                    [&] {
                        for (uint32_t m : members)
                            if (e.stubs()->slotValue(m) == e.stubs()->lazyEntryAddress(m)) return false;
                        return true;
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
            // An h unit is redirected while the mutator holds inside one of its tier-0 frames.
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
        // Keep main running until every f unit published hot has collected inside a tier-1
        // frame, and a walk has met both bodies of one unit.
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
        // On the mutator, while its heap exists: how often its walks used the public libunwind.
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
        // Every redirected unit ran counted tier-0 code first, and the detector tiered nothing.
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
    // In check mode every collection also walks the whole stack with the public libunwind, which
    // holds the JIT's unwind data: that is the reader beside the driver's registrations. (The
    // statistics' `public_lookups` counts something narrower, the fast walk's single steps over a
    // JIT frame without a record; this program has no such frame at a collection.)
    if (walkCheck && r.checkedWalks.load() == 0) return "the walk check walked no stack with the public libunwind";
#endif
    return "";
#endif
}

void testRedirectWhileRunningRtDyld() {
    gLinker = eco::jit::JITLinkerKind::RuntimeDyld;
    if (std::string error = redirectWhileRunning(); !error.empty()) TEST_FAIL(error);
}

void testRedirectWhileRunningJitLink() {
    gLinker = eco::jit::JITLinkerKind::JITLink;
    if (std::string error = redirectWhileRunning(); !error.empty()) TEST_FAIL(error);
}

void testRedirectWithCountersRtDyld() {
    gLinker = eco::jit::JITLinkerKind::RuntimeDyld;
    if (std::string error = redirectWhileRunning(true); !error.empty()) TEST_FAIL(error);
}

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
    // The same with counted tier-0 objects (plans/eco-run-tiering-06x5-counting-detector.md).
    suite.add(Testing::TestCase("JitCount/RedirectWithCounters (RuntimeDyld)", testRedirectWithCountersRtDyld));
    suite.add(Testing::TestCase("JitCount/RedirectWithCounters (JITLink)", testRedirectWithCountersJitLink));
#else
    (void)suite;
#endif
}
