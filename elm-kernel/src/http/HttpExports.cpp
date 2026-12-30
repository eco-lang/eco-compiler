//===- HttpExports.cpp - C-linkage exports for the elm/http kernel ---------===//
//
// elm/http reaches the network through a small kernel: one function that turns
// a request into a Task, and a few that build the body and the expect the
// request carries. An *expect* says how to turn the response into the
// request's value. This file is that kernel for native programs. The package's
// `Http.elm` is compiled unmodified, so each export has the arity `Http.elm`
// calls it with. The transfers are made by `Elm::Platform::HttpService`.
//
// Two facts shape the file. First, only the eco thread (the thread that runs
// Elm code and the scheduler) may touch the Elm heap, while a transfer runs on
// `HttpService`'s worker thread. The two sides trade only plain data: a
// `HttpService::Request` going out, and a `HttpService::Result` and
// `HttpService::Progress` ticks coming back, each carrying the request's
// *token*. Everything in this file that reads or builds an Elm value runs on
// the eco thread.
//
// Second, a request is a Task, and it starts only when the scheduler runs the
// Task's binding (`httpBindingEval`). The binding copies the Elm request into
// a `HttpService::Request`, and parks a *bundle* with `Scheduler::parkResume`.
// The bundle holds the heap values needed to finish the request. Parking it
// gives the token, and takes a hold, which keeps the program running
// (`Liveness.hpp` defines holds). The binding then submits the request and
// returns a kill handle. Later the event loop calls `httpDrain`, which pops
// each result, builds the Elm `Response`, applies the expect's functions and
// resumes the Task. The hold is released once, by whichever path ends the
// request, unless a heap reset has voided it.
//
// Most of the remaining state serves `Http.track` and `Http.cancel`, which
// name a request by a *tracker*, a String the app chooses. A token exists only
// once the binding has run, and a cancel can arrive before that. A tracked
// request the effect manager spawns therefore first takes a *spawn ticket*, a
// number under which it can be cancelled until it has a token. A tracker names
// only the latest request issued with it. An older one runs on, still reports
// progress, and can no longer be cancelled by tracker, as in elm/http's own
// manager.
//
// A function here that builds an Elm value may start a collection, so it is a
// GC point as `HeapHelpers.hpp` defines one, and the value it returns is not
// rooted.
//
//===----------------------------------------------------------------------===//

#include "../KernelDebug.hpp"
#include "../KernelExports.h"
#include "../ExportHelpers.hpp"
#include "HttpRequestLayout.hpp"
#include "allocator/Heap.hpp"
#include "allocator/HeapHelpers.hpp"
#include "allocator/KernelMaybe.hpp"
#include "allocator/RuntimeExports.h"
#include "allocator/StringOps.hpp"
#include "allocator/Allocator.hpp"
#include "allocator/RootSet.hpp"
#include "platform/Scheduler.hpp"
#include "platform/HttpService.hpp"
#include "platform/PlatformRuntime.hpp"
#include <curl/curl.h>
#include <map>
#include <mutex>
#include <string>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

using namespace Elm;
using namespace Elm::Kernel;
using namespace Elm::alloc;
using namespace Elm::Platform;

