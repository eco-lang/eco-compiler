#pragma once

#include "../TestSuite.hpp"

// Checks the JIT symbol table (runtime/src/codegen/JitSymbolTable.h, plans/eco-run-jit-03-symbol-table.md):
// it lists every runtime function the lowering can declare (EcoRuntime::materializeAllRuntimeDecls), every
// group of JIT-prefixed archive symbols and the lazy engine's own entry points; the libcalls resolve from it
// with no process search when an object is linked (plans/eco-run-jit-05-lazy-engine.md); and a missing name is
// named by the up-front check (expectExternalNames), by the per-unit check, by a failed link and by the
// session-error echo.
void registerRuntimeSymbolMapTests(Testing::TestSuite& suite);
