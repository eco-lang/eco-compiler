//===- HttpStream.cpp - eco/system kernel module HttpStream ---------------===//
//
// There are two pieces of machinery, both on the eco thread: the send body, which starts a transfer, and the drain,
// which takes the events that answer transfers off the service's queue and resumes the waiting tasks.
//
// The send body copies the whole request out of its payload into an `HttpRequestSpec` before it allocates anything on
// the Elm heap. Until then no object can move, so the payload is read without rooting any part of it.
//
// For a stream body, a channel sink is made over the transfer's upload side, and `pipeStreams` pipes the Readable into
// it with no Elm task waiting for the pipe:
//   * When the Readable ends, the sink is closed, which ends the request body.
//   * When the Readable fails, the sink is cancelled, which aborts the transfer unless it has finished.
//   * When the transfer ends first, the sink fails at a write or close that is waiting, or else at the next one. The
//     pipe then cancels the Readable, unless it had already begun to close the sink.
//
// Parking the task's resume takes a hold, which keeps the program running while the task waits. The token it is parked
// under is also the transfer's, and comes back in the event. The drain releases the hold once it has handled the
// event, or the kill handle does if it stops the event from being posted. Once the task has its result, this component
// holds nothing more for the request. Any hold taken for the response body or the pipe is the stream code's own.
//
//===----------------------------------------------------------------------===//

#include "eco-system/HttpStream/HttpStream.hpp"
#include "eco-system/HttpStream/HttpTransfer.hpp"

#include "eco-system/Core/AsyncSources.hpp"
#include "eco-system/Stream/Stream.hpp"
#include "eco-system/Stream/StreamTable.hpp"

#include "allocator/RootedSlots.hpp"
#include "platform/HttpService.hpp"

#include <exception>
#include <string>
#include <utility>