namespace {

// Kernel-private value shapes. `Http.elm` treats these values as opaque; only
// this file builds them and reads their fields.

/// The constructor of an empty `Body`, which has no fields and so is an
/// embedded constant.
static constexpr u16 BODY_EMPTY = 0;
/// The constructor of what `Http.pair` makes, a Custom with fields
/// [first, second]. It is a `Body` as [content type, content] and a multipart
/// `Part` as [name, value].
static constexpr u16 BODY_PAIR  = 1;
/// The constructor of a multipart form, a Custom with fields [list of parts].
static constexpr u16 BODY_FORM  = 2;
/// The constructor of what `bytesToBlob` makes, the value of a `bytesPart`: a
/// Custom with fields [bytes, MIME type].
static constexpr u16 BODY_BLOB  = 3;
/// The constructor of an `Expect` or a `Resolver`, a Custom with fields
/// [type, toBody, toValue]. The type is a String, `"arraybuffer"` for a
/// response body wanted as Bytes. `toBody` is applied to the body received,
/// and `toValue` to the `Response`.
static constexpr u16 EXPECT_CTOR = 0;
/// The constructor of a request's bundle, parked while the request is in
/// flight: a Custom with fields [resume, resultToTask, toBody, toValue, type].
/// `resume` is the closure that continues the Task, and the last three are the
/// expect's fields.
static constexpr u16 BUNDLE_CTOR = 0;

// Constructor tags of elm/http's
//   type Response body = BadUrl_ String | Timeout_ | NetworkError_
//                      | BadStatus_ Metadata body | GoodStatus_ Metadata body
// which are its declaration indexes. Nothing checks them against `Http.elm`.

/// The tag of `BadUrl_`.
static constexpr u16 RESP_BAD_URL      = 0;
/// The tag of `Timeout_`.
static constexpr u16 RESP_TIMEOUT      = 1;
/// The tag of `NetworkError_`.
static constexpr u16 RESP_NETWORK      = 2;
/// The tag of `BadStatus_`.
static constexpr u16 RESP_BAD_STATUS   = 3;
/// The tag of `GoodStatus_`.
static constexpr u16 RESP_GOOD_STATUS  = 4;

/// The constructor tag of elm/core's `RBNode_elm_builtin color key value left
/// right`, a reserved tag rather than a declaration index. It must agree with
/// the constant of the same name in `core/Utils.cpp` and with `dictRBNode` in
/// the compiler's `Compiler.IR.Runtime.CtorTag`.
static constexpr u16 CTOR_DICT_RBNODE  = 0xFFFF;
/// The constructor tag of `RBEmpty_elm_builtin`, its declaration index.
static constexpr u16 CTOR_DICT_RBEMPTY = 1;

// The slots of the Request record (`REQ_BODY` and the others).
using namespace Elm::Kernel::HttpRequestLayout;

// Constructor tags of elm/http's
//   type Progress = Sending { sent : Int, size : Int }
//                 | Receiving { received : Int, size : Maybe Int }
// which are its declaration indexes.

/// The tag of `Sending`, a tick for the request body.
static constexpr u16 PROGRESS_SENDING   = 0;
/// The tag of `Receiving`, a tick for the response body.
static constexpr u16 PROGRESS_RECEIVING = 1;

// Tracking state. The tables and the ticket counter below are guarded by
// `g_trackedMutex` and used on the eco thread. The root scanner registered by
// `httpSyncHeapGeneration` takes the same non-recursive mutex, and a collection
// runs it on the thread that started the collection. The mutex must therefore
// never be held across a call that can allocate on the Elm heap. Reading heap
// values under it is fine.

/// A tracked request that has a token: where its progress ticks go, and
/// whether `Http.cancel` has withdrawn it.
struct TrackedReq {
    uint64_t routerEnc = 0;   ///< The Http manager's router, an encoded HPointer the root scanner updates.
    uint64_t trackerEnc = 0;  ///< The tracker String, an encoded HPointer the root scanner updates.
    bool     cancelled = false;
};
/// The mutex guarding the tracking tables and `g_nextTicket`.
std::mutex g_trackedMutex;
/// The tracked requests whose binding has run, by token. An entry is removed
/// when the result is drained, when the request is killed, when a cancel claims
/// it while it is queued, or when the heap is reset.
std::unordered_map<uint64_t, TrackedReq> g_httpTracked;
/// By tracker, the token of the request that `Http.cancel` withdraws when the
/// tracker is not in `g_unboundTicket`.
std::unordered_map<std::string, uint64_t> g_trackerToken;

/// The abort control of every submitted request, tracked or not, by token. An
/// entry is removed when the result is drained, when `httpAbort` claims the
/// request while it is still queued, or when the heap is reset.
std::unordered_map<uint64_t, std::shared_ptr<HttpService::RequestControl>> g_httpControl;

// Spawn tickets. A tracked request that the Http manager spawns takes a ticket
// (`Eco_Http_toTaskForSpawn`) before its binding runs. A cancel that finds the
// tracker's ticket in `g_unboundTicket` marks it cancelled, and the binding,
// when it runs, then returns without submitting the request or taking a hold.

/// The next spawn ticket to hand out. Zero is never a ticket: it stands for a request that has none.
uint64_t g_nextTicket = 1;
/// The latest ticket of each tracker, until its binding runs, a cancel takes
/// it, or the heap is reset.
std::unordered_map<std::string, uint64_t> g_unboundTicket;
/// The tickets cancelled before their binding ran. The binding removes its own,
/// and a heap reset removes them all.
std::unordered_set<uint64_t> g_cancelledTickets;
/// The tickets whose tracker a later spawn took over before their binding ran.
/// The binding removes its own, and a heap reset removes them all. Such a
/// request still reports progress, but its tracker is never pointed at it.
std::unordered_set<uint64_t> g_supersededTickets;

/// Asks for request `token` to be aborted, and returns whether it was claimed
/// while still queued.
///
/// True means the worker will post no result for it and its control entry is
/// gone, so the caller must release its hold. False means that it is running
/// and has been told to stop, that it has finished, or that it has no control
/// entry. A result still to come is then handled by `httpDrain`, which releases
/// the hold. Call it on the eco thread. Does not allocate on the Elm heap.
bool httpAbort(uint64_t token) {
    std::shared_ptr<HttpService::RequestControl> control;
    {
        std::lock_guard<std::mutex> lk(g_trackedMutex);
        auto it = g_httpControl.find(token);
        if (it == g_httpControl.end()) return false;
        control = it->second;
        if (!control->abort()) return false;
        g_httpControl.erase(it);
    }
    ECO_KLOG("elm-http", "abort token=%lu claimed while queued", (unsigned long)token);
    return true;
}

/// Removes the abort control of request `token`, if there is one.
void httpForgetControl(uint64_t token) {
    std::lock_guard<std::mutex> lk(g_trackedMutex);
    g_httpControl.erase(token);
}

/// Returns the text of the Elm String encoded as `strEnc` in UTF-8, or an empty
/// string for a word with no object, such as that of `""`. The word must be
/// that of a String; nothing checks it. Does not allocate on the Elm heap.
std::string elmStringToUTF8(uint64_t strEnc) {
    HPointer hp = Export::decode(strEnc);
    if (Elm::alloc::isEmptyString(hp)) return "";
    void* ptr = Export::toPtr(strEnc);
    if (!ptr) return "";
    return Elm::StringOps::toStdString(ptr);
}

/// Returns the bytes of `content`, the content of a request body or the value of a multipart part: the UTF-8 of a
/// String, or the bytes of a Bytes value. A constant gives an empty string, since `""` and the empty Bytes are both
/// constants, and so does an object of any other type. That includes a `File`, but the native elm/file kernel makes
/// none. Does not allocate on the Elm heap.
static std::string bodyBytes(HPointer content) {
    void* obj = resolveOrNull(content);
    if (!obj) return "";
    if (Elm::alloc::isByteBuffer(obj)) {
        return std::string(reinterpret_cast<const char*>(Elm::alloc::byteBufferData(obj)),
                           Elm::alloc::byteBufferLength(obj));
    }
    if (Elm::alloc::isString(obj)) return Elm::StringOps::toStdString(obj);
    return "";
}

/// Returns the standard reason phrase for eleven common HTTP status codes, and
/// an empty string for any other `code`. The text is a string literal, so the
/// pointer stays valid.
const char* reasonPhrase(long code) {
    switch (code) {
        case 200: return "OK";
        case 201: return "Created";
        case 204: return "No Content";
        case 301: return "Moved Permanently";
        case 302: return "Found";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 500: return "Internal Server Error";
        case 503: return "Service Unavailable";
        default:  return "";
    }
}

/// Returns the empty elm/core Dict. It is an embedded constant, so nothing is
/// allocated on the Elm heap.
HPointer rbEmpty() {
    std::vector<Unboxable> v;
    return custom(CTOR_DICT_RBEMPTY, v, 0);
}

namespace {

/// The tag of elm/core's `Red`, the first constructor of `NColor`. A node's colour is an embedded constant.
constexpr u16 DICT_RED = 0;
/// The tag of elm/core's `Black`.
constexpr u16 DICT_BLACK = 1;

/// Builds the subtree for the entries of `entries` from index `lo` up to but not including `hi`, rooted at the middle
/// one. Its root is at depth `depth` of the whole tree, whose own root is at depth 1 and whose deepest level is
/// `height`. A node on the deepest level is Red, unless that level is the whole tree's root. Any other node is Black.
HPointer buildHeadersTree(const std::vector<std::pair<std::string, std::string>>& entries,
                          size_t lo, size_t hi, int depth, int height) {
    if (lo >= hi) return rbEmpty();
    size_t mid = lo + (hi - lo) / 2;
    HPointer left = buildHeadersTree(entries, lo, mid, depth + 1, height);
    Elm::StackRootGuard gl(&left);
    HPointer right = buildHeadersTree(entries, mid + 1, hi, depth + 1, height);
    Elm::StackRootGuard gr(&right);
    HPointer key = allocStringFromUTF8(entries[mid].first);
    Elm::StackRootGuard gk(&key);
    HPointer val = allocStringFromUTF8(entries[mid].second);
    Elm::StackRootGuard gv(&val);
    bool red = depth == height && depth > 1;
    std::vector<Unboxable> colour;
    std::vector<Unboxable> fields(5);
    fields[0].p = custom(red ? DICT_RED : DICT_BLACK, colour, 0);  // null-cons constant
    fields[1].p = key;
    fields[2].p = val;
    fields[3].p = left;
    fields[4].p = right;
    return custom(CTOR_DICT_RBNODE, fields, 0);
}

} // namespace

/// Builds an elm/core `Dict String String` from the header pairs `hdrs`. When a name occurs more than once, the last
/// value wins.
///
/// The result has to be a valid red-black tree, because elm/core's `Dict.insert` and `Dict.remove` depend on the
/// colours. It is built balanced from the entries, sorted by the bytes of their names: every level but the deepest is
/// full, so with the colours `buildHeadersTree` gives, each path has the same number of Black nodes and no Red node
/// has a Red child. The root is Black.
HPointer buildHeadersDict(const std::vector<std::pair<std::string, std::string>>& hdrs) {
    std::map<std::string, std::string> sorted;
    for (auto& kv : hdrs) sorted[kv.first] = kv.second;
    std::vector<std::pair<std::string, std::string>> entries(sorted.begin(), sorted.end());
    int height = 0;
    for (size_t n = entries.size(); n > 0; n /= 2) height++;
    return buildHeadersTree(entries, 0, entries.size(), 1, height);
}

/// Builds the `Metadata` record `{ headers, statusCode, statusText, url }` of
/// result `r`. The status text is `r.statusText`, or `reasonPhrase(r.status)`
/// when that is empty, as `HttpService` leaves it.
HPointer buildMetadata(const HttpService::Result& r) {
    auto& rs = Allocator::instance().getRootSet();
    size_t saved = rs.stackRangePoint();

    HPointer headers = buildHeadersDict(r.headers);
    rs.pushStackRootRange(&headers, 1, 1);
    HPointer statusText = allocStringFromUTF8(
        r.statusText.empty() ? std::string(reasonPhrase(r.status)) : r.statusText);
    rs.pushStackRootRange(&statusText, 1, 1);
    HPointer url = allocStringFromUTF8(r.finalUrl);

    // The compiler puts a record's unboxed fields first and the boxed ones
    // after them, each group in name order, so the Int `statusCode` takes
    // slot 0.
    std::vector<Unboxable> fields(4);
    fields[0].i = static_cast<i64>(r.status);
    fields[1].p = headers;
    fields[2].p = statusText;
    fields[3].p = url;
    HPointer md = record(fields, (u64{1} << 0));  // slot 0 kind 01 (Int)
    rs.restoreStackRangePoint(saved);
    return md;
}

/// Builds the `Response body` for result `r`. A response that arrived is a
/// `GoodStatus_` if its status is 200 to 299 and otherwise a `BadStatus_`, with
/// `body` as its body. For a failed transfer `body` is not used, and `BadUrl_`
/// carries `r.finalUrl`.
HPointer buildResponse(const HttpService::Result& r, HPointer body) {
    using EK = HttpService::ErrorKind;
    if (r.error == EK::Timeout) {
        std::vector<Unboxable> v;
        return custom(RESP_TIMEOUT, v, 0);
    }
    if (r.error == EK::NetworkError) {
        std::vector<Unboxable> v;
        return custom(RESP_NETWORK, v, 0);
    }
    if (r.error == EK::BadUrl) {
        HPointer url = allocStringFromUTF8(r.finalUrl);
        std::vector<Unboxable> v(1);
        v[0].p = url;
        return custom(RESP_BAD_URL, v, 0);
    }
    Elm::StackRootGuard bodyRoot(&body);
    HPointer md = buildMetadata(r);
    Elm::StackRootGuard mdRoot(&md);
    std::vector<Unboxable> v(2);
    v[0].p = md;
    v[1].p = body;
    bool good = (r.status >= 200 && r.status < 300);
    return custom(good ? RESP_GOOD_STATUS : RESP_BAD_STATUS, v, 0);
}

/// Records request `token` as tracked by `tracker`, with its progress going to
/// `router`. When `claimTracker` is true the tracker is pointed at this
/// request, and an older request it named can no longer be cancelled by
/// tracker. Does not allocate on the Elm heap.
void httpRegisterTracked(uint64_t token, HPointer router, HPointer tracker,
                         bool claimTracker) {
    std::string trackerStr = elmStringToUTF8(Export::encode(tracker));
    ECO_KLOG("elm-http", "track-register token=%lu tracker=%s",
             (unsigned long)token, trackerStr.c_str());
    std::lock_guard<std::mutex> lk(g_trackedMutex);
    g_httpTracked[token] = TrackedReq{Export::encode(router), Export::encode(tracker), false};
    if (claimTracker) g_trackerToken[trackerStr] = token;
}

/// Ends the tracking of request `token`, and returns whether `Http.cancel` had
/// withdrawn it. Returns false for an untracked token. The tracker stops
/// naming the request if it still does. Does not allocate on the Elm heap.
bool httpClearTracked(uint64_t token) {
    std::lock_guard<std::mutex> lk(g_trackedMutex);
    auto it = g_httpTracked.find(token);
    if (it == g_httpTracked.end()) return false;
    bool cancelled = it->second.cancelled;
    std::string trackerStr = elmStringToUTF8(it->second.trackerEnc);
    ECO_KLOG("elm-http", "track-clear token=%lu cancelled=%d",
             (unsigned long)token, (int)cancelled);
    auto ti = g_trackerToken.find(trackerStr);
    if (ti != g_trackerToken.end() && ti->second == token) g_trackerToken.erase(ti);
    g_httpTracked.erase(it);
    return cancelled;
}

/// The heap generation (`Allocator::heapGeneration`) that the tracking tables
/// and the root scanner belong to, or 0 before the first sync. Used on the eco
/// thread only, so no lock guards it.
uint64_t g_httpHeapGeneration = 0;

/// Makes the tracking state belong to the current heap generation, which a
/// heap reset changes. Call it on the eco thread, before anything is added to
/// a tracking table.
///
/// The first call in a generation registers a root scanner named
/// "http-effects" with the current heap. It keeps the routers and trackers in
/// `g_httpTracked` alive and updates them when they move. It takes
/// `g_trackedMutex` and does not allocate on the Elm heap. State left from an
/// earlier generation is dropped first, since its words refer to a heap that is
/// gone: the tables are cleared, and the requests still in `g_httpControl` are
/// told to abort. The scheduler voids their holds and parked bundles itself,
/// so `httpDrain` drops a result that still arrives. Later calls in the same
/// generation do nothing.
void httpSyncHeapGeneration() {
    const uint64_t gen = Allocator::instance().heapGeneration();
    if (g_httpHeapGeneration == gen) return;
    std::vector<std::shared_ptr<HttpService::RequestControl>> stale;
    {
        std::lock_guard<std::mutex> lock(g_trackedMutex);
        for (auto& [token, control] : g_httpControl) {
            (void)token;
            stale.push_back(control);
        }
        g_httpTracked.clear();
        g_trackerToken.clear();
        g_httpControl.clear();
        g_unboundTicket.clear();
        g_cancelledTickets.clear();
        g_supersededTickets.clear();
    }
    for (auto& control : stale) (void)control->abort();
    g_httpHeapGeneration = gen;
    Allocator::instance().getRootSet().addExternalRootScanner(
        [](RootSet::EvacuateFn evac) {
            std::lock_guard<std::mutex> lock(g_trackedMutex);
            for (auto& [token, tr] : g_httpTracked) {
                evac(tr.routerEnc);
                evac(tr.trackerEnc);
            }
        }, "http-effects");
}

/// Builds the `Progress` value of one tick: `Sending { sent = now, size =
/// total }` when `isUpload` is true, otherwise `Receiving { received = now,
/// size }`, where `size` is `Just total`, or `Nothing` when `total` is zero,
/// which is how `HttpService` reports an unknown length.
HPointer buildProgress(bool isUpload, uint64_t now, uint64_t total) {
    if (isUpload) {
        // Both fields are unboxed Ints, in name order [sent, size]: kind 01 in each.
        std::vector<Unboxable> rf(2);
        rf[0] = unboxedInt(static_cast<i64>(now));
        rf[1] = unboxedInt(static_cast<i64>(total));
        HPointer rec = record(rf, 0x5);
        Elm::StackRootGuard g(&rec);
        std::vector<Unboxable> cf(1);
        cf[0] = boxed(rec);
        return custom(PROGRESS_SENDING, cf, 0);
    }
    // ordinary Maybe: Maybe Int, an unboxed payload
    HPointer size = (total > 0) ? justKind(unboxedInt(static_cast<i64>(total)), /*kind=Int*/1) : nothing();
    Elm::StackRootGuard sg(&size);
    // The unboxed Int `received` comes before the boxed `size`: kind 01 in slot 0.
    std::vector<Unboxable> rf(2);
    rf[0] = unboxedInt(static_cast<i64>(now));
    rf[1] = boxed(size);
    HPointer rec = record(rf, 0x1);
    Elm::StackRootGuard rg(&rec);
    std::vector<Unboxable> cf(1);
    cf[0] = boxed(rec);
    return custom(PROGRESS_RECEIVING, cf, 0);
}

/// Pops every queued progress tick, and delivers those of tracked requests that
/// have not been cancelled, each as the self-message `(tracker, progress)` to
/// the Http manager. The other ticks are dropped: `HttpService` posts them for
/// untracked requests too, and a tick can outlast its request.
///
/// `Scheduler::drain` is run after each tick delivered, so a tick has been
/// handled before the next is looked up. Runs Elm code. A GC point.
void httpDrainProgress() {
    HttpService::Progress ev;
    while (HttpService::instance().tryPopProgress(ev)) {
        ECO_KLOG("elm-http",
                 "progress token=%lu upload=%d now=%lu total=%lu",
                 (unsigned long)ev.token, (int)ev.isUpload,
                 (unsigned long)ev.now, (unsigned long)ev.total);
        uint64_t routerEnc = 0, trackerEnc = 0;
        bool found = false, cancelled = false;
        {
            std::lock_guard<std::mutex> lk(g_trackedMutex);
            auto it = g_httpTracked.find(ev.token);
            if (it != g_httpTracked.end()) {
                routerEnc = it->second.routerEnc;
                trackerEnc = it->second.trackerEnc;
                cancelled = it->second.cancelled;
                found = true;
            }
        }
        if (!found || cancelled) continue;

        // The scanner updates the table entries, not these copies, so they need
        // their own roots across the allocations below.
        HPointer router = Export::decode(routerEnc);
        HPointer tracker = Export::decode(trackerEnc);
        HPointer progress = listNil();
        HPointer selfMsg = listNil();
        Elm::StackRootGuard g({&router, &tracker, &progress, &selfMsg});
        progress = buildProgress(ev.isUpload, ev.now, ev.total);
        selfMsg = tuple2(boxed(tracker), boxed(progress), 0);
        PlatformRuntime::instance().sendToSelf(router, selfMsg);

        // `sendToSelf` only queues the manager's process. Stepping it here lets a
        // cancel made in answer to this tick stop the ticks behind it.
        Scheduler::instance().drain();
    }
}

/// Finishes every completed request. This is the drain of the async source that
/// `httpEnsureRegistered` registers, so the event loop calls it on the eco
/// thread.
///
/// Progress is delivered first, so the ticks already queued reach the manager
/// before a result is handled. Then, for each result, the request's tracking
/// ends. The result is dropped if the request was cancelled, or if its bundle
/// is gone, as it is after a kill or a heap reset. Otherwise the body received
/// is made into a Bytes when the expect's type is `"arraybuffer"` and a String
/// if not, `toBody` is applied to it, `toValue` to the `Response`, and
/// `resultToTask` to the value, and the Task is resumed with the Task that
/// gives. `toBody` is applied even when the transfer failed, to an empty body.
/// The request's hold is released in every case, which does nothing if a heap
/// reset has voided it. Runs Elm code. A GC point.
void httpDrain() {
    httpSyncHeapGeneration();
    httpDrainProgress();

    HttpService::Result r;
    while (HttpService::instance().tryPopResult(r)) {
        ECO_KLOG("elm-http",
                 "drain token=%lu err=%d status=%ld body=%zuB",
                 (unsigned long)r.token, (int)r.error, r.status, r.body.size());
        bool cancelled = httpClearTracked(r.token);
        httpForgetControl(r.token);
        HPointer bundle = Scheduler::instance().takePendingResume(r.token);
        if (alloc::isNil(bundle) || cancelled) {
            Scheduler::instance().releaseHold(r.token);
            continue;
        }
        Elm::StackRootGuard bundleRoot(&bundle);

        // The bundle is resolved again after each GC point, since it may have moved.
        bool wantBytes;
        {
            void* bp = Allocator::resolveFast(bundle);
            HPointer typeHP = static_cast<Custom*>(bp)->values[4].p;
            wantBytes = (elmStringToUTF8(Export::encode(typeHP)) == "arraybuffer");
        }
        HPointer rawBody;
        if (wantBytes) {
            rawBody = allocByteBuffer(
                reinterpret_cast<const u8*>(r.body.data()), r.body.size());
        } else {
            rawBody = allocStringFromUTF8(r.body);
        }
        Elm::StackRootGuard rawRoot(&rawBody);

        HPointer body;
        {
            void* bp = Allocator::resolveFast(bundle);
            HPointer toBody = static_cast<Custom*>(bp)->values[2].p;
            body = Scheduler::instance().callClosure1(toBody, rawBody);
        }
        Elm::StackRootGuard bodyRoot(&body);

        HPointer response = buildResponse(r, body);
        Elm::StackRootGuard respRoot(&response);

        // The value may be an Int, Float or Char, which stays raw: `value` carries its kind,
        // and `resultToTask` takes it in that kind.
        KSlot value;
        {
            void* bp = Allocator::resolveFast(bundle);
            HPointer toValue = static_cast<Custom*>(bp)->values[3].p;
            const KSlot responseArg = Elm::Platform::boxedSlot(response);
            value = Elm::Platform::callClosureK(toValue, &responseArg, 1);
        }
        Elm::Platform::KSlotRoot valueRoot(value);

        HPointer resultTask;
        {
            void* bp = Allocator::resolveFast(bundle);
            HPointer resultToTask = static_cast<Custom*>(bp)->values[1].p;
            resultTask = Elm::Platform::callClosureBoxed(resultToTask, &value, 1);
        }
        Elm::StackRootGuard taskRoot(&resultTask);

        {
            void* bp = Allocator::resolveFast(bundle);
            HPointer resume = static_cast<Custom*>(bp)->values[0].p;
            Scheduler::instance().callClosure1(resume, resultTask);
        }
        Scheduler::instance().releaseHold(r.token);
    }
}

/// Makes the tracking state belong to the current heap generation, as
/// `httpSyncHeapGeneration` does, and on the first call in the process
/// registers `httpDrain` with the scheduler as the drain of an async source,
/// ready while a result or a progress tick is queued. The scheduler keeps its
/// async sources across a heap reset, so once is enough. Does not allocate on
/// the Elm heap.
void httpEnsureRegistered() {
    httpSyncHeapGeneration();
    static std::once_flag flag;
    std::call_once(flag, []() {
        Scheduler::instance().registerAsyncSource(
            httpDrain,
            []() {
                return HttpService::instance().hasReadyResults()
                    || HttpService::instance().hasProgress();
            });
    });
}

/// What a request's binding reads from the Request record: the plain-data
/// request for the worker, and the heap values needed to finish it.
///
/// The HPointers are unrooted copies, valid only until the next GC point.
struct ExtractedRequest {
    HttpService::Request pod;
    HPointer type;     ///< The expect's type String; `EXPECT_CTOR` says what it means.
    HPointer toBody;
    HPointer toValue;
    HPointer trackerHP = {};  ///< The tracker String, set only when `tracked` is true.
    bool tracked = false;     ///< Whether `tracker` is `Just`.
    bool ok = false;          ///< False when the expect has no object; `type`, `toBody` and `toValue` are then unset.
};

/// Reads the Request record `requestHP`, whose fields have the slots
/// `HttpRequestLayout.hpp` gives. Does not allocate on the Elm heap.
///
/// The method, URL and headers are copied as UTF-8. A body made by
/// `Http.pair` gives the content type and the content, a String as UTF-8 or
/// the bytes of a Bytes. Any other body is sent empty.
///
/// A multipart form is written out as `multipart/form-data`, with each part's
/// value read in the same way. A `bytesPart` is given the file name `blob` and
/// its MIME type, or `application/octet-stream` if that is empty. Part names
/// and MIME types are written as they are, with nothing escaped. The boundary
/// between parts is a fixed text, and nothing checks that no part contains it.
///
/// A `Just` timeout is truncated to whole milliseconds. One below a
/// millisecond, or negative, sets no limit, as `Nothing` does, because
/// `HttpService` takes zero or less as none. `allowCookiesFromOtherDomains` is
/// not read.
ExtractedRequest extractRequest(HPointer requestHP) {
    ExtractedRequest out;
    void* ptr = Allocator::resolveFast(requestHP);
    Record* req = static_cast<Record*>(ptr);

    out.pod.method = elmStringToUTF8(Export::encode(req->values[REQ_METHOD].p));
    out.pod.url    = elmStringToUTF8(Export::encode(req->values[REQ_URL].p));

    // A header is a Custom with fields [name, value].
    for (Elm::alloc::ListCursor l(req->values[REQ_HEADERS].p); !l.done();
         l.next()) {
        void* hPtr = resolveOrNull(l.current().p);
        if (hPtr) {
            Custom* hdr = static_cast<Custom*>(hPtr);
            std::string key = elmStringToUTF8(Export::encode(hdr->values[0].p));
            std::string val = elmStringToUTF8(Export::encode(hdr->values[1].p));
            out.pod.headers.push_back({key, val});
        }
    }

    void* bodyPtr = resolveOrNull(req->values[REQ_BODY].p);
    if (bodyPtr) {
        Custom* body = static_cast<Custom*>(bodyPtr);
        if (body->ctor == BODY_PAIR) {
            out.pod.contentType = elmStringToUTF8(Export::encode(body->values[0].p));
            HPointer content = body->values[1].p;
            void* cp = resolveOrNull(content);
            bool isForm = cp && static_cast<Header*>(cp)->tag == Tag_Custom &&
                          static_cast<Custom*>(cp)->ctor == BODY_FORM;
            if (isForm) {
                const std::string boundary = "EcoBoundary7MA4YWxkTrZu0gW";
                std::string mp;
                for (Elm::alloc::ListCursor l(
                         static_cast<Custom*>(cp)->values[0].p);
                     !l.done(); l.next()) {
                    void* partPtr = resolveOrNull(l.current().p);
                    if (partPtr) {
                        Custom* part = static_cast<Custom*>(partPtr);
                        std::string key = elmStringToUTF8(Export::encode(part->values[0].p));
                        HPointer value = part->values[1].p;
                        void* vp = resolveOrNull(value);
                        mp += "--" + boundary + "\r\n";
                        if (vp && static_cast<Header*>(vp)->tag == Tag_Custom &&
                            static_cast<Custom*>(vp)->ctor == BODY_BLOB) {
                            Custom* blob = static_cast<Custom*>(vp);
                            std::string mime = elmStringToUTF8(Export::encode(blob->values[1].p));
                            mp += "Content-Disposition: form-data; name=\"" + key +
                                  "\"; filename=\"blob\"\r\n";
                            mp += "Content-Type: " +
                                  (mime.empty() ? std::string("application/octet-stream") : mime) +
                                  "\r\n\r\n";
                            mp += bodyBytes(blob->values[0].p) + "\r\n";
                        } else {
                            mp += "Content-Disposition: form-data; name=\"" + key + "\"\r\n\r\n";
                            mp += bodyBytes(value) + "\r\n";
                        }
                    }
                }
                mp += "--" + boundary + "--\r\n";
                out.pod.body = mp;
                out.pod.contentType = "multipart/form-data; boundary=" + boundary;
            } else {
                out.pod.body = bodyBytes(content);
            }
        }
    }

    // `Nothing` is a constant, so only a `Just` has an object. Its one field
    // is a raw Float.
    void* toPtr = resolveOrNull(req->values[REQ_TIMEOUT].p);
    if (toPtr) {
        Custom* mt = static_cast<Custom*>(toPtr);
        out.pod.timeoutMs = static_cast<long>(mt->values[0].f);
    }

    if (const std::optional<HPointer> tracker = alloc::shortPayload(req->values[REQ_TRACKER].p)) {
        out.trackerHP = *tracker;
        out.tracked = true;
    }

    void* expectPtr = resolveOrNull(req->values[REQ_EXPECT].p);
    if (!expectPtr) return out;
    Custom* expect = static_cast<Custom*>(expectPtr);
    out.type    = expect->values[0].p;
    out.toBody  = expect->values[1].p;
    out.toValue = expect->values[2].p;
    out.ok = true;
    return out;
}

/// Kills one request. This is the evaluator of its kill handle, which the
/// scheduler applies to `()` when the request's process is killed. `args[0]` is
/// the request's token as a raw Int, and `args[1]` is the `()`. Returns `()`.
///
/// The Task never resumes and its tracking ends. The hold is released here if
/// the request was claimed while still queued, and otherwise by `httpDrain`
/// when the result arrives and finds no bundle. Does not allocate on the Elm
/// heap.
void* httpKillEval(void* args[]) {
    uint64_t token = reinterpret_cast<uint64_t>(args[0]);
    auto& s = Scheduler::instance();
    (void)s.takePendingResume(token);
    (void)httpClearTracked(token);
    if (httpAbort(token)) s.releaseHold(token);
    return reinterpret_cast<void*>(Export::encode(unit()));
}

/// Allocates the kill handle of request `token`, a closure that runs
/// `httpKillEval` when it is applied to `()`.
HPointer makeHttpKillHandle(uint64_t token) {
    HPointer cl = allocClosureK(httpKillEval, /*max_values=*/2, Elm::PK_Boxed);
    void* p = Allocator::resolveFast(cl);   // valid: nothing allocates on the heap before the capture
    closureCapture(p, unboxedInt(static_cast<i64>(token)), Elm::PK_Int);
    return cl;
}

/// Starts one request. This is the evaluator of the binding `httpMakeTask`
/// makes, run by the scheduler on the eco thread. `args[0]` to `args[3]` are
/// the captured request, `resultToTask`, router and spawn ticket (a raw Int, 0
/// for none), and `args[4]` is the resume closure the scheduler supplies.
///
/// It parks the bundle with a hold, records the tracking of a tracked request,
/// submits the request and returns its kill handle. If the ticket was
/// cancelled, or the request's expect has no object, it parks and submits
/// nothing and returns `()`, and the Task never resumes.
void* httpBindingEval(void* args[]) {
    httpSyncHeapGeneration();
    HPointer request      = Export::decode(reinterpret_cast<uint64_t>(args[0]));
    HPointer resultToTask = Export::decode(reinterpret_cast<uint64_t>(args[1]));
    HPointer router       = Export::decode(reinterpret_cast<uint64_t>(args[2]));
    uint64_t ticket       = reinterpret_cast<uint64_t>(args[3]);
    HPointer resume       = Export::decode(reinterpret_cast<uint64_t>(args[4]));

    bool claimTracker = true;
    if (ticket != 0) {
        bool cancelled = false;
        {
            std::lock_guard<std::mutex> lk(g_trackedMutex);
            cancelled = g_cancelledTickets.erase(ticket) != 0;
            claimTracker = g_supersededTickets.erase(ticket) == 0;
            for (auto it = g_unboundTicket.begin(); it != g_unboundTicket.end(); ++it) {
                if (it->second == ticket) { g_unboundTicket.erase(it); break; }
            }
        }
        if (cancelled) {
            ECO_KLOG("elm-http", "ticket=%lu cancelled before start", (unsigned long)ticket);
            return reinterpret_cast<void*>(Export::encode(unit()));
        }
    }

    ExtractedRequest ex = extractRequest(request);
    if (!ex.ok) {
        return reinterpret_cast<void*>(Export::encode(unit()));
    }

    // Once parked, the scheduler keeps the bundle rooted.
    HPointer toBody = ex.toBody;
    HPointer toValue = ex.toValue;
    HPointer type = ex.type;
    HPointer trackerHP = ex.trackerHP;
    Elm::StackRootGuard g({&resume, &resultToTask, &toBody, &toValue, &type,
                           &router, &trackerHP});
    std::vector<Unboxable> fields(5);
    fields[0].p = resume;
    fields[1].p = resultToTask;
    fields[2].p = toBody;
    fields[3].p = toValue;
    fields[4].p = type;
    HPointer bundle = custom(BUNDLE_CTOR, fields, 0);

    u64 token = Scheduler::instance().parkResume(bundle, Elm::Platform::HoldKind::Task,
                                                 "Http.request");

    if (ex.tracked) {
        httpRegisterTracked(token, router, trackerHP, claimTracker);
    }

    ex.pod.token = token;
    ex.pod.control = std::make_shared<HttpService::RequestControl>();
    {
        std::lock_guard<std::mutex> lk(g_trackedMutex);
        g_httpControl[token] = ex.pod.control;
    }
    HttpService::instance().submit(std::move(ex.pod));

    // Allocates, but nothing above is used afterwards.
    return reinterpret_cast<void*>(Export::encode(makeHttpKillHandle(token)));
}

/// Returns a Task that submits request `reqHP` to `HttpService` when it is run,
/// except in the cases `httpBindingEval` gives, such as a cancelled `ticket`.
/// If the Task resumes, it does so with the Task `rttHP`, the caller's
/// `resultToTask`, gives for the expect's value. `routerHP` receives the
/// progress of a tracked request. `ticket` is the request's spawn ticket, or 0
/// for none.
HPointer httpMakeTask(HPointer routerHP, HPointer rttHP, HPointer reqHP, uint64_t ticket) {
    Elm::StackRootGuard g({&reqHP, &rttHP, &routerHP});
    httpEnsureRegistered();

    // Four captures, plus the resume closure the scheduler supplies.
    HPointer bindingCallback = allocClosureK(httpBindingEval, 5, Elm::PK_Boxed);
    void* clPtr = Allocator::resolveFast(bindingCallback);
    closureCapture(clPtr, boxed(reqHP), true);
    closureCapture(clPtr, boxed(rttHP), true);
    closureCapture(clPtr, boxed(routerHP), true);
    closureCapture(clPtr, unboxedInt(static_cast<i64>(ticket)), Elm::PK_Int);
    return Scheduler::instance().taskBinding(bindingCallback);
}

} // anonymous namespace

