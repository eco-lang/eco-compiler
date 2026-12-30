//===- CharExports.cpp - C-linkage exports for Char module -----------------===//

#include "../KernelExports.h"
#include "Char.hpp"

using namespace Elm::Kernel;

extern "C" {

// Checks the range on all 64 bits, before the cast, so a code of 2^32 or more is not truncated into range. The result
// must agree with the inline lowering of `eco.char.fromInt`, and it matches elm/core's JavaScript kernel.
uint32_t Elm_Kernel_Char_fromCode(int64_t code) {
    if (code < 0 || code > 0x10FFFF) return 0xFFFDu;
    return static_cast<uint32_t>(code);
}

// Why a Char parameter is masked. This holds for every Char parameter in this file.
//
// Native code passes a Char as a 32-bit argument. That sets the low half of the 64-bit argument register and leaves
// the upper half unspecified: it can hold bits of an earlier value. A `uint64_t` parameter receives the whole
// register, so the upper half must be discarded, which the mask does explicitly. The wider type is not itself a
// protection: a `uint32_t` parameter would receive only the low half and need no mask.
int64_t Elm_Kernel_Char_toCode(uint64_t c_raw) {
    return static_cast<int64_t>(static_cast<uint32_t>(c_raw & 0xFFFFFFFFu));
}

uint32_t Elm_Kernel_Char_toLower(uint64_t c_raw) {
    char32_t result = Char::toLower(static_cast<char32_t>(c_raw & 0xFFFFFFFFu));
    return static_cast<uint32_t>(result);
}

uint32_t Elm_Kernel_Char_toUpper(uint64_t c_raw) {
    char32_t result = Char::toUpper(static_cast<char32_t>(c_raw & 0xFFFFFFFFu));
    return static_cast<uint32_t>(result);
}

uint32_t Elm_Kernel_Char_toLocaleLower(uint64_t c_raw) {
    char32_t result = Char::toLocaleLower(static_cast<char32_t>(c_raw & 0xFFFFFFFFu));
    return static_cast<uint32_t>(result);
}

uint32_t Elm_Kernel_Char_toLocaleUpper(uint64_t c_raw) {
    char32_t result = Char::toLocaleUpper(static_cast<char32_t>(c_raw & 0xFFFFFFFFu));
    return static_cast<uint32_t>(result);
}

} // extern "C"
