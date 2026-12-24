// The garbage collector finds some of its roots by walking the machine stack, with the frame walker that
// StackUnwind.hpp declares. The programs built from this directory link the real allocator, but they have no code
// made by the Eco compiler, so they have no stack-map records, the compiler's lists of where a frame's heap pointers
// are, and no frame in which a walk could find a root. This file is linked in place of StackUnwind.cpp. It defines
// the functions of that header with no unwinder behind them, so that the programs need none.
//
// A collection looks up the stack map first, and with no records there it does not start a walk. Any walk made with
// `walkFrames` has one frame. A new cursor is at a frame whose instruction, stack and frame pointers read as 0 and
// whose registers cannot be read, and `stepHost` always says that this frame is the outermost. No JIT code is ever
// reported either, because `JitCode::add` records nothing.
//
// So a program linked with this file must root each heap pointer that it keeps across a collection in some way other
// than a stack map, such as in the `RootSet`. Nothing here reports one that is held only in a local variable.
//
// The build defines `ECO_STUB_UNWIND` for this file and for the allocator. With it `captureHere` leaves a `Context`
// as it was, which is harmless because no cursor here reads its `Context`, and `ECO_FP_WALK` is 0.
#include "StackUnwind.hpp"

namespace Elm::StackUnwind {
/// The state of a cursor, which is empty because every cursor here is at the same made-up frame.
struct Cursor::Impl {};
Cursor::Cursor(Context&, Walk) : impl_(new Impl) {}
Cursor::~Cursor() = default;
bool Cursor::fastMode() const { return false; }
FpStep Cursor::stepFramePointer(const StackBounds&) { return FpStep::Corrupt; }
HostStep Cursor::stepHost() { return HostStep::Outermost; }
uintptr_t Cursor::ip() const { return 0; }
uintptr_t Cursor::sp() const { return 0; }
uintptr_t Cursor::fp() const { return 0; }
// Unlike what the header promises, this sets `out` to 0 when it fails, which is always.
bool Cursor::getRegister(uint16_t, uintptr_t& out) const { out = 0; return false; }
const Cursor::Counters& Cursor::counters() const {
    // Shared by all cursors, since no cursor here counts anything.
    static const Counters zero;
    return zero;
}
bool privateUnwinderLinked() { return false; }
bool currentThreadStackBounds(StackBounds&) { return false; }
namespace JitCode {
// Unlike what the header promises, this returns 0, and it checks none of its arguments. `remove` accepts any id.
uint64_t add(uintptr_t, uintptr_t, Kind) { return 0; }
void remove(uint64_t) {}
bool contains(uintptr_t) { return false; }
Kind kindAt(uintptr_t) { return Kind::None; }
bool any() { return false; }
}  // namespace JitCode
}  // namespace Elm::StackUnwind
