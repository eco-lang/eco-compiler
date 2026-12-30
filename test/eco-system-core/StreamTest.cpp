// The "stream" area of eco-system-core-test: whether stream pairs that end in an error are given up.
//
// A *pair* is one entry of the stream table (`streamTable`). One that reads or writes a `ByteChannel` owns it. A side
// that fails becomes Errored instead of Closed. If the table erased only pairs whose sides are both Closed, each
// failed stream would stay in it for the rest of the run, with any channel or closure it holds. A program would see
// nothing but its memory growing. Erasing such a pair must not lose the reason of the failure either, since Elm code
// may still hold the stream and use it.
//
// The fixture is `ErrChannel`, a channel that does no IO: the test posts the answers to its requests, and its
// destructor sets a flag. The stream bodies are called directly, with a native closure in place of the scheduler's
// resume, and `g_resumed` records what each one answers. The test runs in the process of
// eco-system-core-test itself; the area has no child scenario.
//
// A *mapped source* is a readable that converts the chunks read from it with a closure. It asks its channel for a chunk
// before anyone reads, the first when it is created, and that request is its *read-ahead*. A *text channel sink* is a
// writable that takes Strings and writes them to its channel.
//
// The one test, `testErroredPairsErased`, fails the read-ahead of 200 mapped sources with `ECONNRESET` and a write to
// each of 200 text channel sinks with `EPIPE`. It checks that:
//   * the last answer recorded after reading each failed source, and after writing to each failed sink again, is a
//     failure with that error's reason;
//   * at the end the table has as many entries as at the start, and every channel has been destroyed.
//
// Among what is not tested: channel sources, mapped sinks and in-memory pairs that fail; pairs that are pinned, piped
// or have a subscription reader; a failing close; and the loss of the oldest reasons, of which the table keeps a
// limited number, well above the 400 pairs used here.

#include "EcoSystemCoreTest.hpp"

#include "eco-system/Core/ByteChannel.hpp"
#include "eco-system/Core/Core.hpp"
#include "eco-system/Stream/Stream.hpp"
#include "eco-system/Stream/StreamTable.hpp"

#include "allocator/Allocator.hpp"
#include "allocator/Heap.hpp"
#include "allocator/HeapHelpers.hpp"
#include "allocator/RootSet.hpp"

#include <cerrno>
#include <cstdio>
#include <deque>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

using namespace Eco::System;
using namespace Elm;

