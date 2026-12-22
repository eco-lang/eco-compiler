//===- HashExports.cpp - C-linkage exports for Hash ----------------------===//

#include "KernelExports.h"
#include "ExportHelpers.hpp"
#include "Hash.hpp"
#include "allocator/BytesOps.hpp"

#include <string>

using namespace Eco::Kernel;
using Elm::HPtr;

int64_t Eco_Kernel_Hash_stringWithSeed(int64_t seed, HPtr str) {
    ECO_KERNEL_GUARD( return Hash::stringWithSeed(Export::toPtr(str.toBits()), seed); )
}

int64_t Eco_Kernel_Hash_string64(int64_t seed, HPtr str) {
    ECO_KERNEL_GUARD( return Hash::string64(Export::toPtr(str.toBits()), seed); )
}

HPtr Eco_Kernel_Hash_bytes128(HPtr bytes) {
    ECO_KERNEL_GUARD(
        char out[32];
        {
            // The view is read before the String is allocated, so no collection moves it.
            auto v = Elm::alloc::byteBufferView(
                Elm::alloc::resolveBytesOrNull(Export::decode(bytes.toBits())));
            Hash::bytes128Hex(v.data, v.length, out);
        }
        return HPtr::fromBits(Export::encode(Elm::alloc::allocStringFromUTF8(std::string(out, 32))));
    )
}

HPtr Eco_Kernel_Hash_executableHash() {
    ECO_KERNEL_GUARD(
        return HPtr::fromBits(Export::encode(Elm::alloc::allocStringFromUTF8(Hash::executableHashHex())));
    )
}
