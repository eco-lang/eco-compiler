//===- NativeDriverExports.cpp - C-linkage exports for NativeDriver -------===//

#include "KernelExports.h"
#include "NativeDriver.hpp"

using namespace Eco::Kernel;
using Elm::HPtr;

HPtr Eco_Kernel_NativeDriver_lowerAndLink(int64_t optLevel,
                                          int64_t splitCodegen,
                                          int64_t parallelOpt, HPtr mlirPath,
                                          HPtr outputPath, HPtr rootModule) {
    ECO_KERNEL_GUARD(
        return HPtr::fromBits(NativeDriver::lowerAndLink(
            optLevel, splitCodegen, parallelOpt, mlirPath.toBits(),
            outputPath.toBits(), rootModule.toBits()));
    )
}

HPtr Eco_Kernel_NativeDriver_lowerAndLinkBytes(HPtr bytes, HPtr outputPath) {
    ECO_KERNEL_GUARD(
        return HPtr::fromBits(
            NativeDriver::lowerAndLinkBytes(bytes.toBits(), outputPath.toBits()));
    )
}

HPtr Eco_Kernel_NativeDriver_lowerToJar(HPtr mlirPath, HPtr jarPath, HPtr rootModule) {
    ECO_KERNEL_GUARD(
        return HPtr::fromBits(NativeDriver::lowerToJar(
            mlirPath.toBits(), jarPath.toBits(), rootModule.toBits()));
    )
}
