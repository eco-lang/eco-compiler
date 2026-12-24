//===- CrashExports.cpp - C-linkage exports for Crash module --------------===//

#include "KernelExports.h"
#include "Crash.hpp"

using namespace Eco::Kernel;
using Elm::HPtr;

HPtr Eco_Kernel_Crash_crash(HPtr message) {
    ECO_KERNEL_GUARD( return HPtr::fromBits(Crash::crash(message.toBits())); )
}

// `Crash::crash` is declared to return a word but never returns, so the casts below never run. They only give each
// `return` its function's result type.

int64_t Eco_Kernel_Crash_crash_Int(HPtr message) {
    ECO_KERNEL_GUARD( return static_cast<int64_t>(Crash::crash(message.toBits())); )
}

double Eco_Kernel_Crash_crash_Float(HPtr message) {
    ECO_KERNEL_GUARD( return static_cast<double>(Crash::crash(message.toBits())); )
}

uint32_t Eco_Kernel_Crash_crash_Char(HPtr message) {
    ECO_KERNEL_GUARD( return static_cast<uint32_t>(Crash::crash(message.toBits())); )
}
