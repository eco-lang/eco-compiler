// The host's value builder (eco_embed.h "Building", plans/native-port-values.md steps 3 and 8): `eco_builder` over
// the shared builder front end (DynamicBuilder.hpp), with one of two stores. A snapshot builder (the snapshot
// store) runs on any thread and writes into heap-layout objects in snapshot space. A direct builder (the direct
// store) runs only inside the delivery that made it, on the eco thread, and writes straight into the Elm heap; each
// of its calls may collect (AllowCollectScope, HEAP_083), and it is expired when its delivery returns.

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

struct eco_builder {
    std::optional<Elm::dyn::BasicBuilder<Elm::snapshot::SnapshotStore>> snap;
    // A direct builder: its builder while its delivery runs, empty once the delivery has ended or the builder was
    // sent (the builder's stacks are then no longer scanned).
    std::optional<Elm::dyn::BasicBuilder<Elm::dyn::DirectStore>> direct;
    bool isDirect = false;
    eco_port* port = nullptr;        // a direct builder's port
    uint64_t delivery = 0;           // a direct builder's delivery
    Elm::embedapi::DeliveryFrame* frame = nullptr;   // the frame that lists it, while it does
    int code = 0;                    // a spent direct builder's status, kept after `direct` is dropped
    std::string error;               // and its error
};

namespace Elm::embedapi {

namespace {
thread_local int t_buildStatus = 0;

int codeOf(dyn::BuildError e) { return static_cast<int>(e); }

// A direct builder's state goes into `code`/`error` when it is spent, so it outlives the builder itself.
void keepError(eco_builder* b) {
    if (b->direct && b->code == 0) {
        b->code = codeOf(b->direct->errorCode());
        b->error = b->direct->error();
    }
}

// Spends the direct builder `b` with `code` and drops its builder, so nothing it built stays scanned.
void spendDirect(eco_builder* b, dyn::BuildError code, const std::string& why) {
    if (b->code == 0) {
        b->code = codeOf(code);
        b->error = why;
    }
    b->direct.reset();
}

// The status of `b`'s last call, recorded for `eco_last_build_status` and, on failure, `eco_last_error`.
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

// Runs `f` on `b`'s builder: the snapshot one, or the direct one inside its delivery with collections allowed for
// the call. A direct builder used after its delivery, off the eco thread, or from inside a fill is spent with
// EXPIRED, NOT_IN_CALLBACK or IN_FILL.
// Tests only (ECO_TEST_DIRECT_COLLECT=N in the environment, or setDirectCollectForTest): a minor collection before
// every allocation a direct builder makes and after every direct-builder call, and a major one every Nth, so that
// every build runs with its values and the program's moving (DirectStore::setCollectForTest).
std::atomic<int> g_directCollect{-1};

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
    // After the call too, so the next call starts with every value moved; not after `finish`, whose caller holds
    // the result in a plain local until it queues it.
    if (forced && collectAfter) dyn::DirectStore::collectForTest();
    if (!ok) {
        keepError(b);
        b->direct.reset();
    }
    return report(b, ok);
}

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
        // A nullary constructor would need no end: refuse it here, so begin_ctor is always closed by end (put_ctor
        // makes nullary ones).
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
        // A direct builder's value is in the heap: it is sent, not finished.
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
    // Finishing may box the root, which may collect.
    return run(
        b,
        [&](auto& bb) {
            if constexpr (std::is_same_v<std::decay_t<decltype(bb)>, dyn::BasicBuilder<dyn::DirectStore>>) {
                return bb.finish(out);
            } else {
                return bb.refuse(dyn::BuildError::Type, "not a direct builder");
            }
        },
        /*collectAfter=*/false);
}

int finishDirectSlot(eco_builder* b, tg::Slot* out) {
    // An Int, Float or Char root stays raw (no box, REP_BOX_001); anything else is the HPointer `finishDirect`
    // gives. Nothing here allocates.
    return run(
        b,
        [&](auto& bb) {
            if constexpr (std::is_same_v<std::decay_t<decltype(bb)>, dyn::BasicBuilder<dyn::DirectStore>>) {
                return bb.finishSlot(out);
            } else {
                return bb.refuse(dyn::BuildError::Type, "not a direct builder");
            }
        },
        /*collectAfter=*/false);
}

}  // namespace Elm::embedapi
