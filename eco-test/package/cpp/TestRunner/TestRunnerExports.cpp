//===- TestRunnerExports.cpp - C exports of Eco.Kernel.TestRunner ---------===//
//
// The kernels of eco/test's worker (`Eco.Test.Worker`; plans/eco-0.3.0-elm-explorations-10-eco-test-package-and-
// worker.md §4). Each export builds a Task whose binding body does the IO when the Task runs, through the process's
// `WorkerIO` (TestRunnerCore.hpp); building the Task does no IO (KERNEL_TASK_IO_001). All the bindings are
// synchronous: `next` blocks in read(0) on the eco thread, which has nothing else to do in a worker (the worker
// program has no other effects). The JVM twin is eco-test/package/jvm/src/eco/kernel/test/TestRunner.java, the JS
// twin eco-test/package/src/Eco/Kernel/TestRunner.js.
//
// No primitive boxes (REP_BOX_002): an Int payload is captured raw (`makeBindingRaw`), a payload of several values
// is a tuple whose Int fields are unboxed, `enter` and `begin` succeed with the unboxed Int form, `next`'s
// ( Int, Int, Int ) and `finish`'s ( Float, String ) are tuples with unboxed Int and Float fields.
//
// Kernel signatures (Elm side, eco-test/package/src/Eco/Test/Worker.elm):
//   start        : () -> Task Never String
//   announce     : Int -> String -> Task Never ()
//   next         : () -> Task Never ( Int, Int, Int )    -- (0, a, b) run, (1, i, s) resume, (2, i, 0) labels
//   enter        : Int -> Task Never Int                 -- succeeds with its argument
//   begin        : Int -> Int -> Task Never Int          -- succeeds with the id (the token)
//   finish       : () -> Task Never ( Float, String )
//   pass         : Int -> Int -> Task Never ()
//   record       : Int -> Int -> String -> Task Never ()
//   skipFiltered : Int -> Task Never ()
//   labels       : Int -> String -> Task Never ()
//
//===----------------------------------------------------------------------===//

#include "TestRunner/TestRunnerCore.hpp"
#include "TestRunner/TestRunnerExports.h"

#include "allocator/RuntimeExports.h"
#include "eco-system/Core/Core.hpp"

#include <cstdio>

using namespace Eco::System;
using EcoTest::Worker::Command;
using EcoTest::Worker::WorkerIO;

namespace {

WorkerIO& io() { return WorkerIO::process(); }

// Ends the worker (stop, end of input): everything is flushed already.
[[noreturn]] void endWorker(int code) {
    std::fflush(stdout);
    eco_terminate_process(code);
    std::abort();   // not reached
}

// A failure of the worker itself (a bad config line, a file it cannot create, a bad command): reported on stderr,
// exit 1, as a tool error.
[[noreturn]] void workerFatal(const std::exception& e) {
    std::fprintf(stderr, "%s\n", e.what());
    std::fflush(stderr);
    io().flushAtExit();
    eco_terminate_process(1);
    std::abort();
}

// Unpacks an (Int, Int) payload.
std::pair<int64_t, int64_t> ints2(HPointer captured) {
    const Tuple2* t = asTuple2(captured);
    return {t->a.i, t->b.i};
}

HPointer startBody(HPointer) {
    std::string line;
    try {
        line = io().start();
    } catch (const std::exception& e) {
        workerFatal(e);
    }
    if (line.empty()) endWorker(0);   // no config: the supervisor went away before starting us
    io().installExitFlush();
    WorkerIO::dieWithParent();
    return succeedString(line);
}

HPointer announceBody(HPointer captured) {
    const Tuple2* t = asTuple2(captured);
    const int64_t count = t->a.i;
    const std::string json = toStdString(t->b.p);
    io().announce(count, json);
    return succeedUnit();
}

HPointer nextBody(HPointer) {
    Command c;
    try {
        c = io().next();
    } catch (const std::exception& e) {
        workerFatal(e);
    }
    if (c.kind == Command::Stop) endWorker(0);
    return succeed(alloc::tuple3(alloc::unboxedInt(c.kind), alloc::unboxedInt(c.a), alloc::unboxedInt(c.b), 0x15));
}

HPointer enterBody(uint64_t bits) {
    const int64_t id = static_cast<int64_t>(bits);
    io().enter(id);
    return succeedInt(id);
}

HPointer beginBody(HPointer captured) {
    const auto [id, sub] = ints2(captured);
    io().begin(id, sub);
    return succeedInt(id);
}

HPointer finishBody(HPointer) {
    auto [ms, text] = io().finish();
    HPointer s = alloc::allocStringFromUTF8(text);
    // Kinds: a Float (2) in bits 0-1, the String boxed (0) in bits 2-3.
    return succeed(alloc::tuple2(alloc::unboxedFloat(ms), alloc::boxed(s), 0x2));
}

HPointer passBody(HPointer captured) {
    const auto [id, sub] = ints2(captured);
    io().pass(id, sub);
    return succeedUnit();
}

HPointer recordBody(HPointer captured) {
    const Tuple3* t = asTuple3(captured);
    const int64_t id = t->a.i;
    const int64_t sub = t->b.i;
    const std::string json = toStdString(t->c.p);
    io().record(id, sub, json);
    return succeedUnit();
}

HPointer skipFilteredBody(uint64_t bits) {
    io().skipFiltered(static_cast<int64_t>(bits));
    return succeedUnit();
}

HPointer labelsBody(HPointer captured) {
    const Tuple2* t = asTuple2(captured);
    const int64_t id = t->a.i;
    const std::string json = toStdString(t->b.p);
    io().labels(id, json);
    return succeedUnit();
}

// (Int, Int) with both fields unboxed Ints.
HPointer intPair(int64_t a, int64_t b) {
    return alloc::tuple2(alloc::unboxedInt(a), alloc::unboxedInt(b), 0x5);
}

// (Int, value) with the Int unboxed.
HPointer intAndPointer(int64_t a, uint64_t p) {
    return alloc::tuple2(alloc::unboxedInt(a), alloc::boxed(dec(p)), 0x1);
}

} // namespace

