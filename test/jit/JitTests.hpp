// The `test` program has one `main`, in test/main.cpp, and the tests of the JIT are spread over many source files. This
// header declares the functions through which each file hands over its cases. If one of them is not called, its cases
// are missing from the run, and the run does not say so.
//
// A registration function adds named cases to the suite it is given and runs none of them. The comment on a source file
// says what its cases check. The comments here say in outline which subject a function covers, and on which main
// platforms its cases are missing or check nothing.
//
// The JIT compiles a program in units, groups of functions that are lowered and linked together. A lazy run lowers a
// unit at its first call, unless it was lowered ahead. Tiering compiles busy units again, with more optimisation, while
// the program runs: tier 0 is a unit's first code and tier 1 the later one.
//
// There are two kinds of suite. The cases of a `Testing::TestSuite` run in the test process, where many of them fork a
// child for the part that loads a program. Each case of an `IsolatedTestRunner::IsolatedTestCaseSuite` runs in a newly
// spawned process, which does not inherit a heap from earlier cases. That process builds the isolated suites again and
// finds its case by name, so a function that fills one must add the same cases in both processes.
//
// A suite's name need not be the prefix of its cases' names, and a test filter looks only at the names of cases.
// test/main.cpp puts the cases named `JitTier/`, `JitCount/`, `JitProfile/` and `JitSwap/` that run in the test process
// into one suite, `JitTier`.
//
// On macOS, test/main.cpp leaves out all the suites that these functions fill. EcoRunCacheTest.cpp,
// EcoRunProfileTest.cpp and EcoUnitDigestTest.cpp in this directory are not part of the `test` program and have no
// function here.
#pragma once

#include "../IsolatedTestRunner.hpp"
#include "../TestSuite.hpp"

/// Adds the tests of how the modules of units and of data slices, which are shares of the program's global definitions,
/// are extracted from a program.
void registerEcoSplitUnitModuleTests(Testing::TestSuite& suite);

/// Adds the tests that link small objects with `eco::EcoJIT` directly: references between objects, a full code slab,
/// and links after a failed link. Two of the four are missing on Windows.
void registerJitObjectsTests(Testing::TestSuite& suite);

/// Adds the tests of `UnitScheduler`, which decides which compile thread does what and when, run with fake compile and
/// link callbacks. Those that fork are missing on Windows.
void registerUnitSchedulerTests(Testing::TestSuite& suite);

/// Adds the tests of three parts of a quick start: data slices built directly, compared with those cut from a full
/// clone; what is stored of a program for a later run, read back and also damaged; and symbols defined when they are
/// looked up. Some of the cases are named `JitProgramItems`.
void registerJitStartupTests(Testing::TestSuite& suite);

/// Adds the tests of lowering a program fragment by fragment, with the results for unchanged fragments taken from a
/// store.
void registerJitPartsTests(Testing::TestSuite& suite);

/// Adds the tests of the stub block and the resolver, the path that the first call of a function not yet compiled
/// takes. Two cases are missing on Windows, and two others check nothing, but pass, unless the build is for x86-64, and
/// for one of them also for ELF.
void registerJitStubTests(Testing::TestSuite& suite);

/// Adds the tests of the lazy engine and the program loader: first calls, initialisers, errors, the unit log, the exit
/// and the publication hook. On Windows only `JitLazy/Ledger` and `JitLazy/NoGcInResolve` are added, and the second
/// checks nothing there.
void registerJitLazyTests(Testing::TestSuite& suite);

/// Adds the tests, named `JitHot/`, of how a unit is lowered at tier 1, compared with its tier-0 lowering. The code is
/// neither linked nor run. On Windows only `JitHot/AbiSignature` and `JitHot/HotObjectRefusal` are added.
void registerJitHotUnitsTests(Testing::TestSuite& suite);

/// Adds the tests of the one function that a host can have the runtime call before the process exits. There are none on
/// Windows.
void registerBeforeExitHookTests(Testing::TestSuite& suite);

/// Adds the tests, named `JitSpec/`, of speculative lowering, which lowers units ahead of their first call. On Windows
/// only `JitSpec/CgroupMemory` is added.
void registerJitSpeculationTests(Testing::TestSuite& suite);

/// Adds the tests of the events that tell a listener about each linked object, and of the transform that is given each
/// object before it is linked. There are none on Windows.
void registerJitObjectEventsTests(Testing::TestSuite& suite);

