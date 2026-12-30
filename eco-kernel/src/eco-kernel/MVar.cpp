//===- MVar.cpp - MVar kernel module implementation -----------------------===//
//
// A process parks by handing its resume closure to `Scheduler::parkResume`, which keeps the closure alive and returns a
// token. The MVar's queue keeps only that token, with a putter's value. To wake the process, the closure is taken back
// and called with a Task that has succeeded, which puts the process on the scheduler's run queue, and then the hold is
// released. No Elm code runs inside such a call, so the table of MVars does not change while a process is being woken,
// and references into it stay good.
//
// The call can collect, though. A value of kind 0 is current while it is in the table, where the scanner sees it. Once
// it is taken out, the function that holds it must root it across any call that may collect. That is why the code here
// so often splits a `Val` into an `HPointer` that can be rooted and raw bits that need no root.
//
//===----------------------------------------------------------------------===//

#include "MVar.hpp"
#include "ExportHelpers.hpp"
#include "KernelHelpers.hpp"
#include "TaskBinding.hpp"
#include "allocator/Allocator.hpp"
#include "allocator/HeapHelpers.hpp"
#include "allocator/Heap.hpp"
#include "allocator/RootSet.hpp"
#include "platform/Scheduler.hpp"
#include <cassert>
#include <cstdint>
#include <cstring>
#include <deque>
#include <optional>
#include <unordered_map>

