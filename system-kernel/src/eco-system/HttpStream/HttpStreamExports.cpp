//===- HttpStreamExports.cpp - C exports of Eco.Kernel.HttpStream ---------===//
//
// Elm code compiled to native code calls a kernel function by its C symbol. This file defines the one symbol of
// `Eco.Kernel.HttpStream`, the kernel module through which `Http.Stream` sends HTTP requests, whose bodies may be
// streams.
//
// An Elm Task is a value that does nothing until it runs, so the function here sends nothing. It makes a Task whose
// body is `httpStreamSendBody` (HttpStream.hpp), which does the work. A body receives one captured value, its payload,
// so the four Elm arguments are packed into nested tuples in the layout that function documents.
//
//===----------------------------------------------------------------------===//

#include "eco-system/HttpStream/HttpStream.hpp"

using namespace Eco::System;

extern "C" {

/// Returns a Task that makes the HTTP request the arguments describe, anew each time it runs. In Elm:
///
///     send : ( String, String, Int ) -> List Http.Header -> ( Int, String, ( Bytes, Int ) ) -> Bool
///         -> Task Never ( Int, String, ( ( Int, String, String ), List ( String, String ), Int ) )
///
/// The arguments and the result are the bits of heap words, the Bool `discard` included. `httpStreamSendBody` says what
/// the fields of `request`, `body` and the Task's result mean, and which requests are refused without being sent;
/// `discard` is its `discardNon2xx`.
///
/// A GC point. The arguments are rooted here, but the caller's own copies of them are not. A C++ exception while the
/// Task is being made ends the process.
uint64_t Eco_Kernel_HttpStream_send(uint64_t request, uint64_t headers, uint64_t body,
                                    uint64_t discard) {
    ECO_KERNEL_GUARD(
        HPointer requestHP = dec(request);
        HPointer headersHP = dec(headers);
        HPointer bodyHP = dec(body);
        HPointer discardHP = dec(discard);
        HPointer a = alloc::listNil();
        HPointer b = alloc::listNil();
        Elm::StackRootGuard g({&requestHP, &headersHP, &bodyHP, &discardHP, &a, &b});
        a = alloc::tuple2(alloc::boxed(requestHP), alloc::boxed(headersHP), 0);
        b = alloc::tuple2(alloc::boxed(bodyHP), alloc::boxed(discardHP), 0);
        HPointer payload = alloc::tuple2(alloc::boxed(a), alloc::boxed(b), 0);
        return enc(makeAsyncBinding<httpStreamSendBody>(payload));
    )
}

} // extern "C"