/// Adds the tests of the code map and the crash reporter, which name JIT code when a program crashes, and one of how
/// `eco-run` reads its level options. On Windows only that last one is added, and most of the others need Linux.
void registerJitToolingTests(Testing::TestSuite& suite);

/// Adds the tests of how the command line and environment of `eco-run` decide its optimisation level and whether it
/// tiers. They are in EcoRunLevelTest.cpp.
void registerJitRunLevelTests(Testing::TestSuite& suite);

/// Adds the tests of `eco::EcoJIT` with the JITLink linker: placement in the code slab, unwind data, stack maps, the
/// order of publication, failed links, data slices, and the choice of linker. Except on Linux x86-64, each case only
/// prints that it is skipped, and passes.
void registerJitLinkTests(Testing::TestSuite& suite);

/// Adds the tests of what lets the engine link and publish code while another thread runs code already in the slab: the
/// placement of new code, the barrier between cores, the rule for the GC-leaf report of a second lowering,
/// `LazyEngine::publishHot` and what it refuses, and the public unwinder. There are none on Windows, and those of
/// `publishHot` need Linux x86-64.
void registerJitTierTests(Testing::TestSuite& suite);

/// Adds the cases that run a program with a heap while another thread redirects its units to tier-1 code, with each of
/// the two linkers. Two are named `JitTier/RedirectWhileRunning` and two, whose tier-0 code counts its entries,
/// `JitCount/RedirectWithCounters`. They exist only on Linux x86-64.
void registerJitTierRunTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite);

/// Adds the tests of the switch that decides whether a run tiers, and of the detector that finds hot units by sampling.
/// The cases that use the real sampler or an engine exist only on Linux x86-64.
void registerJitTieringTests(Testing::TestSuite& suite);

/// Adds the tests, named `JitTier/`, of tier-up: which units the engine lowers again and publishes at tier 1, and what
/// it does when that fails. There are none on Windows.
void registerJitTierUpTests(Testing::TestSuite& suite);

/// Adds the tests, named `JitTier/`, of many of the environment variables that only test hosts read and of the check
/// that a run really used tier-1 code, and one of the product's own profile switch. There are none on Windows.
void registerJitTierTestEnvTests(Testing::TestSuite& suite);

/// Adds the tests of the detector that finds hot units by counting calls and loop iterations. They exist only on Linux
/// x86-64.
void registerJitCountTests(Testing::TestSuite& suite);

/// Adds the tests of the target profile, tier-0 code's record of which functions its closure calls reach, and of the
/// guarded direct calls that tier 1 makes from it. These are the cases that need no Elm heap. They exist only on Linux
/// x86-64.
void registerJitProfileTests(Testing::TestSuite& suite);

/// Adds the cases named `JitProfile/` that run code of a program on an Elm heap, which needs a process without an
/// earlier heap. They exist only on Linux x86-64.
void registerJitProfileRunTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite);

/// Adds the tests of loop swapping, which moves a call that is inside a hot loop from tier-0 code to tier-1 code. They
/// exist only on Linux x86-64.
void registerJitSwapTests(Testing::TestSuite& suite);

/// Adds the tests of how the engine stores tier-1 objects in the unit cache and takes them from it. There are none on
/// Windows.
void registerJitTierCacheTests(Testing::TestSuite& suite);

/// Adds the tests of how the engine uses the run profile, the cache's record of which units were hot in earlier runs.
/// There are none on Windows.
void registerJitRunProfTests(Testing::TestSuite& suite);

/// Adds the tests of the offsets from the thread pointer at which JIT code may reach two thread-local words of the
/// runtime, `eco_tl_bump_state` and `eco_tl_root_sp`, and of the choice to use them. Except on x86-64 with glibc, some
/// cases pass without checking anything.
void registerTlsOffsetsTests(Testing::TestSuite& suite);

/// Adds the tests of the rewrite that turns an object's references to two thread-local words of the runtime,
/// `eco_tl_bump_state` and `eco_tl_root_sp`, into a form that JITLink accepts, and of what the rewrite refuses. They
/// exist only in x86-64 ELF builds.
void registerTlsRelocRewriteTests(Testing::TestSuite& suite);

/// Adds the tests that link code which reaches two thread-local words of the runtime, `eco_tl_bump_state` and
/// `eco_tl_root_sp`, at offsets from the thread pointer and run it on a new thread, and of what the engine and the
/// lowering must refuse. Except on Linux x86-64 with glibc, only `TlsJitLink/linkerFlavourRefused` is added.
void registerTlsJitLinkTests(Testing::TestSuite& suite);
