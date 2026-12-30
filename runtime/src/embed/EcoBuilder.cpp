// The builder functions of `EcoValue.hpp`, for both kinds of builder.
//
// The checking and assembling of a value is `dyn::BasicBuilder` (`DynamicBuilder.hpp`), a template over the store that
// makes the objects. An `eco_builder` holds one of two instances of it, which this file calls the inner builder: one
// over `snapshot::SnapshotStore` for a snapshot builder, or one over `dyn::DirectStore` for a direct builder. Each
// function that adds a part is a lambda that makes the same call on either, and `run` picks the instance.
//
// The rest of the file is mostly about when a direct builder may be used. Its inner builder keeps heap values alive and
// may collect, so `run` checks before each call that the delivery it belongs to is the current one and that a
// collection may start. When a direct builder is spent, the inner one is destroyed at once, so that the collector no
// longer scans its values, and the reason is kept in the `eco_builder`.

#include "EcoValue.hpp"

#include "../allocator/Allocator.hpp"
#include "../allocator/DirectStore.hpp"
#include "../allocator/DynamicBuilder.hpp"
#include "../allocator/SnapshotStore.hpp"
#include "../../include/eco/eco_embed.h"

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <type_traits>

/// A host's builder of one Elm value: a snapshot builder or a direct builder.
///
/// It has no lock, so one thread at a time may use it, and a direct builder is for the eco thread alone. `code` and
/// `error` are used only for a direct builder, because a snapshot builder's failure stays in `snap`.
struct eco_builder {
    /// The inner builder of a snapshot builder, there for as long as the `eco_builder` is. Empty in a direct builder.
    std::optional<Elm::dyn::BasicBuilder<Elm::snapshot::SnapshotStore>> snap;
    /// The inner builder of a direct builder. Empty once that is spent, and in a snapshot builder.
    std::optional<Elm::dyn::BasicBuilder<Elm::dyn::DirectStore>> direct;
    bool isDirect = false;
    eco_port* port = nullptr;        ///< The port a direct builder was made for. Not owned. Otherwise null.
    uint64_t delivery = 0;           ///< The `currentDelivery` a direct builder was made in, or 0 if it was made spent.
    Elm::embedapi::DeliveryFrame* frame = nullptr;   ///< The frame that lists it, or null. Not owned.
    int code = 0;                    ///< The `ECO_BUILD_*` code that spent a direct builder, or 0.
    std::string error;               ///< The reason that goes with `code`.
};

