//===- CrashExports.cpp - C-linkage exports for Crash module --------------===//

#include "KernelExports.h"
#include "Crash.hpp"

using namespace Eco::Kernel;
using Elm::HPtr;

HPtr Eco_Kernel_Crash_crash(HPtr message) {
    ECO_KERNEL_GUARD( return HPtr::fromBits(Crash::crash(message.toBits())); )
}

// The variants a call whose result is an Int, Float or Char uses (plans/primitive-boxing-elimination.md step 2): the
// same crash, declared with that primitive result, so that the call's result needs no unbox and the join with the
// call's other branch no box.

int64_t Eco_Kernel_Crash_crash_Int(HPtr message) {
    ECO_KERNEL_GUARD( return static_cast<int64_t>(Crash::crash(message.toBits())); )
}

double Eco_Kernel_Crash_crash_Float(HPtr message) {
    ECO_KERNEL_GUARD( return static_cast<double>(Crash::crash(message.toBits())); )
}

uint32_t Eco_Kernel_Crash_crash_Char(HPtr message) {
    ECO_KERNEL_GUARD( return static_cast<uint32_t>(Crash::crash(message.toBits())); )
}
