//===- PlatformExports.cpp - C-linkage exports for Platform module ---------===//
//
// A `Cmd` or `Sub` does nothing by itself: it is a value that describes effects, which `PlatformRuntime` reads later.
// This file defines the kernel functions of the `Platform` module that `KernelExports.h` declares: those that build
// such values, those that send messages, the one that runs a program, and those that register its ports and flags.
//
// A `Cmd` or `Sub` is a tree called an *effect bag*. Each node built here is a `Custom` whose constructor is an
// `FxBagTag`:
//
// - `Fx_Leaf` holds a *home*, the String that names an effect manager, and the value meant for that manager;
// - `Fx_Node` holds a list of bags;
// - `Fx_Map` holds a *tagger*, the function to apply to the messages of a bag, and then that bag.
//
// Every field is a heap word, except the value of a leaf made by `leaf_Int`, `leaf_Float` or `leaf_Char`. That one is
// raw, held as the bits of the number itself, and the leaf records its slot kind. These variants exist for an outgoing
// port whose payload is an Int, a Float or a Char, which `leaf` could hold only boxed.
//
// The rest of the functions pass their arguments on to `PlatformRuntime` or `PortRuntime`. The two that send a message
// return a Task, and the message goes out each time the Task runs, not when the function is called.

#include "../KernelExports.h"
#include "../ExportHelpers.hpp"
#include "platform/Scheduler.hpp"
#include "platform/PlatformRuntime.hpp"
#include "platform/PortRuntime.hpp"
#include "platform/TaskBinding.hpp"
#include "allocator/Heap.hpp"
#include "allocator/HeapHelpers.hpp"
#include "allocator/StringOps.hpp"
#include <string>
#include <vector>

using namespace Elm;
using namespace Elm::Kernel;
using Export::encode;
using Export::decode;

namespace {

/// Returns the text of the String `name` as UTF-8, or "" if `name` is an embedded constant, as the empty String is.
///
/// The result is a copy, so it stays good when the registration it is passed to collects. Making it does not allocate
/// on the Elm heap.
std::string portNameOf(HPtr name) {
    HPointer nameHP = decode(name.toBits());
    void* namePtr = (nameHP.ptr_ind != 0) ? nullptr : Allocator::resolveFast(nameHP);
    return namePtr ? Elm::StringOps::toStdString(namePtr) : std::string();
}

/// Returns the pair `( router, msg )`, the payload that the Task of a send captures. The router is the value through
/// which an effect manager sends messages to the program or to itself. Both halves are stored as heap words. A GC
/// point; the arguments are rooted for it.
HPointer captureSend(HPtr router, HPtr msg) {
    Unboxable r;
    Unboxable m;
    r.p = decode(router.toBits());
    m.p = decode(msg.toBits());
    return alloc::tuple2(r, m, 0);
}

/// Sets `router` and `msg` to the two halves of `captured`, a pair made by `captureSend`. It allocates nothing and
/// roots nothing.
void unpackSend(HPointer captured, HPointer& router, HPointer& msg) {
    Tuple2* t = static_cast<Tuple2*>(Allocator::resolveFast(captured));
    router = t->a.p;
    msg = t->b.p;
}

/// Sends the message in `captured`, a pair made by `captureSend`, to the program, and returns a Task that succeeds with
/// `()`. This is the body of the Task that `Platform.sendToApp` returns, called on each run.
///
/// The kernel receives every message as a heap word, but a program whose message kind is Int, Float or Char takes its
/// messages raw, so the message is first converted to the program's message kind. Effect managers written in C++ do not
/// send through this kernel. They call `PlatformRuntime` themselves, which takes a raw message as it is.
HPointer sendToAppBody(HPointer captured) {
    HPointer router;
    HPointer msg;
    unpackSend(captured, router, msg);
    auto& runtime = Elm::Platform::PlatformRuntime::instance();
    runtime.sendToApp(router, Elm::Platform::toKind(Elm::Platform::boxedSlot(msg), runtime.msgKind()));
    return Elm::Platform::Scheduler::instance().taskSucceed(alloc::unit());
}

/// Puts the message in `captured`, a pair made by `captureSend`, in the mailbox of the effect manager its router
/// belongs to, and returns a Task that succeeds with `()`. The message is dropped if the manager's process has ended.
/// This is the body of the Task that `Platform.sendToSelf` returns, called on each run.
HPointer sendToSelfBody(HPointer captured) {
    HPointer router;
    HPointer msg;
    unpackSend(captured, router, msg);
    return Elm::Platform::PlatformRuntime::instance().sendToSelf(router, msg);
}

} // namespace

