//===- PlatformExports.cpp - C-linkage exports for Platform module ---------===//
//
// Each export decodes its arguments, then either builds a node of an effect bag or forwards to
// `PlatformRuntime` or `PortRuntime`. A bag node is a Custom whose constructor is an `FxBagTag` value:
// `Fx_Leaf` holds the home and the value, `Fx_Node` the list of bags, and `Fx_Map` the tagger and the inner
// bag. Every field is boxed except an `Fx_Leaf` value made by `leaf_Int`, `leaf_Float` or `leaf_Char`: an
// outgoing port's Int, Float or Char payload, kept raw with its slot kind (PORT_002, REP_BOX_001). The
// registration exports return Unit.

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

// Returns a copy of the port name `name`, "" for an embedded constant. Taken before a registration, which
// may collect; toStdString itself does not allocate on the Elm heap.
std::string portNameOf(HPtr name) {
    HPointer nameHP = decode(name.toBits());
    void* namePtr = (nameHP.ptr_ind != 0) ? nullptr : Allocator::resolveFast(nameHP);
    return namePtr ? Elm::StringOps::toStdString(namePtr) : std::string();
}

// `Platform.sendToApp` and `sendToSelf` return Tasks, as in elm/core: a call builds a Task over
// `( router, msg )` and sends nothing; the message goes out each time the Task runs (KERNEL_TASK_IO_001).
// Until 2026-11-06 both sent at once, when called.

// Returns the `( router, msg )` a send Task captures. Allocates.
HPointer captureSend(HPtr router, HPtr msg) {
    Unboxable r;
    Unboxable m;
    r.p = decode(router.toBits());
    m.p = decode(msg.toBits());
    return alloc::tuple2(r, m, 0);
}

// Reads the router and the message out of a send Task's captured tuple.
void unpackSend(HPointer captured, HPointer& router, HPointer& msg) {
    Tuple2* t = static_cast<Tuple2*>(Allocator::resolveFast(captured));
    router = t->a.p;
    msg = t->b.p;
}

// The body of a `sendToApp` Task: sends the message to the program, then succeeds with `()`. The kernel's ABI is
// boxed, so the message is converted to the program's message kind (PLAT_MSG_001). Natively this kernel is called
// by no effect manager: the eco/system managers' Elm `onSelfMsg` bodies that call `Platform.sendToApp` are the JS
// target's, replaced natively by C++ managers (plans/primitive-boxing-zero.md §6.1).
HPointer sendToAppBody(HPointer captured) {
    HPointer router;
    HPointer msg;
    unpackSend(captured, router, msg);
    auto& runtime = Elm::Platform::PlatformRuntime::instance();
    runtime.sendToApp(router, Elm::Platform::toKind(Elm::Platform::boxedSlot(msg), runtime.msgKind()));
    return Elm::Platform::Scheduler::instance().taskSucceed(alloc::unit());
}

// The body of a `sendToSelf` Task: puts the message in the manager's mailbox, then succeeds with `()`.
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

// An `Fx_Leaf` of `home` and the raw value `v` of slot kind `kind` (1 Int, 2 Float, 3 Char), the router's encoding
// (slot 1's kind at bits 2-3 of the mask).
static HPtr leafRaw(HPtr home, Unboxable v, u8 kind) {
    std::vector<Unboxable> fields(2);
    fields[0].p = decode(home.toBits());
    fields[1] = v;
    HPointer bag = alloc::custom(alloc::Fx_Leaf, fields, static_cast<u64>(kind) << 2);
    return HPtr::fromBits(encode(bag));
}

HPtr Elm_Kernel_Platform_leaf_Int(HPtr home, int64_t v) { return leafRaw(home, alloc::unboxedInt(v), 1); }

HPtr Elm_Kernel_Platform_leaf_Float(HPtr home, double v) { return leafRaw(home, alloc::unboxedFloat(v), 2); }

HPtr Elm_Kernel_Platform_leaf_Char(HPtr home, uint64_t c_raw) {
    return leafRaw(home, alloc::unboxedChar(static_cast<uint32_t>(c_raw & 0xFFFFFFFFu)), 3);
}

// The port and flags registrations are called from the generated @__eco_register_ports preamble before
// Platform.worker runs (CGEN_101). A port name is the bare port name; PortRuntime rejects a duplicate (PORT_001).
// A name that is an embedded constant (the empty String) registers as "". A type id names an entry of the
// program's type graph (plans/native-port-values.md).

HPtr Elm_Kernel_Platform_registerIncomingPort(HPtr name, int64_t typeId) {
    Elm::Platform::PortRuntime::instance().registerIncoming(portNameOf(name), static_cast<uint32_t>(typeId));
    return HPtr::fromBits(encode(alloc::unit()));
}

HPtr Elm_Kernel_Platform_registerOutgoingPort(HPtr name, int64_t typeId) {
    Elm::Platform::PortRuntime::instance().registerOutgoing(portNameOf(name), static_cast<uint32_t>(typeId));
    return HPtr::fromBits(encode(alloc::unit()));
}

// The type of the flags a host gives the program (PORT_007).
HPtr Elm_Kernel_Platform_registerFlagsType(int64_t typeId) {
    Elm::Platform::PlatformRuntime::instance().setFlagsType(static_cast<uint32_t>(typeId));
    return HPtr::fromBits(encode(alloc::unit()));
}

// The closure `() -> flags` an eco/system Environment program's flags come from; initWorker calls it with unit.
HPtr Elm_Kernel_Platform_registerFlagsInit(HPtr thunk) {
    Elm::Platform::PlatformRuntime::instance().setFlagsInit(decode(thunk.toBits()));
    return HPtr::fromBits(encode(alloc::unit()));
}

} // extern "C"