namespace Elm::embedapi {

namespace {
/// The code that `lastBuildStatus` returns: the calling thread's last build failure, or 0. Adding a part successfully
/// leaves it alone.
thread_local int t_buildStatus = 0;

/// Returns the `ECO_BUILD_*` code for `e`. The enumeration has the same numbers.
int codeOf(dyn::BuildError e) { return static_cast<int>(e); }

/// Copies the failure of the direct builder `b`'s inner builder, if it has one, into `b`, so that it outlasts the inner
/// builder. A failure already recorded in `b` is kept instead.
void keepError(eco_builder* b) {
    if (b->direct && b->code == 0) {
        b->code = codeOf(b->direct->errorCode());
        b->error = b->direct->error();
    }
}

/// Spends the direct builder `b` with `code` and the reason `why`, unless `b` has a failure recorded already, and
/// destroys its inner builder, so that the collector no longer scans its values.
void spendDirect(eco_builder* b, dyn::BuildError code, const std::string& why) {
    if (b->code == 0) {
        b->code = codeOf(code);
        b->error = why;
    }
    b->direct.reset();
}

/// Returns the `ECO_BUILD_*` code of a call on `b`: 0 if `ok`, and otherwise the code that spent `b`.
///
/// A failure is also recorded as the thread's last build status and last error text, and a success changes neither. If
/// `ok` is false, `b` must be spent, or its inner builder must have failed.
int report(eco_builder* b, bool ok) {
    if (ok) return 0;
    if (b->isDirect) {
        keepError(b);
        t_buildStatus = b->code;
        lastErrorText() = "eco: " + b->error;
        return t_buildStatus;
    }
    t_buildStatus = codeOf(b->snap->errorCode());
    lastErrorText() = "eco: " + b->snap->error();
    return t_buildStatus;
}

/// The number that `setDirectCollectForTest` or the environment variable `ECO_TEST_DIRECT_COLLECT` gave, or -1 while
/// neither has been read. Above 0, direct builders force minor collections, and a major one follows each whose count on
/// its thread is a multiple of the number. Any negative number counts as not read.
std::atomic<int> g_directCollect{-1};

/// Returns the number in `g_directCollect`. If it is not known yet, takes it from the environment, 0 if the variable is
/// not set, and passes it on to `DirectStore`.
int directCollectEvery() {
    int n = g_directCollect.load(std::memory_order_relaxed);
    if (n < 0) {
        const char* env = std::getenv("ECO_TEST_DIRECT_COLLECT");
        n = env ? std::atoi(env) : 0;
        g_directCollect.store(n, std::memory_order_relaxed);
        dyn::DirectStore::setCollectForTest(n);
    }
    return n;
}

/// Makes one call on `b`, which must not be null: runs `f` on its inner builder and returns the code, as `report` does.
///
/// `f` must accept either type of inner builder by reference, and return whether the call succeeded. If it returns
/// false, it must have left the inner builder failed.
///
/// For a snapshot builder `f` always runs, and a spent inner builder refuses the call itself. For a direct builder
/// these checks come first, in this order, and `f` runs only if they pass:
///
///   - `b` must not be spent. If it is, its first failure is reported again.
///   - The delivery `b` was made in must be the calling thread's current one. Otherwise `b` is spent as expired. The
///     current delivery is a fact about the thread, so use on another thread, which is not allowed, also ends here.
///   - An `AllowCollectScope` must be granted, which lets `f` collect. Otherwise `b` is spent, with `InFill` if the
///     thread is in a host's fill or segment callback, and else with `NotInCallback`.
///
/// A host callback that `f` calls must not build into `b`, or finish, send or free it. For a direct `b` each of these
/// can destroy the inner builder, which `f` goes on using when the callback returns. For a snapshot `b`, finishing,
/// sending and freeing do destroy it, and a part added there may take the place that `f` has already checked for its
/// own part.
///
/// `collectAfter` says whether a collection may be forced after `f`, when a test has asked for that. It must be false
/// if `f` gives the caller a heap word, which would be stale after it.
template <class F>
int run(eco_builder* b, F&& f, bool collectAfter = true) {
    if (!b->isDirect) return report(b, f(*b->snap));
    if (!b->direct) return report(b, false);
    if (b->direct->errorCode() != dyn::BuildError::None) return report(b, false);
    if (currentDelivery() != b->delivery) {
        spendDirect(b, dyn::BuildError::Expired, "the direct builder's delivery has ended");
        return report(b, false);
    }
    AllowCollectScope scope;
    switch (scope.refusal()) {
        case AllowCollectScope::Refusal::None: break;
        case AllowCollectScope::Refusal::InFill:
            spendDirect(b, dyn::BuildError::InFill, "a direct builder cannot be used from inside a fill or segment callback");
            return report(b, false);
        default:
            spendDirect(b, dyn::BuildError::NotInCallback, "a direct builder works only in its delivery, on the eco thread");
            return report(b, false);
    }
    const bool forced = directCollectEvery() > 0;
    const bool ok = f(*b->direct);
    // `DirectStore` forces collections only before it allocates. This one can also move what `f` has just made.
    if (forced && collectAfter) dyn::DirectStore::collectForTest();
    if (!ok) {
        keepError(b);
        b->direct.reset();
    }
    return report(b, ok);
}

/// Returns whether the type that the inner builder `bb` gives as `expectedType` is that of a JSON value.
///
/// The `json*` functions that put a boolean, a number or a string check this first, because the inner builder's calls
/// that they use also accept a plain Bool, Int, Float or String.
template <class BB>
bool jsonPosition(BB& bb) {
    const uint32_t e = bb.expectedType();
    return e == dyn::kJsonAny || (tg::valid(e) && tg::builtinOf(e) == EcoBuiltin::JsonValue);
}

}  // namespace

int lastBuildStatus() { return t_buildStatus; }

void setDirectCollectForTest(int every) {
    g_directCollect.store(every, std::memory_order_relaxed);
    dyn::DirectStore::setCollectForTest(every);
}

eco_builder* builderNew(uint32_t type) {
    auto* b = new eco_builder();
    b->snap.emplace(snapshot::SnapshotStore{}, type);
    if (!tg::valid(type)) b->snap->refuse(dyn::BuildError::Type, "not a type of the program's type graph");
    return b;
}

eco_builder* builderNewRefused(int code, const char* why) {
    auto* b = new eco_builder();
    b->snap.emplace(snapshot::SnapshotStore{}, tg::kNoType);
    b->snap->refuse(static_cast<dyn::BuildError>(code), why ? why : "refused");
    return b;
}

eco_builder* builderNewDirect(eco_port* port, uint32_t type, bool incomingPort) {
    auto* b = new eco_builder();
    b->isDirect = true;
    b->port = port;
    DeliveryFrame* frame = currentFrame();
    if (!incomingPort) {
        spendDirect(b, dyn::BuildError::NotAPort, "not a registered incoming port");
    } else if (frame == nullptr || currentDelivery() == 0) {
        spendDirect(b, dyn::BuildError::NotInCallback, "a direct builder is made only inside a delivery");
    } else {
        b->delivery = currentDelivery();
        b->direct.emplace(dyn::DirectStore{}, type);
        b->frame = frame;
        frame->builders.push_back(b);
    }
    return b;
}

void expireDirect(eco_builder* b) {
    keepError(b);
    spendDirect(b, dyn::BuildError::Expired, "the direct builder's delivery has ended");
    // The frame empties its list itself, and may be gone when `b` is freed.
    b->frame = nullptr;
}

bool builderIsDirect(const eco_builder* b) { return b && b->isDirect; }
eco_port* builderPort(const eco_builder* b) { return b ? b->port : nullptr; }

void builderFree(eco_builder* b) {
    if (!b) return;
    if (b->frame) {
        auto& v = b->frame->builders;
        for (auto it = v.begin(); it != v.end(); ++it) {
            if (*it == b) {
                v.erase(it);
                break;
            }
        }
    }
    delete b;
}

int builderStatus(const eco_builder* b) {
    if (!b) return codeOf(dyn::BuildError::Type);
    if (b->isDirect) return b->code != 0 ? b->code : (b->direct ? codeOf(b->direct->errorCode()) : 0);
    return codeOf(b->snap->errorCode());
}

const char* builderError(const eco_builder* b) {
    if (!b) return "eco: no builder";
    if (b->isDirect) return b->code != 0 || !b->direct ? b->error.c_str() : b->direct->error().c_str();
    return b->snap->error().c_str();
}

int putInt(eco_builder* b, int64_t v) { return run(b, [&](auto& bb) { return bb.putInt(v); }); }
int putFloat(eco_builder* b, double v) { return run(b, [&](auto& bb) { return bb.putFloat(v); }); }
int putChar(eco_builder* b, uint32_t c) { return run(b, [&](auto& bb) { return bb.putChar(c); }); }
int putBool(eco_builder* b, int v) { return run(b, [&](auto& bb) { return bb.putBool(v != 0); }); }
int putUnit(eco_builder* b) { return run(b, [&](auto& bb) { return bb.putUnit(); }); }
int putStringUtf8(eco_builder* b, const char* s, size_t n) {
    return run(b, [&](auto& bb) { return bb.putStringUtf8(s ? s : "", s ? n : 0); });
}
int putStringUtf16(eco_builder* b, const uint16_t* s, size_t n) {
    return run(b, [&](auto& bb) { return bb.putStringUtf16(s, s ? n : 0); });
}
int putBytes(eco_builder* b, const uint8_t* d, size_t n) {
    return run(b, [&](auto& bb) { return bb.putBytes(d, d ? n : 0); });
}
int putBytesLent(eco_builder* b, const uint8_t* d, size_t n, void (*release)(void*), void* ctx) {
    return run(b, [&](auto& bb) { return bb.putBytesLent(d, n, release, ctx); });
}
int putStringUtf16Lent(eco_builder* b, const uint16_t* u, size_t n, void (*release)(void*), void* ctx) {
    return run(b, [&](auto& bb) { return bb.putStringUtf16Lent(u, n, release, ctx); });
}
int putBytesFill(eco_builder* b, size_t cap, size_t (*fill)(uint8_t*, size_t, void*), void* user) {
    return run(b, [&](auto& bb) {
        if (!fill) return bb.refuse(dyn::BuildError::Type, "no fill function");
        return bb.putBytesFill(cap, fill, user);
    });
}
int putBytesFillFrom(eco_builder* b, const Rep& src, size_t cap,
                     size_t (*fill)(const uint8_t*, size_t, uint8_t*, size_t, void*), void* user) {
    return run(b, [&](auto& bb) {
        if (!fill) return bb.refuse(dyn::BuildError::Type, "no fill function");
        if (validity(src) != Ok) return bb.refuse(dyn::BuildError::Type, "the fill's source is not readable now");
        if (src.mode != Typed) return bb.refuse(dyn::BuildError::Type, "the fill's source must be BYTES");
        return bb.putBytesFillFrom(tg::Slot{src.bits, src.kind, src.type}, cap, fill, user);
    });
}
int putCtor(eco_builder* b, const char* name, size_t n) {
    return run(b, [&](auto& bb) { return bb.putCtor(std::string_view(name ? name : "", name ? n : 0)); });
}
int putValue(eco_builder* b, const Rep& v) {
    return run(b, [&](auto& bb) {
        if (validity(v) != Ok) return bb.refuse(dyn::BuildError::Type, "the value is not readable now");
        if (v.mode == JsonNode) {
            if (static_cast<json::Node::Src>(v.src) != json::Node::Src::Word)
                return bb.refuse(dyn::BuildError::Type,
                                 "a synthetic Json.Value node cannot be put on its own; put its Json.Value");
            return bb.putValueSlot(tg::Slot{v.bits, 0, dyn::kJsonAny});
        }
        return bb.putValueSlot(tg::Slot{v.bits, v.kind, v.type});
    });
}
int beginList(eco_builder* b) { return run(b, [&](auto& bb) { return bb.beginList(tg::kNoType); }); }
int beginArray(eco_builder* b) { return run(b, [&](auto& bb) { return bb.beginArray(tg::kNoType); }); }
int beginTuple(eco_builder* b) { return run(b, [&](auto& bb) { return bb.beginTuple(tg::kNoType); }); }
int beginRecord(eco_builder* b) { return run(b, [&](auto& bb) { return bb.beginRecord(tg::kNoType); }); }
int field(eco_builder* b, const char* name, size_t n) {
    return run(b, [&](auto& bb) { return bb.selectField(std::string_view(name ? name : "", name ? n : 0)); });
}
int beginCtor(eco_builder* b, const char* name, size_t n) {
    return run(b, [&](auto& bb) {
        // The inner builder would accept a constructor without arguments and complete it at once, so that the host's
        // `eco_end` would try to close the container around it, or fail if there is none. Only the constructors of the
        // expected type itself are looked at. If that type is erased, one without arguments of the type inside it is
        // not refused here.
        const uint32_t t = bb.expectedType();
        const std::string nm(name ? name : "", name ? n : 0);
        if (tg::valid(t)) {
            const uint32_t idx = ctorIndexByName(t, nm.c_str());
            if (idx != 0xFFFFFFFFu && typeCtorArity(t, idx) == 0)
                return bb.refuse(dyn::BuildError::Type, "`" + nm + "` takes no arguments: use eco_put_ctor");
        }
        return bb.beginCtor(tg::kNoType, nm);
    });
}
int beginCtorIndex(eco_builder* b, uint32_t index) {
    return run(b, [&](auto& bb) {
        // As in `beginCtor`, and with the same gap for an erased type.
        const uint32_t t = bb.expectedType();
        if (tg::valid(t) && index < typeCtorCount(t) && typeCtorArity(t, index) == 0)
            return bb.refuse(dyn::BuildError::Type, "the constructor takes no arguments: use eco_put_ctor");
        return bb.beginCtorIndex(tg::kNoType, index);
    });
}
int putNothing(eco_builder* b) { return run(b, [&](auto& bb) { return bb.beginMaybe(tg::kNoType, false); }); }
int beginJust(eco_builder* b) { return run(b, [&](auto& bb) { return bb.beginMaybe(tg::kNoType, true); }); }
int beginDict(eco_builder* b) { return run(b, [&](auto& bb) { return bb.beginDict(tg::kNoType); }); }
int beginSet(eco_builder* b) { return run(b, [&](auto& bb) { return bb.beginSet(tg::kNoType); }); }
int beginDynamic(eco_builder* b, uint32_t inner) { return run(b, [&](auto& bb) { return bb.beginDynamic(inner); }); }

int jsonNull(eco_builder* b) { return run(b, [&](auto& bb) { return bb.putJsonNull(); }); }
int jsonBool(eco_builder* b, int v) {
    return run(b, [&](auto& bb) {
        if (!jsonPosition(bb)) return bb.refuse(dyn::BuildError::Type, "not a Json.Value position");
        return bb.putBool(v != 0);
    });
}
int jsonInt(eco_builder* b, int64_t v) {
    return run(b, [&](auto& bb) {
        if (!jsonPosition(bb)) return bb.refuse(dyn::BuildError::Type, "not a Json.Value position");
        return bb.putInt(v);
    });
}
int jsonFloat(eco_builder* b, double v) {
    return run(b, [&](auto& bb) {
        if (!jsonPosition(bb)) return bb.refuse(dyn::BuildError::Type, "not a Json.Value position");
        return bb.putFloat(v);
    });
}
int jsonStringUtf8(eco_builder* b, const char* s, size_t n) {
    return run(b, [&](auto& bb) {
        if (!jsonPosition(bb)) return bb.refuse(dyn::BuildError::Type, "not a Json.Value position");
        return bb.putStringUtf8(s ? s : "", s ? n : 0);
    });
}
int jsonStringUtf16(eco_builder* b, const uint16_t* s, size_t n) {
    return run(b, [&](auto& bb) {
        if (!jsonPosition(bb)) return bb.refuse(dyn::BuildError::Type, "not a Json.Value position");
        return bb.putStringUtf16(s, s ? n : 0);
    });
}
int jsonBeginArray(eco_builder* b) { return run(b, [&](auto& bb) { return bb.beginJsonArray(); }); }
int jsonBeginObject(eco_builder* b) { return run(b, [&](auto& bb) { return bb.beginJsonObject(); }); }
int jsonKeyUtf8(eco_builder* b, const char* s, size_t n) {
    return run(b, [&](auto& bb) { return bb.jsonKeyUtf8(s ? s : "", s ? n : 0); });
}
int jsonKeyUtf16(eco_builder* b, const uint16_t* s, size_t n) {
    return run(b, [&](auto& bb) { return bb.jsonKeyUtf16(s, s ? n : 0); });
}
int end(eco_builder* b) { return run(b, [&](auto& bb) { return bb.end(); }); }

eco_owned_value* builderFinish(eco_builder* b) {
    if (!b) return nullptr;
    if (b->isDirect) {
        // The value of a direct builder is in the heap, so it cannot be an owned value.
        if (b->direct) spendDirect(b, dyn::BuildError::DirectFinish, "a direct builder is sent, not finished");
        report(b, false);
        builderFree(b);
        return nullptr;
    }
    tg::Slot root;
    if (!b->snap->finishSlot(&root)) {
        report(b, false);
        delete b;
        return nullptr;
    }
    snapshot::Snapshot* s = b->snap->store().release();
    s->root = root;
    t_buildStatus = 0;
    delete b;
    return reinterpret_cast<eco_owned_value*>(s);
}

int finishDirect(eco_builder* b, HPointer* out) {
    return run(
        b,
        [&](auto& bb) {
            // `run` compiles this for both stores. A snapshot builder has no heap value to give, so it is refused.
            if constexpr (std::is_same_v<std::decay_t<decltype(bb)>, dyn::BasicBuilder<dyn::DirectStore>>) {
                return bb.finish(out);
            } else {
                return bb.refuse(dyn::BuildError::Type, "not a direct builder");
            }
        },
        /*collectAfter=*/false);
}

int finishDirectSlot(eco_builder* b, tg::Slot* out) {
    return run(
        b,
        [&](auto& bb) {
            // `run` compiles this for both stores. A snapshot builder has no heap value to give, so it is refused.
            if constexpr (std::is_same_v<std::decay_t<decltype(bb)>, dyn::BasicBuilder<dyn::DirectStore>>) {
                return bb.finishSlot(out);
            } else {
                return bb.refuse(dyn::BuildError::Type, "not a direct builder");
            }
        },
        /*collectAfter=*/false);
}

}  // namespace Elm::embedapi
