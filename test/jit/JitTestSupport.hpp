#pragma once

// Helpers for the lazy JIT's C++ tests (test/jit/): compile LLVM IR text to an object in memory
// for the pinned eco target, as a unit object would be emitted.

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

// Initialises LLVM's native target once per process.
inline void initNativeTarget() {
    static std::once_flag once;
    std::call_once(once, [] {
        llvm::InitializeNativeTarget();
        llvm::InitializeNativeTargetAsmPrinter();
        llvm::InitializeNativeTargetAsmParser();
    });
}

// Compiles the LLVM IR `ir` to an object for eco's pinned target at `optLevel`, with frame
// pointers kept, and returns its bytes. Fails the test on a parse or emission error.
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

// Returns a memory buffer holding a copy of `bytes`, named `name`.
inline std::unique_ptr<llvm::MemoryBuffer> objectBuffer(const std::string &bytes,
                                                        const std::string &name) {
    return llvm::MemoryBuffer::getMemBufferCopy(bytes, name);
}

// A program of `n` functions in the LLVM dialect: f<i> calls f<i+1> and f<2i> when they exist,
// `step$cap` (a `$cap` body, import-copied at -O1 and above) in a loop, and reads global g<i mod 7>,
// whose initializer takes the address of f<i>. main calls f0.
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