namespace Eco::System {

namespace {

// --- Copy-out (no allocation) ------------------------------------------------

/// Returns whether the Elm Bool `b` is True.
bool isElmTrue(HPointer b) {
    return ::Elm::hpBits(b) == ::Elm::hpBits(alloc::elmTrue());
}

/// Returns the Int in the tuple slot `u`, whose kind is `kind`: the slot's own bits for kind 1 (a raw Int), and
/// otherwise the value of the `ElmInt` it refers to. Does not allocate.
int64_t slotInt(const Unboxable& u, u32 kind) {
    if (kind == 1) return u.i;
    return static_cast<ElmInt*>(Allocator::resolveFast(u.p))->value;
}

/// Copies the request in `captured`, laid out as `httpStreamSendBody` says, into `spec`, and sets `streamId` to the
/// stream id of a stream body, or to -1 for any other kind of body.
///
/// `spec` must be newly made, since header fields are added to those it has. Allocates nothing on the Elm heap, so
/// `captured` need not be rooted.
void decodeSend(HPointer captured, HttpRequestSpec& spec, int64_t& streamId) {
    HPointer reqAndHeaders, bodyAndDiscard;
    {
        Tuple2* t = asTuple2(captured);
        reqAndHeaders = t->a.p;
        bodyAndDiscard = t->b.p;
    }
    HPointer req, headers;
    {
        Tuple2* t = asTuple2(reqAndHeaders);
        req = t->a.p;
        headers = t->b.p;
    }
    HPointer body, discard;
    {
        Tuple2* t = asTuple2(bodyAndDiscard);
        body = t->a.p;
        discard = t->b.p;
    }

    // ( method, url, timeoutMs )
    HPointer methodHP, urlHP;
    {
        Tuple3* t = asTuple3(req);
        methodHP = t->a.p;
        urlHP = t->b.p;
        spec.timeoutMs = slotInt(t->c, Elm::tupleFieldKind(t->header.unboxed, 2));
    }
    spec.method = toStdString(methodHP);
    spec.url = toStdString(urlHP);
    if (spec.timeoutMs < 0) spec.timeoutMs = 0;

    // An elm/http `Header` is a `Custom` with two String fields, the name and the value.
    for (alloc::ListCursor c(headers); !c.done(); c.next()) {
        void* hp = Allocator::resolveFast(c.current().p);
        Custom* h = static_cast<Custom*>(hp);
        HPointer nameHP = h->values[0].p;
        HPointer valueHP = h->values[1].p;
        spec.headers.emplace_back(toStdString(nameHP), toStdString(valueHP));
    }

    // ( bodyKind, contentType, ( bytes, streamId ) )
    HPointer contentTypeHP, inner;
    {
        Tuple3* t = asTuple3(body);
        spec.bodyKind = static_cast<int>(slotInt(t->a, Elm::tupleFieldKind(t->header.unboxed, 0)));
        contentTypeHP = t->b.p;
        inner = t->c.p;
    }
    spec.contentType = toStdString(contentTypeHP);
    HPointer bytesHP;
    {
        Tuple2* t = asTuple2(inner);
        bytesHP = t->a.p;
        streamId = slotInt(t->b, Elm::tupleFieldKind(t->header.unboxed, 1));
    }
    if (spec.bodyKind == 1) spec.bytes = toStdBytes(bytesHP);
    if (spec.bodyKind != 2) streamId = -1;

    spec.discardNon2xx = isElmTrue(discard);
}

// --- Result ------------------------------------------------------------------

/// Builds the Elm `List ( String, String )` of the fields in `hs`, in the same order. Allocates.
HPointer buildHeaderList(const HttpHeaderList& hs) {
    alloc::RootedSlots slots(hs.size());
    HPointer name = alloc::listNil();
    HPointer value = alloc::listNil();
    Elm::StackRootGuard g(&name, &value);
    for (const auto& h : hs) {
        name = alloc::allocStringFromUTF8(h.first);
        value = alloc::allocStringFromUTF8(h.second);
        slots.push(alloc::tuple2(alloc::boxed(name), alloc::boxed(value), 0));
    }
    return alloc::listFromPointers(slots);
}

/// Builds the task's result for `ev`, in the layout `httpStreamSendBody` gives, with `streamId` as the body's
/// Readable. Allocates.
///
/// The Int slots are raw. A tuple's mask has two bits of kind for each slot, so 0x1 marks the first slot as an Int and
/// 0x10 the third.
HPointer buildResult(const HttpEvent& ev, int64_t streamId) {
    HPointer statusText = alloc::listNil();
    HPointer url = alloc::listNil();
    HPointer meta = alloc::listNil();
    HPointer headers = alloc::listNil();
    HPointer mid = alloc::listNil();
    HPointer badUrl = alloc::listNil();
    Elm::StackRootGuard g({&statusText, &url, &meta, &headers, &mid, &badUrl});
    statusText = alloc::allocStringFromUTF8(ev.statusText);
    url = alloc::allocStringFromUTF8(ev.url);
    meta = alloc::tuple3(alloc::unboxedInt(ev.status), alloc::boxed(statusText),
                         alloc::boxed(url), 0x1);
    headers = buildHeaderList(ev.headers);
    mid = alloc::tuple3(alloc::boxed(meta), alloc::boxed(headers), alloc::unboxedInt(streamId),
                        0x10);
    badUrl = alloc::allocStringFromUTF8(ev.badUrl);
    return alloc::tuple3(alloc::unboxedInt(static_cast<int64_t>(ev.kind)), alloc::boxed(badUrl),
                         alloc::boxed(mid), 0x1);
}

/// Calls the resume closure `resume` with a Task that succeeds with the result for `ev` and `streamId`. Allocates and
/// calls into the scheduler, so the caller must have rooted `resume`.
void resumeWith(HPointer& resume, const HttpEvent& ev, int64_t streamId) {
    HPointer task = alloc::listNil();
    Elm::StackRootGuard g(&task);
    task = buildResult(ev, streamId);
    task = succeed(task);
    Scheduler::callClosure1(resume, task);
}

// --- Drain (eco thread) ------------------------------------------------------

/// Handles every queued `HttpEvent`: resumes the task that waits for it, if any, with the result, and then releases the
/// task's hold. It is the drain function of this component's drain source.
///
/// For BadStatus and GoodStatus it first makes the Readable over the response body. Such an event without a transfer
/// would be delivered as NetworkError. If no resume is parked under the event's token, because the task was killed or
/// the heap was reset, nobody can read the body, and the transfer is aborted instead.
///
/// An exception while an event is handled ends the process, rather than unwinding into the event loop. If any task was
/// resumed, runs `Scheduler::drain` at the end.
void httpStreamDrain() {
    auto& svc = HttpStreamService::instance();
    auto& sched = Scheduler::instance();
    bool resumed = false;
    HttpEvent ev;
    while (svc.tryPop(ev)) {
        HoldRelease release(ev.token);
        try {
            HPointer resume = sched.takePendingResume(ev.token);
            if (alloc::isNil(resume)) {
                if (ev.transfer) HttpStreamService::abort(*ev.transfer);
                continue;
            }
            Elm::StackRootGuard g(&resume);
            int64_t streamId = -1;
            bool hasBody = ev.kind == HttpOutcome::GoodStatus || ev.kind == HttpOutcome::BadStatus;
            if (hasBody && !ev.transfer) {
                ev.kind = HttpOutcome::NetworkError;
                hasBody = false;
            }
            if (hasBody) {
                (void)streamTable();   // its first call installs the handler of channel results
                streamId = createChannelSource(
                    new HttpTransferChannel(ev.transfer, HttpTransferChannel::Dir::Download));
            }
            resumeWith(resume, ev, streamId);
            resumed = true;
        } catch (const std::exception& e) {
            ::Eco::Kernel::reportFatal(e.what());
        } catch (...) {
            ::Eco::Kernel::reportFatal("unknown native exception in the Http.Stream drain");
        }
    }
    if (resumed) sched.drain();
}

/// Returns whether an event waits for `httpStreamDrain`. It is the ready predicate of the drain source.
bool httpStreamReady() {
    return HttpStreamService::instance().ready();
}

/// Aborts the transfer created with `token` if it is running, and returns whether that stopped its event from being
/// posted. It is the kill handle's `CancelFn`: on true the handle releases the task's hold, and otherwise the drain
/// does when it takes the event.
bool cancelTransfer(uint64_t token) {
    return HttpStreamService::cancel(token);
}

} // namespace

HPointer httpStreamSendBody(HPointer captured, HPointer resume) {
    uint64_t token = 0;
    bool counted = false;
    ECO_SYSTEM_ASYNC_GUARD(Never, resume, token, counted,
        HttpRequestSpec spec;
        int64_t streamId = -1;
        decodeSend(captured, spec, streamId);   // must come before anything that allocates

        auto& sched = Scheduler::instance();
        auto& svc = HttpStreamService::instance();
        addDrainSource(&httpStreamDrain, &httpStreamReady);

        if (!::Elm::Platform::HttpService::isHttpToken(spec.method)) {
            // Curl sends a method as it is given, so one with a line break could add lines to the request.
            HttpEvent ev;
            ev.kind = HttpOutcome::BadUrl;
            ev.badUrl = spec.url;
            resumeWith(resume, ev, -1);
            return alloc::unit();
        }
        if (spec.bodyKind == 2) {
            StreamPair* src = streamTable().find(streamId);
            if (src && streamReadLocked(src)) {
                // `pipeStreams` would refuse this Readable, and the upload would then wait for bytes that never come.
                HttpEvent ev;
                ev.kind = HttpOutcome::NetworkError;
                resumeWith(resume, ev, -1);
                return alloc::unit();
            }
        }

        token = sched.parkResume(resume, HoldKind::Task, "Http.Stream.send");
        counted = true;
        bool stream = spec.bodyKind == 2;
        auto transfer = svc.create(token, std::move(spec));
        if (stream) {
            int64_t sink = createChannelSink(
                new HttpTransferChannel(transfer, HttpTransferChannel::Dir::Upload));
            (void)pipeStreams(streamId, sink);   // cannot refuse: neither side is in use. May call Elm
        }
        svc.start(transfer);                    // if this fails, it posts a NetworkError event
        return makeKillHandle(token, &cancelTransfer);
    )
}

} // namespace Eco::System
