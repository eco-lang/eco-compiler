#pragma once

// The C++ tests of the lazy JIT need object files to link and programs to split into units, without a front end to
// make them. This header makes both.
//
// An object starts as LLVM IR. `compileIR` turns it into the bytes of an object file, for the target machine that
// `eco::createEcoTargetMachine` makes, and `objectBuffer` wraps such bytes for a function that takes a memory buffer.
// These objects do not go through `eco::runEcoBackend`: no `__eco_*` marker is expanded and no statepoint is inserted.
//
// A program is the text of an MLIR module in the LLVM dialect, which `syntheticProgram` generates at a chosen size.

#include "../allocator/TestHelpers.hpp"
#include "../../runtime/src/codegen/EcoBackend.h"

#include "llvm/AsmParser/Parser.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/LegacyPassManager.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Target/TargetMachine.h"

#include <memory>
#include <mutex>
#include <string>

namespace JitTestSupport {

/// Initializes LLVM's native target, with its assembly printer and parser, on the first call in the process. Later
/// calls do nothing. It may be called from several threads at once.
inline void initNativeTarget() {
    static std::once_flag once;
    std::call_once(once, [] {
        llvm::InitializeNativeTarget();
        llvm::InitializeNativeTargetAsmPrinter();
        llvm::InitializeNativeTargetAsmParser();
    });
}

/// Compiles the LLVM IR text `ir` in memory and returns the bytes of the object file.
///
/// `optLevel` is only the code generation level: no IR optimization pipeline runs. Every function that `ir` defines
/// keeps its frame pointer. The target machine has the default `eco::EcoObjectCodegenOptions`, which suit a system
/// linker, so the object lacks what the unwind and initializer options add for a JIT.
///
/// Throws `std::runtime_error` if `ir` does not parse, if there is no target machine, or if the target cannot emit
/// objects. An LLVM fatal error during emission is not reported as an exception.
inline std::string compileIR(const std::string &ir, unsigned optLevel = 0) {
    initNativeTarget();
    llvm::LLVMContext ctx;
    llvm::SMDiagnostic diag;
    std::unique_ptr<llvm::Module> m = llvm::parseAssemblyString(ir, diag, ctx);
    if (!m) {
        std::string text;
        llvm::raw_string_ostream os(text);
        diag.print("jit-test", os);
        TEST_FAIL("test IR does not parse: " + text);
    }
    std::unique_ptr<llvm::TargetMachine> tm =
        eco::createEcoTargetMachine(*m, optLevel, eco::EcoObjectCodegenOptions{});
    if (!tm) TEST_FAIL("no target machine");
    for (llvm::Function &f : *m)
        if (!f.isDeclaration()) f.addFnAttr("frame-pointer", "all");
    llvm::SmallVector<char, 0> buffer;
    llvm::raw_svector_ostream os(buffer);
    llvm::legacy::PassManager pm;
    if (tm->addPassesToEmitFile(pm, os, nullptr, llvm::CodeGenFileType::ObjectFile))
        TEST_FAIL("the target cannot emit objects");
    pm.run(*m);
    return std::string(buffer.begin(), buffer.end());
}

/// Returns a memory buffer that holds its own copy of `bytes` and has `name` as its identifier.
inline std::unique_ptr<llvm::MemoryBuffer> objectBuffer(const std::string &bytes,
                                                        const std::string &name) {
    return llvm::MemoryBuffer::getMemBufferCopy(bytes, name);
}

/// Returns the text of an MLIR module in the LLVM dialect with functions `f0` to `f<n-1>`, a `main` that calls `f0`,
/// and what they use. `n` must be at least 1, because `main` calls `f0` whatever `n` is.
///
/// Each `f<i>`:
/// - reads the internal global `g<i mod 7>`, whose initializer is the address of `f<i mod 7>`;
/// - calls `step$cap` once, a function that adds 1 to its argument. It is small, and has the `$cap` suffix of a
///   closure's fast entry point, so that above level 0 the split may copy it into units that call it;
/// - calls `f<i+1>` if there is one, and `f<2i>` if there is one and `i` is not 0.
///
/// There are `min(n, 7)` globals. The functions add the addresses they read into their results, so the value `main`
/// returns depends on where the code is placed.
inline std::string syntheticProgram(int n) {
    std::string s = "module {\n";
    s += "  llvm.func @step$cap(%x: i64) -> i64 {\n"
         "    %one = llvm.mlir.constant(1 : i64) : i64\n"
         "    %r = llvm.add %x, %one : i64\n"
         "    llvm.return %r : i64\n  }\n";
    for (int i = 0; i < 7 && i < n; ++i)
        s += "  llvm.mlir.global internal @g" + std::to_string(i) + "() : !llvm.ptr {\n"
             "    %a = llvm.mlir.addressof @f" + std::to_string(i) + " : !llvm.ptr\n"
             "    llvm.return %a : !llvm.ptr\n  }\n";
    for (int i = 0; i < n; ++i) {
        std::string f = "f" + std::to_string(i);
        s += "  llvm.func @" + f + "(%x: i64) -> i64 {\n";
        s += "    %p = llvm.mlir.addressof @g" + std::to_string(i % 7) + " : !llvm.ptr\n";
        s += "    %q = llvm.load %p : !llvm.ptr -> !llvm.ptr\n";
        s += "    %qi = llvm.ptrtoint %q : !llvm.ptr to i64\n";
        s += "    %v0 = llvm.call @step$cap(%x) : (i64) -> i64\n";
        s += "    %v1 = llvm.add %v0, %qi : i64\n";
        std::string last = "%v1";
        if (i + 1 < n) {
            s += "    %c1 = llvm.call @f" + std::to_string(i + 1) + "(%x) : (i64) -> i64\n";
            s += "    %v2 = llvm.add " + last + ", %c1 : i64\n";
            last = "%v2";
        }
        if (i > 0 && 2 * i < n) {
            s += "    %c2 = llvm.call @f" + std::to_string(2 * i) + "(%x) : (i64) -> i64\n";
            s += "    %v3 = llvm.add " + last + ", %c2 : i64\n";
            last = "%v3";
        }
        s += "    llvm.return " + last + " : i64\n  }\n";
    }
    s += "  llvm.func @main() -> i64 {\n"
         "    %z = llvm.mlir.constant(0 : i64) : i64\n"
         "    %r = llvm.call @f0(%z) : (i64) -> i64\n"
         "    llvm.return %r : i64\n  }\n}\n";
    return s;
}

}  // namespace JitTestSupport