namespace Eco::Kernel::MVar {

using Elm::HPointer;
using namespace Elm::alloc;

/// A value in an MVar, or one that a parked putter carries.
struct Val {
    uint64_t bits;  ///< An `HPointer` word if `kind` is 0, otherwise the raw bits of an Int, Float or Char.
    uint8_t kind;   ///< The slot kind: 0 a heap word or embedded constant, 1 Int, 2 Float, 3 Char.
};

/// Returns `hp`, a heap word or an embedded constant, as a `Val` of kind 0. The result is not rooted.
static Val valOf(HPointer hp) { return Val{Export::encode(hp), 0}; }

/// A process parked in one of an MVar's queues.
struct Waiter {
    /// The token from `Scheduler::parkResume`, which names both the parked resume closure and the hold.
    uint64_t token;
    /// The value a putter is waiting to put. For a reader or taker it means nothing, and is `listNil()`.
    Val pendingValue;
};

/// One MVar. Between operations, one with a value has no readers or takers, and one without has no putters.
struct MVarSlot {
    std::optional<Val> value;  ///< Absent when the MVar is empty.
    std::deque<Waiter> readers;
    std::deque<Waiter> takers;
    std::deque<Waiter> putters;
};

/// The MVars that exist, by id. Everything but the root scanner must reach it through `currentMVars`, because after a
/// heap reset its values belong to a heap that is gone.
static std::unordered_map<int64_t, MVarSlot> s_mvars;
/// The id of the next MVar. A heap reset does not set it back.
static int64_t s_nextId = 1;
/// The heap generation (`Allocator::heapGeneration`) that `s_mvars` and the root scanner belong to, or 0 before the
/// first call of `currentMVars`.
static uint64_t s_mvarGeneration = 0;

/// Adds a scanner of the words in `s_mvars` to the calling thread's root set. Each call adds another one.
static void addRootScanner();

/// Returns the table of MVars, brought up to date with the current heap generation.
///
/// The first call in a generation empties the table and adds the root scanner. Anything in the table then dates from
/// before a heap reset: its values belong to the dead heap, and the scheduler discards the closures and voids the
/// holds of its parked processes itself. An id from before the reset names no MVar afterwards.
///
/// The reference is to a static object. A reference to one MVar in it is valid until that MVar is dropped or the
/// generation changes. Does not collect.
static std::unordered_map<int64_t, MVarSlot>& currentMVars() {
    const uint64_t gen = Elm::Allocator::instance().heapGeneration();
    if (s_mvarGeneration != gen) {
        s_mvars.clear();
        s_mvarGeneration = gen;
        addRootScanner();
    }
    return s_mvars;
}

// ============================================================================
// Wake path
// ============================================================================

/// Returns a new Task that succeeds with `v`, stored in its own kind. A GC point.
///
/// A `v` of kind 0 must be current. The caller must root it separately if it uses it afterwards.
static HPointer succeedWith(Val v) {
    auto& sched = Elm::Platform::Scheduler::instance();
    if (v.kind == 0) return sched.taskSucceed(Export::decode(v.bits));
    Elm::Unboxable u;
    std::memcpy(&u, &v.bits, sizeof u);
    return sched.taskSucceedKind(u, v.kind);
}

/// Resumes the process parked under `token` with a Task that succeeds with `value`, and releases its hold. A GC point.
///
/// If no closure is parked under `token`, only the hold is released. A `value` of kind 0 must be current; it is rooted
/// here for this function's own use only.
static void wakeWaiter(uint64_t token, Val value) {
    auto& sched = Elm::Platform::Scheduler::instance();
    HPointer resumeClosure = sched.takePendingResume(token);
    if (isNil(resumeClosure)) {
        sched.releaseHold(token);
        return;
    }
    HPointer v = value.kind == 0 ? Export::decode(value.bits) : listNil();
    HPointer succeedTask = listNil();
    {
        Elm::StackRootGuard guard(&resumeClosure, &v, &succeedTask);
        succeedTask = succeedWith(value.kind == 0 ? valOf(v) : value);
        Elm::Platform::Scheduler::callClosure1(resumeClosure, succeedTask);
    }
    sched.releaseHold(token);
}

/// Delivers `v` to the empty `slot`: resumes every reader with it, then resumes the first taker with it or, if there is
/// no taker, stores it in `slot`. A GC point.
///
/// `slot` must be in the table `currentMVars` returns, so that a stored value is scanned. A `v` of kind 0 must be
/// current.
static void processPutArrival(MVarSlot& slot, Val v) {
    HPointer vh = v.kind == 0 ? Export::decode(v.bits) : listNil();
    Elm::StackRootGuard guard(&vh);
    auto current = [&]() { return v.kind == 0 ? valOf(vh) : v; };
    while (!slot.readers.empty()) {
        Waiter w = slot.readers.front();
        slot.readers.pop_front();
        wakeWaiter(w.token, current());
    }
    if (!slot.takers.empty()) {
        Waiter w = slot.takers.front();
        slot.takers.pop_front();
        wakeWaiter(w.token, current());
    } else {
        slot.value = current();
    }
}

/// Refills `slot`, just emptied by a take, from its putters: resumes the first one with Unit and delivers its value as
/// `processPutArrival` does. A GC point if there is a putter.
///
/// It goes on to the next putter while a taker consumes the value it delivers. A slot that was full has no takers, so
/// for one of those a single putter is enough.
static void processTakeDeparture(MVarSlot& slot) {
    while (!slot.value.has_value() && !slot.putters.empty()) {
        Waiter w = slot.putters.front();
        slot.putters.pop_front();
        const Val pending = w.pendingValue;
        HPointer pendingV = pending.kind == 0 ? Export::decode(pending.bits) : listNil();
        {
            Elm::StackRootGuard guard(&pendingV);
            wakeWaiter(w.token, valOf(unit()));
            processPutArrival(slot, pending.kind == 0 ? valOf(pendingV) : pending);
        }
    }
}

/// Calls the resume closure `resumeHP` with a Task that fails with the IO error tuple for "MVar not found: <id>". A GC
/// point.
///
/// An evaluator whose id names no MVar must call this before it returns, or the process that ran the Task would
/// never go on.
static void resumeNotFound(HPointer resumeHP, int64_t id) {
    HPointer failTask = listNil();
    {
        Elm::StackRootGuard guard(&resumeHP, &failTask);
        failTask = Export::decode(
            taskFailIO(0, "", "MVar not found: " + std::to_string(id)));
        Elm::Platform::Scheduler::callClosure1(resumeHP, failTask);
    }
}

// ============================================================================
// Binding callback evaluators
// ============================================================================
//
// These are the evaluators of the closures in the Tasks that `read`, `take` and `put` make. The scheduler calls one
// each time it runs such a Task. `rawArgs` holds the arguments captured when the Task was made and then the resume
// closure of this run. A captured argument arrives in the kind it was captured with, so an id is the raw Int, and only
// an argument of kind 0 is an `HPointer` word.
//
// Each evaluator either calls the resume closure or parks it, and returns the word of Unit, which tells the scheduler
// that there is no kill handle: killing a parked process does not take it out of the MVar's queue.
//
// The scheduler calls these directly, without the wrapper that `makeBinding` puts around a body. So they root their
// own arguments, and no handler here catches a C++ exception. Parking does not collect, so that path roots nothing.

/// Performs one `read`. `rawArgs[0]` is the MVar id, a raw Int, and `rawArgs[1]` the resume closure.
static void* readBindingEvaluator(void* rawArgs[]) {
    int64_t id = static_cast<int64_t>(reinterpret_cast<uint64_t>(rawArgs[0]));
    uint64_t resumeEnc = reinterpret_cast<uint64_t>(rawArgs[1]);
    HPointer resumeHP = Export::decode(resumeEnc);

    auto& sched = Elm::Platform::Scheduler::instance();
    auto& mvars = currentMVars();
    auto it = mvars.find(id);
    if (it == mvars.end()) {
        resumeNotFound(resumeHP, id);
        return reinterpret_cast<void*>(Export::encode(unit()));
    }
    if (it->second.value.has_value()) {
        // The value needs no root here: it stays in the slot, and is not used after the Task is made.
        Elm::StackRootGuard guard(&resumeHP);
        HPointer succeedTask = succeedWith(it->second.value.value());
        Elm::StackRootGuard guard2(&succeedTask);
        Elm::Platform::Scheduler::callClosure1(resumeHP, succeedTask);
    } else {
        uint64_t token = sched.parkResume(resumeHP, Elm::Platform::HoldKind::Task, "MVar.wait");
        it->second.readers.push_back({token, valOf(listNil())});
    }
    return reinterpret_cast<void*>(Export::encode(unit()));
}

/// Performs one `take`. `rawArgs[0]` is the MVar id, a raw Int, and `rawArgs[1]` the resume closure.
static void* takeBindingEvaluator(void* rawArgs[]) {
    int64_t id = static_cast<int64_t>(reinterpret_cast<uint64_t>(rawArgs[0]));
    uint64_t resumeEnc = reinterpret_cast<uint64_t>(rawArgs[1]);
    HPointer resumeHP = Export::decode(resumeEnc);

    auto& sched = Elm::Platform::Scheduler::instance();
    auto& mvars = currentMVars();
    auto it = mvars.find(id);
    if (it == mvars.end()) {
        resumeNotFound(resumeHP, id);
        return reinterpret_cast<void*>(Export::encode(unit()));
    }
    if (it->second.value.has_value()) {
        const Val taken = it->second.value.value();
        it->second.value.reset();
        // Out of the slot, the value is no longer seen by the scanner.
        HPointer v = taken.kind == 0 ? Export::decode(taken.bits) : listNil();
        {
            Elm::StackRootGuard guard(&v, &resumeHP);
            processTakeDeparture(it->second);
            HPointer succeedTask = succeedWith(taken.kind == 0 ? valOf(v) : taken);
            Elm::StackRootGuard guard2(&succeedTask);
            Elm::Platform::Scheduler::callClosure1(resumeHP, succeedTask);
        }
    } else {
        uint64_t token = sched.parkResume(resumeHP, Elm::Platform::HoldKind::Task, "MVar.wait");
        it->second.takers.push_back({token, valOf(listNil())});
    }
    return reinterpret_cast<void*>(Export::encode(unit()));
}

/// Performs one `put` of a value of slot kind `K`. `rawArgs[0]` is the MVar id, a raw Int, `rawArgs[1]` the value, and
/// `rawArgs[2]` the resume closure.
///
/// The kind is a template argument, with one instance for each of 0 to 3, because an evaluator is given the bits of its
/// arguments and not their kinds.
template <uint8_t K>
static void* putBindingEvaluator(void* rawArgs[]) {
    int64_t id = static_cast<int64_t>(reinterpret_cast<uint64_t>(rawArgs[0]));
    const uint64_t valueBits = reinterpret_cast<uint64_t>(rawArgs[1]);
    uint64_t resumeEnc = reinterpret_cast<uint64_t>(rawArgs[2]);
    HPointer valueHP  = K == 0 ? Export::decode(valueBits) : listNil();
    HPointer resumeHP = Export::decode(resumeEnc);
    auto current = [&]() { return K == 0 ? valOf(valueHP) : Val{valueBits, K}; };

    auto& sched = Elm::Platform::Scheduler::instance();
    auto& mvars = currentMVars();
    auto it = mvars.find(id);
    if (it == mvars.end()) {
        resumeNotFound(resumeHP, id);
        return reinterpret_cast<void*>(Export::encode(unit()));
    }
    if (!it->second.value.has_value()) {
        {
            Elm::StackRootGuard guard(&valueHP, &resumeHP);
            processPutArrival(it->second, current());
            HPointer succeedTask = sched.taskSucceed(unit());
            Elm::StackRootGuard guard2(&succeedTask);
            Elm::Platform::Scheduler::callClosure1(resumeHP, succeedTask);
        }
    } else {
        uint64_t token = sched.parkResume(resumeHP, Elm::Platform::HoldKind::Task, "MVar.wait");
        it->second.putters.push_back({token, current()});
    }
    return reinterpret_cast<void*>(Export::encode(unit()));
}

// ============================================================================
// Public API
// ============================================================================

int64_t newEmpty() {
    int64_t id = s_nextId++;
    currentMVars()[id] = MVarSlot{};
    return id;
}

uint64_t read(uint64_t id) {
    int64_t mvarId = static_cast<int64_t>(id);
    // `PK_Boxed` is the kind of the evaluator's result, the word of Unit, not of the value read.
    HPointer cb = allocClosureK(
        reinterpret_cast<Elm::EvalFunction>(readBindingEvaluator), 2,
        Elm::PK_Boxed);
    if (void* clPtr = Elm::Allocator::resolveFast(cb)) {
        closureCapture(clPtr, unboxedInt(mvarId), Elm::PK_Int);
    }
    HPointer task = Elm::Platform::Scheduler::instance().taskBinding(cb);
    return Export::encode(task);
}

uint64_t take(uint64_t id) {
    int64_t mvarId = static_cast<int64_t>(id);
    // `PK_Boxed` is the kind of the evaluator's result, the word of Unit, not of the value taken.
    HPointer cb = allocClosureK(
        reinterpret_cast<Elm::EvalFunction>(takeBindingEvaluator), 2,
        Elm::PK_Boxed);
    if (void* clPtr = Elm::Allocator::resolveFast(cb)) {
        closureCapture(clPtr, unboxedInt(mvarId), Elm::PK_Int);
    }
    HPointer task = Elm::Platform::Scheduler::instance().taskBinding(cb);
    return Export::encode(task);
}

uint64_t put(uint64_t id, uint64_t bits, uint8_t kind) {
    int64_t mvarId = static_cast<int64_t>(id);
    HPointer valueHP = kind == 0 ? Export::decode(bits) : listNil();
    Elm::StackRootGuard guard(&valueHP);
    // The evaluator must be the instance for the kind that the value is captured with below.
    Elm::EvalFunction eval = kind == 1   ? reinterpret_cast<Elm::EvalFunction>(putBindingEvaluator<1>)
                             : kind == 2 ? reinterpret_cast<Elm::EvalFunction>(putBindingEvaluator<2>)
                             : kind == 3 ? reinterpret_cast<Elm::EvalFunction>(putBindingEvaluator<3>)
                                         : reinterpret_cast<Elm::EvalFunction>(putBindingEvaluator<0>);
    HPointer cb = allocClosureK(eval, 3, Elm::PK_Boxed);
    if (void* clPtr = Elm::Allocator::resolveFast(cb)) {
        closureCapture(clPtr, unboxedInt(mvarId), Elm::PK_Int);
        if (kind == 0) {
            closureCapture(clPtr, boxed(valueHP), true);
        } else {
            Elm::Unboxable u;
            std::memcpy(&u, &bits, sizeof u);
            closureCapture(clPtr, u, static_cast<Elm::ParamKind>(kind));
        }
    }
    HPointer task = Elm::Platform::Scheduler::instance().taskBinding(cb);
    return Export::encode(task);
}

/// Performs one `drop`, as the body of the binding that `drop` makes, and returns a Task that succeeds with Unit.
///
/// `captured` is the pair `drop` builds: the MVar id as a raw Int, then Unit. A GC point, but `captured` is not used
/// after anything collects.
static HPointer dropBody(HPointer captured) {
    Tuple2* tup =
        static_cast<Tuple2*>(Elm::Allocator::resolveFast(captured));
    int64_t mvarId = tup->a.i;
    auto& mvars = currentMVars();
    auto it = mvars.find(mvarId);
    if (it != mvars.end()) {
        // Releasing a hold does not remove the closure parked under its token, so both are done.
        auto& sched = Elm::Platform::Scheduler::instance();
        auto abandon = [&](std::deque<Waiter>& q) {
            while (!q.empty()) {
                Waiter w = q.front();
                q.pop_front();
                (void)sched.takePendingResume(w.token);
                sched.releaseHold(w.token);
            }
        };
        abandon(it->second.readers);
        abandon(it->second.takers);
        abandon(it->second.putters);
        mvars.erase(it);
    }
    return Export::decode(taskSucceedUnit());
}

uint64_t drop(uint64_t id) {
    HPointer payload = tuple2(
        unboxedInt(static_cast<int64_t>(id)), boxed(unit()), 0x1);
    return Export::encode(Eco::Kernel::makeBinding<dropBody>(payload));
}

static void addRootScanner() {
    Elm::Allocator::instance().getRootSet().addExternalRootScanner(
        [](Elm::RootSet::EvacuateFn evacuate) {
            // The bits of a raw Int, Float or Char must not be taken for an address, so they are skipped.
            for (auto& [id, slot] : s_mvars) {
                if (slot.value.has_value() && slot.value->kind == 0) evacuate(slot.value->bits);
                // Readers and takers carry no value, and the scheduler roots the closures of every waiter.
                for (auto& w : slot.putters) {
                    if (w.pendingValue.kind == 0) evacuate(w.pendingValue.bits);
                }
            }
        }, "eco-mvar");
}

void registerGcRootScanner() {
    (void)currentMVars();
}

} // namespace Eco::Kernel::MVar
