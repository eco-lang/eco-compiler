#pragma once

#include "../IsolatedTestRunner.hpp"
#include "../TestSuite.hpp"

// The lazy JIT's tests (plans/eco-run-jit-05-lazy-engine.md, "Tests").

// EcoSplit's `cloneUnitModule` (EcoSplitUnitModuleTest.cpp): the source is left unchanged, unit
// modules verify, their program declarations are hidden and exactly the referenced ones, and
// eight threads extracting every unit at once give what one thread gives.
void registerEcoSplitUnitModuleTests(Testing::TestSuite& suite);

// EcoJIT's object mode (JitObjectsTest.cpp): links into one slab, absolute symbols, hidden data
// references by PC32, stack map sections, listeners, a full slab, relinking after a failure.
void registerJitObjectsTests(Testing::TestSuite& suite);

// The scheduler (UnitSchedulerTest.cpp): demands, runAll, finishForExit, totals, thread hooks.
void registerUnitSchedulerTests(Testing::TestSuite& suite);

// Start-up (JitStartupTest.cpp, plans/eco-run-tiering-12-lazy-cached-startup.md): the direct data
// slices against the oracle.
void registerJitStartupTests(Testing::TestSuite& suite);

// The stub block and the resolver (JitStubTest.cpp): a lazy 18-argument call, the walk through the
// resolver, the frame rule, the unwind bytes.
void registerJitStubTests(Testing::TestSuite& suite);

// The lazy engine and the loader (JitLazyTest.cpp): JitLazy/Basic .. JitLazy/NoGcInResolve.
void registerJitLazyTests(Testing::TestSuite& suite);

// Tier-1 unit objects (JitHotUnitsTest.cpp, plans/eco-run-tiering-02-hot-objects.md, CGEN_107):
// JitHot/RequestNames .. JitHot/HotObjectRefusal: the tier-1 request, the tier-1 unit module, both
// tiers lowered with the calling-interface check, the same code as a lazy -O2 run, the refusals.
void registerJitHotUnitsTests(Testing::TestSuite& suite);

// The runtime's before-exit hook (BeforeExitHookTest.cpp, plans/eco-run-jit-06-speculative-lowering.md):
// it runs once, and not at all when none is set or it was cleared.
void registerBeforeExitHookTests(Testing::TestSuite& suite);

// Speculative lowering (JitSpeculationTest.cpp, plans/eco-run-jit-06-speculative-lowering.md):
// JitSpec/CancelStopsLowering .. JitSpec/FatalParks.
void registerJitSpeculationTests(Testing::TestSuite& suite);

// The object events and the object transform (JitObjectEventsTest.cpp,
// plans/eco-run-jit-11-jitlink.md, step 0.6): one event per object before any slot points into it,
// after its stack map section; a transform sees every linked object.
void registerJitObjectEventsTests(Testing::TestSuite& suite);

// eco-run's tooling (JitToolingTest.cpp, plans/eco-run-jit-15-tooling-and-release.md): the code
// map's keys, the crash reporter on an unregistered thread, two crashes at once, the parked line.
void registerJitToolingTests(Testing::TestSuite& suite);
void registerJitRunLevelTests(Testing::TestSuite& suite);

// EcoJIT on JITLink (JitLinkTest.cpp, plans/eco-run-jit-11-jitlink.md, step 1): the packed slab,
// the per-link record, eh-frame registration with LLVM libunwind, the publish order, failures,
// the linker selection. Linux x86-64; skipped elsewhere.
void registerJitLinkTests(Testing::TestSuite& suite);

// Publication while the mutator runs (JitTierTest.cpp, plans/eco-run-tiering-03-concurrent-publication.md,
// HEAP_105): the slab's FreshPages placement under a thread that runs the code already there (with
// the packed placement as the control that faults), the same through `EcoJIT::linkObject`, the
// cross-core barrier, `LazyEngine::publishHot` and its refusals, the public libunwind beside
// registrations. `registerJitTierRunTests`: JitTier/RedirectWhileRunning, a program with a heap that
// runs, collects and resolves while another thread redirects its units; each case in a spawned
// process of its own.
void registerJitTierTests(Testing::TestSuite& suite);
void registerJitTierRunTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite);

// Hot detection for tiering (JitTieringTest.cpp, plans/eco-run-tiering-05-hot-sampler.md, SYS_014):
// JitTiering/PolicyNames .. JitTiering/LoadEnvironment: the --tier switch and how it resolves, the
// sample ring, the address index, the sampler on a real timer and on forged signals (weights,
// strays, a foreign handler), the monitor on a scripted source, hot.csv, and the engine end to end.
void registerJitTieringTests(Testing::TestSuite& suite);

// Tier-up (JitTierUpTest.cpp, plans/eco-run-tiering-06-tier-scheduler.md, HEAP_106): hot units
// lowered again at the tier-up level and published while the program runs, registered as
// JitTier/<name>; and the test host's switches (JitTierTestEnvTest.cpp, EcoTierTesting.h).
void registerJitTierUpTests(Testing::TestSuite& suite);
void registerJitTierTestEnvTests(Testing::TestSuite& suite);
// JitCount/*: the counting detector of plans/eco-run-tiering-06x5-counting-detector.md (CGEN_108).
void registerJitCountTests(Testing::TestSuite& suite);
void registerJitProfileTests(Testing::TestSuite& suite);
// JitProfile/* cases that run a program on a heap: each in a spawned process of its own.
void registerJitProfileRunTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite);
// JitSwap/*: hot loop swapping (JitSwapTest.cpp, plans/eco-run-tiering-08x5-loop-swapping.md,
// CGEN_109, HEAP_107).
void registerJitSwapTests(Testing::TestSuite& suite);
// Tier-1 objects in the unit cache (plans/eco-run-tiering-07-cache.md): JitTierCache/<name>.
void registerJitTierCacheTests(Testing::TestSuite& suite);
// JitRunProf/*: the run profile in the engine (JitRunProfTest.cpp,
// plans/jit-runtime-opt-02-cached-profiles.md, JITC_007).
void registerJitRunProfTests(Testing::TestSuite& suite);

// Inline TLS for JIT code (plans/eco-run-jit-12-tls-fast-paths.md, CGEN_104).
// TlsOffsetsTest.cpp (T1): the host's thread-pointer offsets of the two TLS words, checked on a
// plain and a 64 MiB stack thread, and the decision's rules.
void registerTlsOffsetsTests(Testing::TestSuite& suite);
// TlsRelocRewriteTest.cpp (T2): the GOTTPOFF-to-GOTPCREL rewrite and its refusals.
void registerTlsRelocRewriteTests(Testing::TestSuite& suite);
// TlsJitLinkTest.cpp (T3): an engine with the offsets runs inline-TLS code on each thread's words;
// the refusals without them, under RuntimeDyld and for the Linker flavour.
void registerTlsJitLinkTests(Testing::TestSuite& suite);
