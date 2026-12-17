// threaded-gc-05c D9: a no-frames StackUnwind for the heap TSan driver (the
// driver keeps every live value in RootSet roots, never in stack-map slots). Built with ECO_STUB_UNWIND, so
// captureHere (StackUnwindCapture.hpp) captures nothing and ECO_FP_WALK is 0. No JIT code exists here
// (HEAP_101): JitCode registers nothing and reports nothing.
#include "StackUnwind.hpp"

namespace Elm::StackUnwind {
struct Cursor::Impl {};
Cursor::Cursor(Context&, Walk) : impl_(new Impl) {}
Cursor::~Cursor() = default;
bool Cursor::fastMode() const { return false; }
FpStep Cursor::stepFramePointer(const StackBounds&) { return FpStep::Corrupt; }
HostStep Cursor::stepHost() { return HostStep::Outermost; }
uintptr_t Cursor::ip() const { return 0; }
uintptr_t Cursor::sp() const { return 0; }
uintptr_t Cursor::fp() const { return 0; }
bool Cursor::getRegister(uint16_t, uintptr_t& out) const { out = 0; return false; }
const Cursor::Counters& Cursor::counters() const {
    static const Counters zero;
    return zero;
}
bool privateUnwinderLinked() { return false; }
bool currentThreadStackBounds(StackBounds&) { return false; }
namespace JitCode {
uint64_t add(uintptr_t, uintptr_t, Kind) { return 0; }
void remove(uint64_t) {}
bool contains(uintptr_t) { return false; }
Kind kindAt(uintptr_t) { return Kind::None; }
bool any() { return false; }
}  // namespace JitCode
}  // namespace Elm::StackUnwind
