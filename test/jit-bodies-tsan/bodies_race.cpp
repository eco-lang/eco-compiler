// When a program is lowered in parts, eco-run leaves the bodies of functions in the bytecode of their fragments, and the
// threads that compile units read them when they need them (`DeferredBodies`). Two of them can want the same body at once,
// or different bodies of one fragment, whose reader serves one thread at a time. This program does that under
// ThreadSanitizer.
//
// It is a standalone project (see CMakeLists.txt). MLIR itself is not compiled with ThreadSanitizer, so a write in the
// reader is not seen as such. Two things are seen all the same: that memory was allocated by another thread, which counts
// as a write, and `State::mark`, which is written without a lock in the call after a body has been read and read by every
// thread that asked for the body. Without the right order between the two either gives a report.
//
// - bodies: eight threads ask for every function of 16 modules, each in an order of its own, and find each body complete.
//   Each body is read once.
// - all: the same, while two more threads call `ensureAll`.
// - some: functions that were dropped with `forget` before the threads start are left alone.
//
// With the argument `broken`, the threads look at the bodies without asking. That must give a report, or the program shows
// nothing.

#include "Passes/EcoDeferredBodies.h"

#include "mlir/Bytecode/BytecodeWriter.h"
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/IR/Builders.h"
#include "mlir/IR/MLIRContext.h"

#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace mlir;

namespace {

constexpr int kModules = 16, kFunctions = 60;

[[noreturn]] void fail(const std::string &why) {
    std::fprintf(stderr, "FAIL %s\n", why.c_str());
    std::exit(1);
}

/// Returns the bytecode of a module with `kFunctions` functions, of which function `k` has `k % 7 + 2` operations.
std::string moduleBytes(MLIRContext &context, int number) {
    OpBuilder b(&context);
    OwningOpRef<ModuleOp> module = ModuleOp::create(b.getUnknownLoc());
    auto i64 = b.getI64Type();
    for (int k = 0; k < kFunctions; ++k) {
        b.setInsertionPointToEnd(module->getBody());
        auto f = LLVM::LLVMFuncOp::create(b, b.getUnknownLoc(), "f" + std::to_string(number) + "_" + std::to_string(k),
                                          LLVM::LLVMFunctionType::get(i64, {i64}));
        b.setInsertionPointToStart(f.addEntryBlock(b));
        Value v = f.getArgument(0);
        for (int i = 0; i <= k % 7; ++i)
            v = LLVM::AddOp::create(b, b.getUnknownLoc(), v, v);
        LLVM::ReturnOp::create(b, b.getUnknownLoc(), v);
    }
    std::string out;
    llvm::raw_string_ostream os(out);
    if (failed(writeBytecodeToFile(*module, os)))
        fail("the bytecode cannot be written");
    return out;
}

/// The program: modules whose functions have not been read.
struct State {
    std::vector<OwningOpRef<ModuleOp>> modules;
    eco::DeferredBodies bodies;
    std::vector<LLVM::LLVMFuncOp> functions;
    std::map<Operation *, size_t> number;
    std::vector<int> mark;             ///< How often each function was read. Not atomic, on purpose.
    std::vector<size_t> operations;    ///< How many operations each function must have.
};

void make(State &s, MLIRContext &context) {
    for (int m = 0; m < kModules; ++m)
        s.modules.push_back(s.bodies.readModule(llvm::MemoryBuffer::getMemBufferCopy(moduleBytes(context, m)), 0, &context));
    s.bodies.index();
    for (auto &m : s.modules) {
        if (!m)
            fail("a module cannot be read");
        size_t k = 0;
        for (auto f : m->getOps<LLVM::LLVMFuncOp>()) {
            if (!f.isExternal())
                fail("a body was read at once");
            s.number[f] = s.functions.size();
            s.functions.push_back(f);
            s.operations.push_back(k++ % 7 + 2);
        }
    }
    s.mark.assign(s.functions.size(), 0);
    s.bodies.setAfterRead([&s](Operation *op) { ++s.mark[s.number.find(op)->second]; });
}

void look(State &s, size_t i) {
    LLVM::LLVMFuncOp f = s.functions[i];
    if (f.isExternal())
        fail("a body is missing");
    if (static_cast<size_t>(std::distance(f.front().begin(), f.front().end())) != s.operations[i])
        fail("a body is not complete");
    if (s.mark[i] != 1)
        fail("a body was read " + std::to_string(s.mark[i]) + " times");
}

void run(const char *arm, MLIRContext &context, bool all, bool some, bool ask) {
    State s;
    make(s, context);
    std::vector<size_t> wanted;
    for (size_t i = 0; i < s.functions.size(); ++i) {
        if (some && i % 3 == 0)
            s.bodies.forget(s.functions[i]);
        else
            wanted.push_back(i);
    }
    std::atomic<bool> go{false};
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t)
        threads.emplace_back([&, t] {
            std::vector<size_t> order = wanted;
            std::mt19937 random(t);
            std::shuffle(order.begin(), order.end(), random);
            while (!go.load(std::memory_order_acquire)) {
            }
            for (size_t i : order) {
                if (ask) {
                    if (!s.bodies.ensure(s.functions[i]))
                        fail("a body cannot be read");
                    look(s, i);
                } else if (t == 0) {
                    (void)s.bodies.ensure(s.functions[i]);
                } else if (!s.functions[i].isExternal()) {
                    (void)std::distance(s.functions[i].front().begin(), s.functions[i].front().end());
                }
            }
        });
    if (all)
        for (int t = 0; t < 2; ++t)
            threads.emplace_back([&] {
                while (!go.load(std::memory_order_acquire)) {
                }
                if (!s.bodies.ensureAll())
                    fail("not every body can be read");
            });
    go.store(true, std::memory_order_release);
    for (std::thread &t : threads)
        t.join();
    for (size_t i = 0; i < s.functions.size(); ++i)
        if (some && i % 3 == 0 && s.mark[i])
            fail("a dropped function was read");
    std::printf("ok %s\n", arm);
}

} // namespace

int main(int argc, char **argv) {
    MLIRContext context(MLIRContext::Threading::ENABLED);
    context.loadDialect<LLVM::LLVMDialect>();
    if (argc > 1 && !std::strcmp(argv[1], "broken")) {
        run("broken", context, false, false, false);
        return 0;
    }
    for (int round = 0; round < 5; ++round) {
        run("bodies", context, false, false, true);
        run("all", context, true, false, true);
        run("some", context, false, true, true);
    }
    std::printf("ok\n");
    return 0;
}