namespace {

// --- Helpers ---------------------------------------------------------------------------------------
//
// Several have namesakes in EcoSystemCoreTest.cpp, which are local to that file.

/// The tasks passed to the closures over `recordResumeEval`, oldest first: "ok:<String>" for a success, with
/// nothing after the colon for Unit, and "err:<kind>:<reason>" for a failure.
std::vector<std::string> g_resumed;

/// Discards every queued channel result, so that none left by an earlier test is dispatched in this one.
void drainResults() {
    ChannelResult tmp;
    while (tryPopChannelResult(tmp)) {}
}

/// Appends the task in `args[0]` to `g_resumed` and returns Unit, as the evaluator of a resume closure.
///
/// The task must have succeeded with a String, or with Unit, which reads as "", or failed with the `( kind, reason )`
/// pair of a stream error.
void* recordResumeEval(void* args[]) {
    HPointer task = dec(args[0]);
    auto* t = static_cast<Elm::Task*>(Allocator::instance().resolve(task));
    if (t->ctor == Elm::alloc::Task_Succeed) {
        g_resumed.push_back("ok:" + toStdString(t->value.p));
    } else {
        Tuple2* tup = asTuple2(t->value.p);
        g_resumed.push_back("err:" + std::to_string(tup->a.i) + ":" + toStdString(tup->b.p));
    }
    return reinterpret_cast<void*>(enc(alloc::unit()));
}

/// Returns the text of the `( tag, text, bytes )` in `args[0]`, as the evaluator of a mapped source's closure. The test
/// delivers no chunk, so nothing here calls it.
void* fromWireEval(void* args[]) {
    std::string out;
    {
        Tuple3* t3 = asTuple3(dec(args[0]));
        out = toStdString(t3->b.p);
    }
    return reinterpret_cast<void*>(enc(alloc::allocStringFromUTF8(out)));
}

/// Allocates a closure of one argument over the C++ evaluator `fn`, which must return a heap word. The result is
/// unrooted.
HPointer nativeClosure1(EvalFunction fn) { return alloc::allocClosureK(fn, 1, PK_Boxed); }

/// What an `ErrChannel` has been asked to do. The test shares it with the channel, so that it can be read after the
/// channel is destroyed.
struct ChanLog {
    std::deque<uint64_t> reads;     ///< Tokens of the reads not answered yet, oldest first.
    std::vector<uint64_t> writes;   ///< Tokens of all the writes requested, answered or not.
    int shutdowns = 0;
    bool destroyed = false;
};

/// A channel that does no IO. It records each read and write in its `ChanLog`, for the test to answer by posting a
/// `ChannelResult`, and answers a close itself, at once and with success.
///
/// `shutdown` leaves the pending writes unanswered, and `close` the pending reads, although `ByteChannel` requires an
/// answer to each. The test closes no channel, and it has answered a sink's only channel write before the channel is
/// shut down.
class ErrChannel final : public ByteChannel {
public:
    explicit ErrChannel(std::shared_ptr<ChanLog> log) : log_(std::move(log)) {}
    ~ErrChannel() override { log_->destroyed = true; }
    void requestRead(uint64_t token, size_t) override { log_->reads.push_back(token); }
    void requestWrite(uint64_t token, std::string) override { log_->writes.push_back(token); }
    void requestWriteTagged(uint64_t token, int64_t, bool, std::string) override { log_->writes.push_back(token); }
    void close(uint64_t token) override {
        ChannelResult r;
        r.channelId = id();
        r.token = token;
        r.op = ChannelResult::Op::Close;
        postChannelResult(std::move(r));
    }
    /// Answers every pending read with `ECANCELED`.
    void shutdown() override {
        ++log_->shutdowns;
        while (!log_->reads.empty()) {
            ChannelResult r;
            r.channelId = id();
            r.token = log_->reads.front();
            r.op = ChannelResult::Op::Read;
            r.err = ECANCELED;
            log_->reads.pop_front();
            postChannelResult(std::move(r));
        }
    }

private:
    std::shared_ptr<ChanLog> log_;
};

/// Calls the stream body `body` with the payload `captured` and a resume closure that records the answer in
/// `g_resumed`. `body` must be callable with two `HPointer`s. `captured` must be current, and is rooted here.
template <typename Body>
void callBody(Body body, HPointer captured) {
    HPointer resume = alloc::listNil();
    Elm::StackRootGuard g(&captured, &resume);
    resume = nativeClosure1(&recordResumeEval);
    body(captured, resume);
}

/// Reads the next value of pair `id` through `streamReadBody`, whose answer goes to `g_resumed`. A read of an ended or
/// erased pair is answered before this returns.
///
/// It does not use `callBody`, because `streamReadBody` takes its payload, the id, as a raw Int and not as a heap word.
void streamRead(int64_t id) {
    HPointer resume = alloc::listNil();
    Elm::StackRootGuard g(&resume);
    resume = nativeClosure1(&recordResumeEval);
    streamReadBody(static_cast<uint64_t>(id), resume);
}

/// Writes the String `s` to pair `id` through `streamWriteBody`, whose answer goes to `g_resumed`. If the pair has
/// failed or been erased, the answer comes before this returns. If it is an open, unlocked text channel sink, the
/// answer comes when the channel's result is dispatched.
void streamWrite(int64_t id, const std::string& s) {
    HPointer v = alloc::allocStringFromUTF8(s);
    Elm::StackRootGuard g(&v);
    HPointer cap = alloc::tuple2(alloc::boxed(v), alloc::unboxedInt(id), 0x4);
    callBody(&streamWriteBody, cap);
}

/// Returns a copy of the newest entry of `g_resumed`, or "<none>" if it is empty. It does not show which call the entry
/// answers.
std::string lastResumed() { return g_resumed.empty() ? std::string("<none>") : g_resumed.back(); }

// --- Pairs that end in an error --------------------------------------------------------------------

/// Checks that pairs whose channel failed leave the stream table, and that their failure is still reported afterwards.
///
/// The table's size and the destroyed channels are checked once, at the end. The size after the sources alone is only
/// printed. The reasons are compared through `lastResumed`. That comparison cannot tell when a second write to a sink
/// recorded nothing, because the sink's first write has just recorded the same failure. Nor can it for a read of any
/// source after the first, because the source before it recorded the same failure.
void testErroredPairsErased() {
    std::printf("stream/errored-pairs-are-erased\n");
    drainResults();
    g_resumed.clear();
    constexpr int N = 200;   // pairs of each kind
    const std::string readFailed = std::string("err:1:\x01stream\x1f" "ECONNRESET\x1f" "read ECONNRESET");
    const std::string writeFailed = std::string("err:1:\x01stream\x1f" "EPIPE\x1f" "write EPIPE");

    // Mapped sources. Creating one requests its first read, and that read fails.
    const size_t base = streamTable().size();
    std::vector<std::shared_ptr<ChanLog>> srcLogs;
    int srcReasonsKept = 0;
    for (int i = 0; i < N; ++i) {
        auto log = std::make_shared<ChanLog>();
        auto* ch = new ErrChannel(log);
        const uint64_t chan = ch->id();
        const int64_t id = createMappedSource(ch, enc(nativeClosure1(&fromWireEval)));
        CHECK(log->reads.size() == 1);
        if (log->reads.empty()) continue;
        ChannelResult r;
        r.channelId = chan;
        r.token = log->reads.front();
        log->reads.pop_front();
        r.op = ChannelResult::Op::Read;
        r.err = ECONNRESET;
        r.reason = "read ECONNRESET";
        postChannelResult(std::move(r));
        channelDrain();
        streamRead(id);   // reads after the failure
        if (lastResumed() == readFailed) ++srcReasonsKept;
        channelDrain();
        srcLogs.push_back(log);
    }
    channelDrain();
    const size_t afterSources = streamTable().size();
    int srcDestroyed = 0;
    for (auto& l : srcLogs) srcDestroyed += l->destroyed ? 1 : 0;
    CHECK_MSG(srcReasonsKept == N, "sources reporting Stream.Failed after the error: " + std::to_string(srcReasonsKept));

    // Text channel sinks. The first write to each fails.
    std::vector<std::shared_ptr<ChanLog>> sinkLogs;
    int sinkReasonsKept = 0;
    for (int i = 0; i < N; ++i) {
        auto log = std::make_shared<ChanLog>();
        auto* ch = new ErrChannel(log);
        const uint64_t chan = ch->id();
        const int64_t id = createTextChannelSink(ch);
        streamWrite(id, "x");
        CHECK(log->writes.size() == 1);
        if (log->writes.empty()) continue;
        ChannelResult r;
        r.channelId = chan;
        r.token = log->writes.front();
        r.op = ChannelResult::Op::Write;
        r.err = EPIPE;
        r.reason = "write EPIPE";
        postChannelResult(std::move(r));
        channelDrain();
        streamWrite(id, "y");   // writes after the failure
        if (lastResumed() == writeFailed) ++sinkReasonsKept;
        channelDrain();
        sinkLogs.push_back(log);
    }
    channelDrain();
    const size_t afterSinks = streamTable().size();
    int sinkDestroyed = 0;
    for (auto& l : sinkLogs) sinkDestroyed += l->destroyed ? 1 : 0;
    CHECK_MSG(sinkReasonsKept == N, "sinks reporting Stream.Failed after the error: " + std::to_string(sinkReasonsKept));

    const std::string how = "table size " + std::to_string(base) + " -> " + std::to_string(afterSources) +
                            " after " + std::to_string(N) + " errored mapped sources -> " +
                            std::to_string(afterSinks) + " after " + std::to_string(N) +
                            " errored text sinks; channels destroyed: sources " + std::to_string(srcDestroyed) +
                            "/" + std::to_string(N) + ", sinks " + std::to_string(sinkDestroyed) + "/" +
                            std::to_string(N);
    std::printf("  %s\n", how.c_str());
    CHECK_MSG(afterSinks == base && srcDestroyed == N && sinkDestroyed == N, "STREAM-07: " + how);
}

}  // namespace

void runStreamTests() {
    testErroredPairsErased();
}

void registerStreamScenarios() {}