extern "C" {

HPtr Elm_Kernel_Platform_batch(HPtr commands) {
    uint64_t commands_bits = commands.toBits();
    HPointer list = decode(commands_bits);
    std::vector<Unboxable> fields(1);
    fields[0].p = list;
    HPointer bag = alloc::custom(alloc::Fx_Node, fields, 0);
    return HPtr::fromBits(encode(bag));
}

HPtr Elm_Kernel_Platform_map(HPtr closure, HPtr cmd) {
    uint64_t closure_bits = closure.toBits();
    uint64_t cmd_bits = cmd.toBits();
    HPointer tagger = decode(closure_bits);
    HPointer bag = decode(cmd_bits);
    std::vector<Unboxable> fields(2);
    fields[0].p = tagger;
    fields[1].p = bag;
    HPointer mapped = alloc::custom(alloc::Fx_Map, fields, 0);
    return HPtr::fromBits(encode(mapped));
}

HPtr Elm_Kernel_Platform_sendToApp(HPtr router, HPtr msg) {
    HPointer captured = captureSend(router, msg);
    return HPtr::fromBits(encode(Elm::Platform::makeBinding<sendToAppBody>(captured)));
}

HPtr Elm_Kernel_Platform_sendToSelf(HPtr router, HPtr msg) {
    HPointer captured = captureSend(router, msg);
    return HPtr::fromBits(encode(Elm::Platform::makeBinding<sendToSelfBody>(captured)));
}

HPtr Elm_Kernel_Platform_worker(HPtr impl) {
    uint64_t impl_bits = impl.toBits();
    HPointer implHP = decode(impl_bits);
    HPointer result = Elm::Platform::PlatformRuntime::instance().initWorker(implHP);
    return HPtr::fromBits(encode(result));
}

HPtr Elm_Kernel_Platform_leaf(HPtr home, HPtr value) {
    uint64_t home_bits = home.toBits();
    uint64_t value_bits = value.toBits();
    HPointer homeHP = decode(home_bits);
    HPointer valueHP = decode(value_bits);
    std::vector<Unboxable> fields(2);
    fields[0].p = homeHP;
    fields[1].p = valueHP;
    HPointer bag = alloc::custom(alloc::Fx_Leaf, fields, 0);
    return HPtr::fromBits(encode(bag));
}

/// Returns an `Fx_Leaf` for the effect manager named by the String `home`, holding `v` raw. A GC point; `home` is
/// rooted for it.
///
/// `kind` is the slot kind of `v` and must be 1 for an Int, 2 for a Float or 3 for a Char, which is not checked.
static HPtr leafRaw(HPtr home, Unboxable v, u8 kind) {
    std::vector<Unboxable> fields(2);
    fields[0].p = decode(home.toBits());
    fields[1] = v;
    // The kind of field 1 is in bits 2 and 3 of the mask.
    HPointer bag = alloc::custom(alloc::Fx_Leaf, fields, static_cast<u64>(kind) << 2);
    return HPtr::fromBits(encode(bag));
}

HPtr Elm_Kernel_Platform_leaf_Int(HPtr home, int64_t v) { return leafRaw(home, alloc::unboxedInt(v), 1); }

HPtr Elm_Kernel_Platform_leaf_Float(HPtr home, double v) { return leafRaw(home, alloc::unboxedFloat(v), 2); }

HPtr Elm_Kernel_Platform_leaf_Char(HPtr home, uint64_t c_raw) {
    return leafRaw(home, alloc::unboxedChar(static_cast<uint32_t>(c_raw & 0xFFFFFFFFu)), 3);
}

HPtr Elm_Kernel_Platform_registerIncomingPort(HPtr name, int64_t typeId) {
    Elm::Platform::PortRuntime::instance().registerIncoming(portNameOf(name), static_cast<uint32_t>(typeId));
    return HPtr::fromBits(encode(alloc::unit()));
}

HPtr Elm_Kernel_Platform_registerOutgoingPort(HPtr name, int64_t typeId) {
    Elm::Platform::PortRuntime::instance().registerOutgoing(portNameOf(name), static_cast<uint32_t>(typeId));
    return HPtr::fromBits(encode(alloc::unit()));
}

HPtr Elm_Kernel_Platform_registerFlagsType(int64_t typeId) {
    Elm::Platform::PlatformRuntime::instance().setFlagsType(static_cast<uint32_t>(typeId));
    return HPtr::fromBits(encode(alloc::unit()));
}

HPtr Elm_Kernel_Platform_registerFlagsInit(HPtr thunk) {
    Elm::Platform::PlatformRuntime::instance().setFlagsInit(decode(thunk.toBits()));
    return HPtr::fromBits(encode(alloc::unit()));
}

} // extern "C"
