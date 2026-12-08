// The runtime side of the host's value API (runtime/include/eco/eco_embed.h, plans/native-port-values.md):
// cursors that read Elm values in the heap or in snapshots, deliveries and their ids, and the type-graph
// introspection a host builds and reads by.
//
// The C functions are thin wrappers, defined twice from eco_value_api.inc: weak in the runtime library, strong in
// the embedding library (eco_embed.cpp), as the port functions are.

#ifndef ECO_EMBED_ECO_VALUE_HPP
#define ECO_EMBED_ECO_VALUE_HPP

#include "../allocator/JsonMapping.hpp"
#include "../allocator/SnapshotSpace.hpp"
#include "../allocator/TypeGraph.hpp"
#include "../allocator/RootedSlots.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

struct eco_port;
struct eco_builder;

namespace Elm::embedapi {

// ---- Deliveries ----------------------------------------------------------------------------------------------
//
// A delivery is the runtime calling a host with an outgoing payload on the eco thread. Borrowed cursors made in it
// record its id and are refused once it has ended. Nested host calls keep the outer delivery's id.

// Returns the id of the delivery running on this thread, or 0.
uint64_t currentDelivery();

// Marks the calling thread as inside a delivery for its lifetime; an inner scope keeps the outer id.
class DeliveryScope {
public:
    DeliveryScope();
    ~DeliveryScope();
    DeliveryScope(const DeliveryScope&) = delete;
    DeliveryScope& operator=(const DeliveryScope&) = delete;

private:
    uint64_t saved_;
};

// The state of one delivery (plans/native-port-values.md step 8.2), made by the transition frame
// (PortRuntime::callHostWithBoundary) around one host callback: its handle table, a rooted sequence whose entry 0
// is the payload (`eco_callback_payload`) and whose later entries are the values the host pinned (`eco_value_pin`),
// and the direct builders made in it, which `expireBuilders` spends when the callback returns. Eco thread only.
class DeliveryFrame {
public:
    DeliveryFrame(eco_port* port, tg::Slot payload);
    ~DeliveryFrame();
    DeliveryFrame(const DeliveryFrame&) = delete;
    DeliveryFrame& operator=(const DeliveryFrame&) = delete;

    // Spends every direct builder made in this delivery (ECO_BUILD_EXPIRED) and drops what they hold.
    void expireBuilders();

