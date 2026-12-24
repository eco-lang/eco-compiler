//===- DebugExports.cpp - C-linkage exports for Debug module ---------------===//
//
// Defines the elm/core `Debug` kernel functions declared in `KernelExports.h`. Values are turned into text by the
// printers of `RuntimeExports.h`.
//
// A heap value does not record the names of its constructors or record fields. They are in the program's type graph,
// so a caller that knows the type of a value passes its id in that graph, and a caller that does not gets the untyped
// printer, which works from the heap representation alone. `Debug.log` here has no type id and always prints untyped.
//
// `Debug.log` writes to the calling thread's print destination, which `eco_set_output_stream` sets.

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

/// Returns a copy of the String at address `ptr` in UTF-8, as `StringOps::toStdString` converts it. A null `ptr`, which
/// is what the empty String constant resolves to, gives an empty string.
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
    // Not `eco_output_text`, which `Debug.log` uses: text in a capture stream may be lost when the process ends.
    std::fprintf(stderr, "Debug.todo: %s\n", msgStr.c_str());
    std::fflush(stderr);
    // Not `abort`: a SIGABRT handler, such as the one LLVM installs, would add its own report. Not `std::exit`
    // either: on Windows its teardown can hang, which `eco_terminate_process` avoids.
    eco_terminate_process(1);
}

// Takes the value alone, as `Debug.toString` does in Elm, so that a closure over this symbol can be applied to one
// argument. The negative type id selects the untyped printer.
HPtr Elm_Kernel_Debug_toString(HPtr value) {
    return eco_value_to_string_typed(value, -1);
}

// A separate symbol from `Elm_Kernel_Debug_toString`, because a one-argument call into this function would read a
// type id that was never passed.
HPtr Elm_Kernel_Debug_toString_typed(HPtr value, int64_t type_id) {
    return eco_value_to_string_typed(value, type_id);
}

// The three variants below print a primitive from its raw bits, so that no box is made for it. The second argument of
// `eco_value_to_string_typed_slot` is the slot kind that says how to read the bits: 1 for an Int, 2 for a Float and 3
// for a Char.
HPtr Elm_Kernel_Debug_toString_typed_Int(int64_t v, int64_t type_id) {
    return eco_value_to_string_typed_slot(static_cast<uint64_t>(v), 1, type_id);
}

HPtr Elm_Kernel_Debug_toString_typed_Float(double v, int64_t type_id) {
    uint64_t bits;
    std::memcpy(&bits, &v, sizeof bits);
    return eco_value_to_string_typed_slot(bits, 2, type_id);
}

// The mask drops the upper half of `c_raw`, which the caller may leave unspecified.
HPtr Elm_Kernel_Debug_toString_typed_Char(uint64_t c_raw, int64_t type_id) {
    return eco_value_to_string_typed_slot(c_raw & 0xFFFFFFFFull, 3, type_id);
}

// The three variants below differ from `Elm_Kernel_Debug_todo` only in the C result type. Each is a symbol of its own
// because a symbol has one signature, and the call expects a raw Int, Float or Char. None has a `return`, because
// `Elm_Kernel_Debug_todo` does not return.
int64_t Elm_Kernel_Debug_todo_Int(HPtr message) { Elm_Kernel_Debug_todo(message); }

double Elm_Kernel_Debug_todo_Float(HPtr message) { Elm_Kernel_Debug_todo(message); }

uint32_t Elm_Kernel_Debug_todo_Char(HPtr message) { Elm_Kernel_Debug_todo(message); }

} // extern "C"
