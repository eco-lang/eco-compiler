//===- GCExports.cpp - C-linkage exports for the GC module ----------------===//
//
// Neither definition says `extern "C"`. Each takes its C linkage from its declaration in `KernelExports.h`, which must
// therefore be included before them.
//
//===----------------------------------------------------------------------===//

#include "KernelExports.h"
#include "GC.hpp"

using namespace Eco::Kernel;
using Elm::HPtr;

HPtr Eco_Kernel_GC_minorGC() {
    ECO_KERNEL_GUARD( return HPtr::fromBits(GC::minorGC()); )
}

HPtr Eco_Kernel_GC_majorGC() {
    ECO_KERNEL_GUARD( return HPtr::fromBits(GC::majorGC()); )
}
