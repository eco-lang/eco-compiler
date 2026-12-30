//===- HttpServerExports.cpp - C exports of Eco.Kernel.HttpServer ---------===//
//
// The Elm module `Http.Server` starts servers, answers their requests and closes them through the kernel module
// `Eco.Kernel.HttpServer`. Natively compiled Elm code calls a kernel function by its C symbol, and this file defines
// those symbols.
//
// Each function only makes a Task. The work is done by a *body*, declared in HttpServer.hpp, which is called each time
// the Task runs and is given one captured value, the *payload*. A function therefore packs its arguments into the
// payload that its body documents, and binds the two together. Nothing checks that both sides agree on its layout.
//
// An Int argument arrives as an `int64_t`, and any other as the bits of a heap word, in a `uint64_t`. A payload of
// several values is a tuple, or a tuple of tuples, whose mask gives the kind of each slot in two bits, slot 0 lowest:
// 0 is a heap word and 1 a raw Int. So 0x4 marks the second slot as an Int, and 0x5 the first two. The payload of
// `takeUpgrade` is its one Int, captured raw, with no heap object of its own.
//
// Every function here allocates on the Elm heap, and an allocation may move objects. A heap word that is needed after
// one is therefore rooted first. A C++ exception inside a function ends the process, as `ECO_KERNEL_GUARD` describes.
//
// `Http.Server` also names `attachRequestListener` and `holdRequest`, which only the JavaScript kernel has.
//
//===----------------------------------------------------------------------===//

#include "eco-system/HttpServer/HttpServer.hpp"

using namespace Eco::System;

extern "C" {

// createServer : String -> Int -> Task ( String, String ) ( Int, String, Int )
/// Returns a Task that starts a server listening on `host` and `port`, as `httpServerCreateServerBody` describes.
uint64_t Eco_Kernel_HttpServer_createServer(uint64_t host, int64_t port) {
    ECO_KERNEL_GUARD(
        HPointer hostHP = dec(host);
        Elm::StackRootGuard g(&hostHP);
        HPointer payload = alloc::tuple2(alloc::boxed(hostHP), alloc::unboxedInt(port), 0x4);
        return enc(makeAsyncBinding<httpServerCreateServerBody>(payload));
    )
}

// respond : Int -> Int -> List ( String, List String ) -> Bytes -> Task Never ()
/// Returns a Task that answers the request with response key `key`, as `httpServerRespondBody` describes.
uint64_t Eco_Kernel_HttpServer_respond(int64_t key, int64_t status, uint64_t headers,
                                       uint64_t body) {
    ECO_KERNEL_GUARD(
        HPointer headersHP = dec(headers);
        HPointer bodyHP = dec(body);
        HPointer ks = alloc::listNil();
        HPointer hb = alloc::listNil();
        Elm::StackRootGuard g({&headersHP, &bodyHP, &ks, &hb});
        // The inner tuples are not made inside the outer call's arguments: whichever was made first would be
        // unrooted while the other was allocated.
        ks = alloc::tuple2(alloc::unboxedInt(key), alloc::unboxedInt(status), 0x5);
        hb = alloc::tuple2(alloc::boxed(headersHP), alloc::boxed(bodyHP), 0);
        HPointer payload = alloc::tuple2(alloc::boxed(ks), alloc::boxed(hb), 0);
        return enc(makeAsyncBinding<httpServerRespondBody>(payload));
    )
}

// respondHtml : Int -> Int -> List ( String, List String ) -> Bool -> Html.Dom.Node -> Task Never ()
/// Returns a Task that answers the request with response key `key` with the HTML text of `node`, as
/// `httpServerRespondHtmlBody` describes. `doctype` is the word of a Bool.
uint64_t Eco_Kernel_HttpServer_respondHtml(int64_t key, int64_t status, uint64_t headers,
                                           uint64_t doctype, uint64_t node) {
    ECO_KERNEL_GUARD(
        HPointer headersHP = dec(headers);
        HPointer doctypeHP = dec(doctype);
        HPointer nodeHP = dec(node);
        HPointer ks = alloc::listNil();
        HPointer hdn = alloc::listNil();
        Elm::StackRootGuard g({&headersHP, &doctypeHP, &nodeHP, &ks, &hdn});
        ks = alloc::tuple2(alloc::unboxedInt(key), alloc::unboxedInt(status), 0x5);
        hdn = alloc::tuple3(alloc::boxed(headersHP), alloc::boxed(doctypeHP), alloc::boxed(nodeHP), 0);
        HPointer payload = alloc::tuple2(alloc::boxed(ks), alloc::boxed(hdn), 0);
        return enc(makeAsyncBinding<httpServerRespondHtmlBody>(payload));
    )
}

// createServerWith : ( ( String, Int ), ( Int, Int ) ) -> Maybe ( String, String )
//     -> ( ( Int, Int, Int ), ( Int, Int, Int ) ) -> Task ( String, String ) ( Int, String, Int )
/// Returns a Task that starts a server with explicit protocols, limits and, optionally, TLS, as
/// `httpServerCreateServerWithBody` describes. That comment also gives the parts of `target`, `tls` and `limits`.
uint64_t Eco_Kernel_HttpServer_createServerWith(uint64_t target, uint64_t tls, uint64_t limits) {
    ECO_KERNEL_GUARD(
        HPointer targetHP = dec(target);
        HPointer tlsHP = dec(tls);
        HPointer limitsHP = dec(limits);
        Elm::StackRootGuard g({&targetHP, &tlsHP, &limitsHP});
        HPointer payload =
            alloc::tuple3(alloc::boxed(targetHP), alloc::boxed(tlsHP), alloc::boxed(limitsHP), 0);
        return enc(makeAsyncBinding<httpServerCreateServerWithBody>(payload));
    )
}

// closeServer : Int -> Int -> Task Never ()
/// Returns a Task that closes the server `serverId`, as `httpServerCloseServerBody` describes.
uint64_t Eco_Kernel_HttpServer_closeServer(int64_t serverId, int64_t deadlineMs) {
    ECO_KERNEL_GUARD(
        HPointer payload =
            alloc::tuple2(alloc::unboxedInt(serverId), alloc::unboxedInt(deadlineMs), 0x5);
        return enc(makeAsyncBinding<httpServerCloseServerBody>(payload));
    )
}

// takeUpgrade : Int -> Task ( String, String )
//     ( Int, ( String, String, String ), ( List ( String, List String ), Bool, ( Int, String, Int ) ) )
/// Returns a Task that takes over the upgrade request with response key `key` for a WebSocket handshake, as
/// `httpServerTakeUpgradeBody` describes.
uint64_t Eco_Kernel_HttpServer_takeUpgrade(int64_t key) {
    ECO_KERNEL_GUARD(
        return enc(makeBindingRaw<httpServerTakeUpgradeBody>(static_cast<uint64_t>(key), Elm::PK_Int));
    )
}

} // extern "C"