    eco_port* port;
    alloc::RootedElems table;
    std::vector<uint32_t> types;              // the type of each table entry
    std::vector<eco_builder*> builders;       // the direct builders made in this delivery, not yet freed
    DeliveryFrame* outer;
};

// The innermost delivery frame of the calling thread, or null.
DeliveryFrame* currentFrame();

// Returns the calling thread's heap epoch: the heap generation in the top 16 bits, the pauses it has entered below.
// 0 on a thread with no heap.
uint64_t currentEpoch();

// ---- Cursors -------------------------------------------------------------------------------------------------

// The layout of `eco_value` (eco_embed.h): 64 bytes, never allocating.
struct Rep {
    uint64_t bits = 0;                      // w0: the slot's word; a JSON scalar's payload
    uint32_t kind = 0;                      // w1: slot kind (0 boxed, 1 Int, 2 Float, 3 Char)
    uint32_t type = tg::kNoType;            //     and type
    snapshot::Snapshot* owner = nullptr;    // w2: the snapshot an owned cursor reads, null when borrowed
    uint8_t mode = 0;                       // w3: Typed, or JsonNode
    uint8_t src = 0;                        //     json::Node::Src
    uint8_t nodeKind = 0;                   //     json::NodeKind
    uint8_t just = 0;                       //     json::Node::just
    uint8_t strForm = 0;                    //     json::Str::Form of a scalar string
    uint8_t boolean = 0;                    //     a scalar's boolean
    uint16_t pad = 0;
    uint64_t bits2 = 0;                     // w4: the second slot of a MaybeBox or DictPair node
    uint32_t kind2 = 0;                     // w5
    uint32_t type2 = tg::kNoType;
    uint64_t epoch = 0;                     // w6: the heap epoch when made (borrowed only)
    uint64_t delivery = 0;                  // w7: the delivery it was made in (borrowed only)
};
static_assert(sizeof(Rep) == 64, "eco_value is 64 bytes");

enum Mode : uint8_t { Typed = 0, JsonNode = 1 };

// Returns a borrowed cursor at `s` (a heap value), for the current delivery.
Rep borrowed(tg::Slot s);
// Returns an owned cursor at `s` (a value in the snapshot `owner`, which the cursor does not hold a reference on).
Rep owned(snapshot::Snapshot* owner, tg::Slot s);

// The validity and read statuses (ECO_VALUE_*).
enum Status : int { Ok = 0, Expired = 1, Stale = 2, NotPinnable = 3, WrongKind = 4, NoSuchField = 5,
                    OutOfRange = 6, Nothing = 7, NotInCallback = 8 };

// Returns Ok, Expired or Stale for `r`.
Status validity(const Rep& r);

// Sets the calling thread's last value status (and, unless Ok, its last error text).
void setStatus(Status s, const char* what = nullptr);
int lastStatus();

// The calling thread's last error text, shared with the port functions' `eco_last_error`.
std::string& lastErrorText();

// ---- The read API, behind the C functions (EcoValue.cpp) ----

int typeKind(uint32_t t);
uint32_t typeCtorCount(uint32_t t);
const char* typeCtorName(uint32_t t, uint32_t c);
uint32_t typeCtorArity(uint32_t t, uint32_t c);
uint32_t typeCtorArg(uint32_t t, uint32_t c, uint32_t i);
uint32_t ctorIndexByName(uint32_t t, const char* name);
uint32_t typeFieldCount(uint32_t t);
const char* typeFieldName(uint32_t t, uint32_t i);
uint32_t typeField(uint32_t t, uint32_t i);
uint32_t typeFieldIndex(uint32_t t, const char* name, size_t len);
uint32_t typeArgCount(uint32_t t);
uint32_t typeArg(uint32_t t, uint32_t i);
std::string typePrint(uint32_t t);
uint32_t typeLookup(const char* printed, size_t len);

int valueKind(const Rep& r);
int valueJsonKind(const Rep& r);
uint32_t valueType(const Rep& r);
int64_t valueInt(const Rep& r);
double valueFloat(const Rep& r);
uint32_t valueChar(const Rep& r);
int valueBool(const Rep& r);
int valueStringSegments(const Rep& r, int (*seg)(const void*, size_t, int, void*), void* user);
size_t valueStringUtf8(const Rep& r, char* out, size_t cap);
size_t valueStringLength(const Rep& r);
void valueBytes(const Rep& r, const uint8_t** data, size_t* len);
uint32_t valueCount(const Rep& r);
int valueAt(const Rep& r, uint32_t i, Rep& out);
int valueField(const Rep& r, const char* name, size_t len, Rep& out);
const char* valueCtorName(const Rep& r);
uint32_t valueCtorIndex(const Rep& r);
int valueJust(const Rep& r, Rep& out);
int valueDynamic(const Rep& r, Rep& out);

}  // namespace Elm::embedapi

struct eco_iter;
struct eco_owned_value;
struct eco_value;
struct eco_builder;

