#pragma once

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

// The stub block and the resolver (JitStubTest.cpp): a lazy 18-argument call, the walk through the
// resolver, the frame rule, the unwind bytes.
void registerJitStubTests(Testing::TestSuite& suite);

// The lazy engine and the loader (JitLazyTest.cpp): JitLazy/Basic .. JitLazy/NoGcInResolve.
void registerJitLazyTests(Testing::TestSuite& suite);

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

// EcoJIT on JITLink (JitLinkTest.cpp, plans/eco-run-jit-11-jitlink.md, step 1): the packed slab,
// the per-link record, eh-frame registration with LLVM libunwind, the publish order, failures,
// the linker selection. Linux x86-64; skipped elsewhere.
void registerJitLinkTests(Testing::TestSuite& suite);

// Inline TLS for JIT code (plans/eco-run-jit-12-tls-fast-paths.md, CGEN_104).
// TlsOffsetsTest.cpp (T1): the host's thread-pointer offsets of the two TLS words, checked on a
// plain and a 64 MiB stack thread, and the decision's rules.
void registerTlsOffsetsTests(Testing::TestSuite& suite);
// TlsRelocRewriteTest.cpp (T2): the GOTTPOFF-to-GOTPCREL rewrite and its refusals.
void registerTlsRelocRewriteTests(Testing::TestSuite& suite);
// TlsJitLinkTest.cpp (T3): an engine with the offsets runs inline-TLS code on each thread's words;
// the refusals without them, under RuntimeDyld and for the Linker flavour.
void registerTlsJitLinkTests(Testing::TestSuite& suite);
