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

}  // namespace JitTestSupport