// The `Elm.Kernel.Http` functions, whose contracts are with their declarations
// in `KernelExports.h`, and the two entry points `HttpEffectManager.cpp` uses.
// Compiled code finds an export by its symbol name, so the names are fixed. The
// JIT's symbol table is generated from the built archives, so an export needs
// no entry there by hand.
extern "C" {

// The result is an embedded constant, so nothing is allocated on the Elm heap.
HPtr Elm_Kernel_Http_emptyBody() {
    std::vector<Unboxable> v;
    return HPtr::fromBits(Export::encode(custom(BODY_EMPTY, v, 0)));
}

// One shape, `BODY_PAIR`, serves as both a `Body` and a multipart `Part`.
HPtr Elm_Kernel_Http_pair(HPtr a, HPtr b) {
    HPointer aHP = Export::decode(a.toBits());
    HPointer bHP = Export::decode(b.toBits());
    Elm::StackRootGuard g(&aHP, &bHP);
    std::vector<Unboxable> v(2);
    v[0].p = aHP;
    v[1].p = bHP;
    return HPtr::fromBits(Export::encode(custom(BODY_PAIR, v, 0)));
}

// Takes no spawn ticket. A ticket exists for `Http.cancel`, and in elm/http
// only the effect manager's requests have a tracker for it to name.
HPtr Elm_Kernel_Http_toTask(HPtr router, HPtr resultToTask, HPtr request) {
    HPointer task = httpMakeTask(Export::decode(router.toBits()),
                                 Export::decode(resultToTask.toBits()),
                                 Export::decode(request.toBits()), /*ticket=*/0);
    return HPtr::fromBits(Export::encode(task));
}

/// Returns what `Http.toTask` returns, for a request the Http manager is about
/// to spawn. The arguments are encoded HPointers: the router, `resultToTask`,
/// the Request record, and in `trackerEnc` the request's tracker String, or 0
/// for an untracked request. Call it on the eco thread. A GC point; the
/// arguments need no rooting by the caller for the call itself.
///
/// A tracked request takes a spawn ticket, so that a cancel issued before its
/// binding runs still reaches it. A ticket already waiting under the same
/// tracker is superseded: the tracker no longer names its request.
uint64_t Eco_Http_toTaskForSpawn(uint64_t routerEnc, uint64_t resultToTaskEnc,
                                 uint64_t requestEnc, uint64_t trackerEnc) {
    httpSyncHeapGeneration();   // before the ticket goes in: a new generation clears the tables
    uint64_t ticket = 0;
    if (trackerEnc != 0) {
        std::string trackerStr = elmStringToUTF8(trackerEnc);
        std::lock_guard<std::mutex> lk(g_trackedMutex);
        ticket = g_nextTicket++;
        auto [it, fresh] = g_unboundTicket.try_emplace(trackerStr, ticket);
        if (!fresh) {
            g_supersededTickets.insert(it->second);
            it->second = ticket;
        }
    }
    HPointer task = httpMakeTask(Export::decode(routerEnc), Export::decode(resultToTaskEnc),
                                 Export::decode(requestEnc), ticket);
    return Export::encode(task);
}

/// Withdraws the request that the tracker String encoded as `trackerEnc` names,
/// the latest one issued with it, if it has not finished. Older requests with
/// the same tracker are not affected. Call it on the eco thread. Does not
/// allocate on the Elm heap.
///
/// A request whose binding has not run has its ticket cancelled, and the
/// tracker then names nothing. One still queued for the worker is claimed, and
/// its hold is released here. A running one is told to stop, and `httpDrain`
/// drops its result and releases the hold. A withdrawn request's Task never
/// resumes, and its later progress ticks are dropped.
void Eco_Http_cancelTracker(uint64_t trackerEnc) {
    httpSyncHeapGeneration();
    std::string trackerStr = elmStringToUTF8(trackerEnc);
    uint64_t token = 0;
    {
        std::lock_guard<std::mutex> lk(g_trackedMutex);
        auto ui = g_unboundTicket.find(trackerStr);
        if (ui != g_unboundTicket.end()) {
            ECO_KLOG("elm-http", "cancel tracker=%s ticket=%lu (not started)",
                     trackerStr.c_str(), (unsigned long)ui->second);
            g_cancelledTickets.insert(ui->second);
            g_unboundTicket.erase(ui);
            // A request still in `g_trackerToken` under this tracker is older
            // than the one just cancelled, so the tracker must not name it.
            g_trackerToken.erase(trackerStr);
            return;
        }
        auto ti = g_trackerToken.find(trackerStr);
        if (ti == g_trackerToken.end()) {
            ECO_KLOG("elm-http", "cancel tracker=%s unknown",
                     trackerStr.c_str());
            return;
        }
        ECO_KLOG("elm-http", "cancel tracker=%s token=%lu",
                 trackerStr.c_str(), (unsigned long)ti->second);
        auto it = g_httpTracked.find(ti->second);
        if (it == g_httpTracked.end()) return;
        it->second.cancelled = true;
        token = ti->second;
    }
    if (httpAbort(token)) {
        // The worker will post no result, so the request ends here.
        auto& s = Scheduler::instance();
        (void)s.takePendingResume(token);
        (void)httpClearTracked(token);
        s.releaseHold(token);
    }
}

HPtr Elm_Kernel_Http_expect(HPtr type, HPtr toBody, HPtr toValue) {
    HPointer typeHP    = Export::decode(type.toBits());
    HPointer toBodyHP  = Export::decode(toBody.toBits());
    HPointer toValueHP = Export::decode(toValue.toBits());
    Elm::StackRootGuard g(&typeHP, &toBodyHP, &toValueHP);
    std::vector<Unboxable> v(3);
    v[0].p = typeHP;
    v[1].p = toBodyHP;
    v[2].p = toValueHP;
    return HPtr::fromBits(Export::encode(custom(EXPECT_CTOR, v, 0)));
}

// The type and `toBody` are kept, and the new `toValue` applies `closure` after
// the old one. `composeTaggers` passes the value between them in its own kind,
// so an Int, Float or Char is not boxed. An `expectVal` with no object is
// returned unchanged.
HPtr Elm_Kernel_Http_mapExpect(HPtr closure, HPtr expectVal) {
    void* expectPtr = Export::toPtr(expectVal.toBits());
    if (!expectPtr) return expectVal;
    Custom* expect = static_cast<Custom*>(expectPtr);
    HPointer type    = expect->values[0].p;
    HPointer toBody  = expect->values[1].p;
    HPointer oldTV   = expect->values[2].p;
    HPointer func    = Export::decode(closure.toBits());

    Elm::StackRootGuard g(&type, &toBody, &oldTV, &func);
    HPointer composed = Elm::Platform::composeTaggers(func, oldTV);
    Elm::StackRootGuard cg(&composed);
    std::vector<Unboxable> v(3);
    v[0].p = type;
    v[1].p = toBody;
    v[2].p = composed;
    return HPtr::fromBits(Export::encode(custom(EXPECT_CTOR, v, 0)));
}

// The fields are in the reverse order of the arguments, as `BODY_BLOB` says.
HPtr Elm_Kernel_Http_bytesToBlob(HPtr mimeType, HPtr bytes) {
    HPointer bytesHP = Export::decode(bytes.toBits());
    HPointer mimeHP  = Export::decode(mimeType.toBits());
    Elm::StackRootGuard g(&bytesHP, &mimeHP);
    std::vector<Unboxable> v(2);
    v[0].p = bytesHP;
    v[1].p = mimeHP;
    return HPtr::fromBits(Export::encode(custom(BODY_BLOB, v, 0)));
}

// `httpDrain` has already made the body a Bytes, since elm/http uses this only
// with the type `"arraybuffer"`.
HPtr Elm_Kernel_Http_toDataView(HPtr bytes) {
    return bytes;
}

// Writing the form out is left to `extractRequest`.
HPtr Elm_Kernel_Http_toFormData(HPtr parts) {
    HPointer partsHP = Export::decode(parts.toBits());
    Elm::StackRootGuard g(&partsHP);
    std::vector<Unboxable> v(1);
    v[0].p = partsHP;
    return HPtr::fromBits(Export::encode(custom(BODY_FORM, v, 0)));
}

/// Does libcurl's process-wide setup, when the program is loaded and before `main` runs.
__attribute__((constructor))
static void initCurl() { curl_global_init(CURL_GLOBAL_DEFAULT); }
/// Undoes `initCurl` when the program exits normally.
__attribute__((destructor))
static void cleanupCurl() { curl_global_cleanup(); }

} // extern "C"