namespace Elm::embedapi {

eco_iter* iterNew(const Rep& r);
int iterNext(eco_iter* it, Rep* elem, Rep* val);
void iterFree(eco_iter* it);
// An owned copy of the value `r` (the C `eco_owned_value` is a `snapshot::Snapshot`), or null with the status set.
eco_owned_value* retain(const Rep& r);
// A cursor at the root of `s`.
Rep rootOf(const snapshot::Snapshot* s);

// ---- Inside a delivery (step 8.5) ----
int callbackPayload(Rep* out);
int pin(const Rep& v, uint32_t* handle);
int handleValue(uint32_t handle, Rep* out);

// ---- The builder, behind the C functions (EcoBuilder.cpp) ----
// A direct builder for `port` (whose payload type is `type`), made in the current delivery, or spent with
// NOT_A_PORT (`incomingPort` false) or NOT_IN_CALLBACK (no delivery).
eco_builder* builderNewDirect(eco_port* port, uint32_t type, bool incomingPort);
// Spends a direct builder whose delivery has ended; DeliveryFrame::expireBuilders.
void expireDirect(eco_builder* b);
bool builderIsDirect(const eco_builder* b);
eco_port* builderPort(const eco_builder* b);
// Finishes a direct builder, inside its delivery: its value, boxed, in `*out`. An ECO_BUILD_* code.
int finishDirect(eco_builder* b, HPointer* out);
// Finishes a direct builder as `finishDirect` does, giving the root as a slot: an Int, Float or Char root raw with its
// kind, never boxed (plans/primitive-boxing-elimination.md step 8). Returns 0, or non-zero as `finishDirect` does.
int finishDirectSlot(eco_builder* b, tg::Slot* out);
// Tests only: a minor collection at the start of every direct-builder call, and a major one every `every`th (0 for
// none). Without a call, the environment's ECO_TEST_DIRECT_COLLECT decides.
void setDirectCollectForTest(int every);

eco_builder* builderNew(uint32_t type);
// A builder made spent with the ECO_BUILD_* `code`, for the port functions' own refusals.
eco_builder* builderNewRefused(int code, const char* why);
void builderFree(eco_builder* b);
int builderStatus(const eco_builder* b);
const char* builderError(const eco_builder* b);
int lastBuildStatus();
int putInt(eco_builder* b, int64_t v);
int putFloat(eco_builder* b, double v);
int putChar(eco_builder* b, uint32_t c);
int putBool(eco_builder* b, int v);
int putUnit(eco_builder* b);
int putStringUtf8(eco_builder* b, const char* s, size_t n);
int putStringUtf16(eco_builder* b, const uint16_t* s, size_t n);
int putBytes(eco_builder* b, const uint8_t* d, size_t n);
int putBytesLent(eco_builder* b, const uint8_t* d, size_t n, void (*release)(void*), void* ctx);
int putStringUtf16Lent(eco_builder* b, const uint16_t* u, size_t n, void (*release)(void*), void* ctx);
int putBytesFill(eco_builder* b, size_t cap, size_t (*fill)(uint8_t*, size_t, void*), void* user);
int putBytesFillFrom(eco_builder* b, const Rep& src, size_t cap,
                     size_t (*fill)(const uint8_t*, size_t, uint8_t*, size_t, void*), void* user);
int putCtor(eco_builder* b, const char* name, size_t n);
int putValue(eco_builder* b, const Rep& v);
int beginList(eco_builder* b);
int beginArray(eco_builder* b);
int beginTuple(eco_builder* b);
int beginRecord(eco_builder* b);
int field(eco_builder* b, const char* name, size_t n);
int beginCtor(eco_builder* b, const char* name, size_t n);
int beginCtorIndex(eco_builder* b, uint32_t index);
int putNothing(eco_builder* b);
int beginJust(eco_builder* b);
int beginDict(eco_builder* b);
int beginSet(eco_builder* b);
int beginDynamic(eco_builder* b, uint32_t inner);
int jsonNull(eco_builder* b);
int jsonBool(eco_builder* b, int v);
int jsonInt(eco_builder* b, int64_t v);
int jsonFloat(eco_builder* b, double v);
int jsonStringUtf8(eco_builder* b, const char* s, size_t n);
int jsonStringUtf16(eco_builder* b, const uint16_t* s, size_t n);
int jsonBeginArray(eco_builder* b);
int jsonBeginObject(eco_builder* b);
int jsonKeyUtf8(eco_builder* b, const char* s, size_t n);
int jsonKeyUtf16(eco_builder* b, const uint16_t* s, size_t n);
int end(eco_builder* b);
eco_owned_value* builderFinish(eco_builder* b);

// Test hook: calls `fn` with a borrowed cursor at `s` inside a delivery, with collection forbidden, as an outgoing
// port's subscriber is called.
void withBorrowedForTest(tg::Slot s, void (*fn)(const eco_value*, void*), void* user);

}  // namespace Elm::embedapi

#endif  // ECO_EMBED_ECO_VALUE_HPP
