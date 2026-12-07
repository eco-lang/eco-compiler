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
#include <cstdlib>

using namespace Elm;
using namespace Elm::Kernel;

namespace {

struct DebugTodoException {
    std::string message;
};

thread_local bool s_catchDebugTodo = false;

// Returns the String at address `ptr` as UTF-8, as `StringOps::toStdString` converts it.
std::string elmStringToStd(void* ptr) {
    return Elm::StringOps::toStdString(ptr);
}

} // anonymous namespace

extern "C" HPtr eco_apply_closure(HPtr closure, uint64_t* args, uint32_t num_args);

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
    if (s_catchDebugTodo) {
        throw DebugTodoException{std::move(msgStr)};
    }
    // Straight to stderr, not eco_output_text: under output capture (the JIT runner) the thread's print
    // destination is a stream nobody reads once the process has exited (DEBUG-01).
    std::fprintf(stderr, "Debug.todo: %s\n", msgStr.c_str());
    std::fflush(stderr);
    // exit, not abort: a SIGABRT handler, such as the one LLVM installs, would add its own report. Through
    // eco_terminate_process, which on Windows avoids ExitProcess's teardown hang (CRASH-01).
    eco_terminate_process(1);
}

// Implements `elm-explorations/test`'s `Elm_Kernel_Test_runThunk : (() -> a) -> Result String a`.
// Runs `thunk ()` and converts a `Debug.todo` panic inside the thunk into `Err message` so test
// runners can report it as a failed test rather than terminating the process.
HPtr Elm_Kernel_Test_runThunk(HPtr thunk) {
    struct CatchGuard {
        bool prev;
        CatchGuard() : prev(s_catchDebugTodo) { s_catchDebugTodo = true; }
        ~CatchGuard() { s_catchDebugTodo = prev; }
    } guard;
    try {
        uint64_t args[1] = { Export::encode(alloc::unit()) };
        HPtr value = eco_apply_closure(thunk, args, 1);
        return HPtr::fromBits(Export::encode(alloc::ok(alloc::boxed(Export::decode(value.toBits())), true)));
    } catch (const DebugTodoException& ex) {
        HPointer msg = alloc::allocStringFromUTF8(ex.message);
        return HPtr::fromBits(Export::encode(alloc::err(alloc::boxed(msg), true)));
    }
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

} // extern "C"
