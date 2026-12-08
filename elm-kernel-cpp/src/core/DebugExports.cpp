//===- DebugExports.cpp - C-linkage exports for Debug module ---------------===//
//
// Defines the elm/core `Debug` kernel functions declared in `KernelExports.h`. `Debug.log` output goes to the
// calling thread's print destination, which `eco_set_output_stream` in `RuntimeExports.h` sets. The
// `Debug.todo` message goes to stderr, since the process exits before a capture stream is ever read.

#include "../KernelExports.h"
#include "../ExportHelpers.hpp"
#include "allocator/Heap.hpp"
#include "allocator/HeapHelpers.hpp"
#include "allocator/RuntimeExports.h"
#include "allocator/StringOps.hpp"

#include <cstdio>
#include <cstring>
#include <cstdlib>

using namespace Elm;
using namespace Elm::Kernel;

namespace {

// Returns the String at address `ptr` as UTF-8, as `StringOps::toStdString` converts it.
std::string elmStringToStd(void* ptr) {
    return Elm::StringOps::toStdString(ptr);
}

} // anonymous namespace

extern "C" {

HPtr Elm_Kernel_Debug_log(HPtr tag, HPtr value) {
    uint64_t tag_bits = tag.toBits();
    std::string tagStr = elmStringToStd(Elm::Kernel::Export::toPtr(tag_bits));

    eco_output_text(tagStr.c_str());
    eco_output_text(": ");
    eco_print_elm_value(value);
    eco_output_text("\n");

    return value;
}

HPtr Elm_Kernel_Debug_todo(HPtr message) {
    uint64_t message_bits = message.toBits();
    std::string msgStr = elmStringToStd(Elm::Kernel::Export::toPtr(message_bits));
    // Straight to stderr, not eco_output_text: under output capture (the JIT runner) the thread's print
    // destination is a stream nobody reads once the process has exited (DEBUG-01).
    std::fprintf(stderr, "Debug.todo: %s\n", msgStr.c_str());
    std::fflush(stderr);
    // exit, not abort: a SIGABRT handler, such as the one LLVM installs, would add its own report. Through
    // eco_terminate_process, which on Windows avoids ExitProcess's teardown hang (CRASH-01).
    eco_terminate_process(1);
}

// The symbol used when Debug.toString is a function value (a kernel closure). Its MLIR declaration has one
// parameter, so it takes exactly one, and it prints with the untyped printer.
HPtr Elm_Kernel_Debug_toString(HPtr value) {
    return eco_value_to_string_typed(value, -1);
}

// A separate symbol from Elm_Kernel_Debug_toString, so the closure path never reads a type id it was not
// given, as a one-argument call into a two-parameter function would.
HPtr Elm_Kernel_Debug_toString_typed(HPtr value, int64_t type_id) {
    return eco_value_to_string_typed(value, type_id);
}

// `Debug.toString` of an Int (Float, Char) the compiler passes raw with its type id
// (plans/primitive-boxing-elimination.md step 7b): printed from its slot, without a box.
HPtr Elm_Kernel_Debug_toString_typed_Int(int64_t v, int64_t type_id) {
    return eco_value_to_string_typed_slot(static_cast<uint64_t>(v), 1, type_id);
}

HPtr Elm_Kernel_Debug_toString_typed_Float(double v, int64_t type_id) {
    uint64_t bits;
    std::memcpy(&bits, &v, sizeof bits);
    return eco_value_to_string_typed_slot(bits, 2, type_id);
}

// The Char (a code point) arrives as uint64_t, and only its low 32 bits are used.
HPtr Elm_Kernel_Debug_toString_typed_Char(uint64_t c_raw, int64_t type_id) {
    return eco_value_to_string_typed_slot(c_raw & 0xFFFFFFFFull, 3, type_id);
}

// `Debug.todo` at a call whose result is an Int (Float, Char), selected by the call's result type
// (plans/primitive-boxing-elimination.md step 7b): the same crash, declared with that primitive result, so that
// each result type has its own symbol (F4) and the result is never boxed.
int64_t Elm_Kernel_Debug_todo_Int(HPtr message) { Elm_Kernel_Debug_todo(message); }

double Elm_Kernel_Debug_todo_Float(HPtr message) { Elm_Kernel_Debug_todo(message); }

uint32_t Elm_Kernel_Debug_todo_Char(HPtr message) { Elm_Kernel_Debug_todo(message); }

} // extern "C"