extern "C" {

uint64_t Eco_Kernel_TestRunner_start(uint64_t /*unit*/) {
    ECO_KERNEL_GUARD(return enc(makeBinding<startBody>(alloc::unit()));)
}

uint64_t Eco_Kernel_TestRunner_announce(int64_t count, uint64_t json) {
    ECO_KERNEL_GUARD(return enc(makeBinding<announceBody>(intAndPointer(count, json)));)
}

uint64_t Eco_Kernel_TestRunner_next(uint64_t /*unit*/) {
    ECO_KERNEL_GUARD(return enc(makeBinding<nextBody>(alloc::unit()));)
}

uint64_t Eco_Kernel_TestRunner_enter(int64_t id) {
    ECO_KERNEL_GUARD(return enc(makeBindingRaw<enterBody>(static_cast<uint64_t>(id), Elm::PK_Int));)
}

uint64_t Eco_Kernel_TestRunner_begin(int64_t id, int64_t sub) {
    ECO_KERNEL_GUARD(return enc(makeBinding<beginBody>(intPair(id, sub)));)
}

uint64_t Eco_Kernel_TestRunner_finish(uint64_t /*unit*/) {
    ECO_KERNEL_GUARD(return enc(makeBinding<finishBody>(alloc::unit()));)
}

uint64_t Eco_Kernel_TestRunner_pass(int64_t id, int64_t sub) {
    ECO_KERNEL_GUARD(return enc(makeBinding<passBody>(intPair(id, sub)));)
}

uint64_t Eco_Kernel_TestRunner_record(int64_t id, int64_t sub, uint64_t json) {
    ECO_KERNEL_GUARD(
        HPointer j = dec(json);
        Elm::StackRootGuard guard(&j);
        return enc(makeBinding<recordBody>(
            alloc::tuple3(alloc::unboxedInt(id), alloc::unboxedInt(sub), alloc::boxed(j), 0x5)));
    )
}

uint64_t Eco_Kernel_TestRunner_skipFiltered(int64_t id) {
    ECO_KERNEL_GUARD(return enc(makeBindingRaw<skipFilteredBody>(static_cast<uint64_t>(id), Elm::PK_Int));)
}

uint64_t Eco_Kernel_TestRunner_labels(int64_t id, uint64_t json) {
    ECO_KERNEL_GUARD(return enc(makeBinding<labelsBody>(intAndPointer(id, json)));)
}

} // extern "C"
