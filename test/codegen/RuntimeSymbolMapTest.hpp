#pragma once

#include "../TestSuite.hpp"

// Code compiled by the JIT calls the runtime's functions by names that are looked up in the JIT symbol table
// (`JitSymbolTable.h`), because the engine, `eco::EcoJIT`, does not search the process for a name. Without these
// tests, a function missing from the table could go unnoticed until a program that uses it fails to load or stops
// while it runs, and the error might not say which name is missing.
//
// Two tests read the table's names with `eco::runtimeSymbolNames`. The others use an `EcoJIT` that is given no names
// but those of the table. Except for the `checkUnitSymbols` test, the tests that use an engine also use a *probe*, a
// small module written in MLIR's LLVM dialect, which they compile and link, or only read the declarations of. The
// names expected to be missing are invented ones that start with `eco_jit_probe_`.
//
// What the tests establish:
//
// - Each function that `EcoRuntime::materializeAllRuntimeDecls` declares for the lowering is in the table, apart from
//   markers (calls that the back end replaces with code) and LLVM's intrinsics.
// - The table has no name twice, more than 900 names, a fixed sample of names, and no name that starts with `eco_tl_`.
// - A probe that uses mathematical and memory intrinsics links and gives the expected results, at code generation
//   levels 0 and 3.
// - `EcoJIT::expectExternalNames` names a missing function.
// - A failed `EcoJIT::linkObject` names the missing function, and the object's own function is not defined afterwards.
// - `EcoJIT::checkUnitSymbols` names a missing name, and does not name one that is in the table.
// - `EcoJIT::echoSessionErrors` makes a failed link write its error to a stream, after the given prefix.
// - For a probe, `eco::externalDeclarationNames` returns the one ordinary function and the one ordinary variable that
//   it uses, and leaves out an unused function, an `extern_weak` one, a marker and a thread-local variable. Given the
//   two names returned, `expectExternalNames` names both in its error.
//
// Among what is not tested: that each name has the address of the right function, that every library function LLVM may
// call is in the table, and that a function which the lowering declares in some other way is there.
//
// `test/main.cpp` leaves this suite out on macOS.

/// Adds the tests of the JIT symbol table to `suite`.
void registerRuntimeSymbolMapTests(Testing::TestSuite& suite);
