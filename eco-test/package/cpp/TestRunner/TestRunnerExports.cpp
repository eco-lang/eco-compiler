//===- TestRunnerExports.cpp - C exports of Eco.Kernel.TestRunner ---------===//
//
// Each export packs its arguments into one payload and wraps it, with a body, in a Task. The body is the function of
// the same name with `Body` added. When the Task runs, the body unpacks the payload, calls the worker's `WorkerIO`, and
// returns a Task that succeeds with the result. Every body is synchronous (`makeBinding`, `makeBindingRaw`), including
// the two that wait for input: a worker has nothing else to do on the eco thread meanwhile.
//
// Ints and Floats are never boxed here, because making a box normally aborts the program. A payload of one Int is
// captured raw, and one of several values is a tuple. In a tuple, a mask gives the kind of each field in two bits, the
// first field in the lowest: 0 for a heap word, 1 for an Int, 2 for a Float.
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

/// Returns the process's worker, which is never destroyed.
WorkerIO& io() { return WorkerIO::process(); }

/// Ends the process with status `code`.
///
/// Every collected frame must have been written to the result file already: on Windows no exit handler runs that would
/// write it.
[[noreturn]] void endWorker(int code) {
    std::fflush(stdout);
    eco_terminate_process(code);
    std::abort();   // not reached
}

/// Prints the message of `e` to stderr and ends the process with status 1. It is for a failure of the worker itself,
/// such as a bad config line, a file that it cannot create or a bad command, and not for one of a test.
[[noreturn]] void workerFatal(const std::exception& e) {
    std::fprintf(stderr, "%s\n", e.what());
    std::fflush(stderr);
    // Not left to the exit handler, because `eco_terminate_process` runs none on Windows.
    io().flushAtExit();
    eco_terminate_process(1);
    std::abort();
}

/// Returns the two Ints of `captured`, which must be a pair made by `intPair`.
std::pair<int64_t, int64_t> ints2(HPointer captured) {
    const Tuple2* t = asTuple2(captured);
    return {t->a.i, t->b.i};
}

// The bodies. Nothing roots a body's `captured`, so each reads all it needs from it before it allocates on the Elm
// heap. `WorkerIO` and `toStdString` do not allocate there.

/// Runs `start`: reads the config, sets up the exit flush and the end with the parent, and succeeds with the config
/// line. The payload is not used.
HPointer startBody(HPointer) {
    std::string line;
    try {
        line = io().start();
    } catch (const std::exception& e) {
        workerFatal(e);
    }
    if (line.empty()) endWorker(0);   // The input ended before the config line.
    io().installExitFlush();
    WorkerIO::dieWithParent();
    return succeedString(line);
}

/// Runs `announce`. The payload is ( count, json ), made by `intAndPointer`.
HPointer announceBody(HPointer captured) {
    const Tuple2* t = asTuple2(captured);
    const int64_t count = t->a.i;
    const std::string json = toStdString(t->b.p);
    io().announce(count, json);
    return succeedUnit();
}

/// Runs `next`: succeeds with the command as a triple of Ints, or ends the process on a `Stop`. The payload is not
/// used.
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

/// Runs `enter` and succeeds with the id, which is the raw payload.
HPointer enterBody(uint64_t bits) {
    const int64_t id = static_cast<int64_t>(bits);
    io().enter(id);
    return succeedInt(id);
}

/// Runs `begin` and succeeds with the id. The payload is ( id, sub ), made by `intPair`.
HPointer beginBody(HPointer captured) {
    const auto [id, sub] = ints2(captured);
    io().begin(id, sub);
    return succeedInt(id);
}

/// Runs `finish` and succeeds with ( milliseconds, captured text ). The payload is not used.
HPointer finishBody(HPointer) {
    auto [ms, text] = io().finish();
    HPointer s = alloc::allocStringFromUTF8(text);
    // The mask: a Float (2) in bits 0-1, and the String, a heap word (0), in bits 2-3.
    return succeed(alloc::tuple2(alloc::unboxedFloat(ms), alloc::boxed(s), 0x2));
}

/// Runs `pass`. The payload is ( id, sub ), made by `intPair`.
HPointer passBody(HPointer captured) {
    const auto [id, sub] = ints2(captured);
    io().pass(id, sub);
    return succeedUnit();
}

/// Runs `record`. The payload is ( id, sub, json ), with the two Ints unboxed.
HPointer recordBody(HPointer captured) {
    const Tuple3* t = asTuple3(captured);
    const int64_t id = t->a.i;
    const int64_t sub = t->b.i;
    const std::string json = toStdString(t->c.p);
    io().record(id, sub, json);
    return succeedUnit();
}

/// Runs `skipFiltered` with the id, which is the raw payload.
HPointer skipFilteredBody(uint64_t bits) {
    io().skipFiltered(static_cast<int64_t>(bits));
    return succeedUnit();
}

/// Runs `labels`. The payload is ( id, json ), made by `intAndPointer`.
HPointer labelsBody(HPointer captured) {
    const Tuple2* t = asTuple2(captured);
    const int64_t id = t->a.i;
    const std::string json = toStdString(t->b.p);
    io().labels(id, json);
    return succeedUnit();
}

/// Returns the pair ( `a`, `b` ) with both Ints unboxed. A GC point.
HPointer intPair(int64_t a, int64_t b) {
    return alloc::tuple2(alloc::unboxedInt(a), alloc::unboxedInt(b), 0x5);
}

/// Returns the pair of the Int `a`, unboxed, and the value whose encoded `HPointer` is `p`. A GC point: `p` is kept
/// up to date in the pair, but the caller's copy of it may be stale afterwards.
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
