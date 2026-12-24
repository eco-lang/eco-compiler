#pragma once

// The code that collects the nursery, the space where most new objects are allocated, has to follow and rewrite the
// references inside an object, and builds with `ECO_HEAP_VALIDATE` check them again afterwards. This component is a
// walk over those references. The nursery runs in one of two modes, region or semi-space, chosen by the
// `nursery_regions` setting. The walk is used in region mode, by the minor collection and by the tenure job, which
// copies objects that have survived long enough to the old generation.
//
// A child slot is a slot that the collector reads as an HPointer. A field declared `HPointer` is one, apart from the
// `body` described below. A field declared `Unboxable` is one only when its 2-bit slot kind is 0 (boxed); any other
// kind means that it holds the bits of an Int, Float or Char. `Heap.hpp` describes where each object keeps its kinds.
//
// The `body` of a large String or Bytes is not a child slot here. It addresses memory that has no `Header`, so it
// cannot be copied or scanned as an object. In a region minor collection or a tenure job, the code that copies the
// header object records the body's address instead, so that the body is known to be in use.
//
// `forEachChildSlot` visits the child slots of one object. `nurseryTagHasChildren` tells from the tag alone whether
// there can be any, so that an object without them need not be queued for a scan. The two must agree: a new tag whose
// objects have child slots needs a case in both. Nothing here reports a missing one: the object is taken to have no
// children.
//
// Some scans do not use this walk for every tag. `NurserySpace::scanEntryR`, the region minor collection's scan, has
// its own code for `Cons`, `ListBacking` and `ElmArray`, and the code that copies objects in a tenure job has its own
// for `Cons`. A change to the child slots of one of those types must be made there too.
//
// Other walks are separate, and a new tag whose objects have child slots needs a case in them as well. Among them are
// the semi-space scans, `NurserySpace::scanObject` and `scanEntryP`, the second of which has its own tag test,
// `tagHasChildren` in NurseryParallel.cpp, and the old generation's `scanChildren` and `fixPointersInObject`.
// `visitHeapChildren` in HeapChildWalk.hpp visits large bodies, declines a `Process`, whose three pointers are visited
// here, and returns whether it handled the tag.

#include "AllocatorCommon.hpp"
#include "Heap.hpp"

namespace Elm {

/// Calls `f` on each child slot of the object at `obj`, in field order.
///
/// `obj` must point at the `Header` of an object, so it must not be null or the body of a large String or Bytes. The
/// object need not be in the nursery. It must not move during the call, and because the walk reads it without locks or
/// atomics, no other thread may change its tag, counts, slot kinds or child slots meanwhile.
///
/// `f` is called as `f(HPointer&)`, and its result is ignored. The reference is to the slot inside `obj`, valid until
/// the object next moves or is freed, and `f` may rewrite the slot through it. `f` must not change the object's tag,
/// counts or slot kinds, which the walk goes on reading. A slot may hold null, an embedded constant or the address of
/// an object outside the nursery, and `f` must tell these apart itself. The word can hold other bits besides the
/// address, so read the address with `hpToAddr`, and use `retarget` to point the slot at an object's new place.
///
/// Of an object with room for more slots than it uses, only those in use are considered: the first `n_values` of a
/// `Closure`, `elems[hd, header.size)` of a `ListBacking` and `elements[0, length)` of an `ElmArray`. A `DynRecord`'s
/// `fieldgroup` and all its values are visited, whatever its `unboxed` field holds. Hash slots are not visited. An
/// object whose tag has no case here, a large String or Bytes header among them, gives no calls.
template <typename F>
inline void forEachChildSlot(void* obj, F&& f) {
    Header* hdr = getHeader(obj);
    switch (hdr->tag) {
        case Tag_Tuple2: {
            Tuple2* t = static_cast<Tuple2*>(obj);
            if (tupleFieldKind(hdr->unboxed, 0) == 0) f(t->a.p);
            if (tupleFieldKind(hdr->unboxed, 1) == 0) f(t->b.p);
            break;
        }
        case Tag_Tuple3: {
            Tuple3* t = static_cast<Tuple3*>(obj);
            if (tupleFieldKind(hdr->unboxed, 0) == 0) f(t->a.p);
            if (tupleFieldKind(hdr->unboxed, 1) == 0) f(t->b.p);
            if (tupleFieldKind(hdr->unboxed, 2) == 0) f(t->c.p);
            break;
        }
        case Tag_Custom: {
            // `customSlotKind` would serve for every field. The first loop reads the bitmap directly, without that
            // function's test for the fields whose kinds are in extension words. The `Record` case does the same.
            Custom* c = static_cast<Custom*>(obj);
            const u32 n = hdr->size, h = n < CUSTOM_HDR_SLOTS ? n : CUSTOM_HDR_SLOTS;
            for (u32 i = 0; i < h; i++)
                if (kindInWord(c->unboxed, i) == 0) f(c->values[i].p);
            for (u32 i = h; i < n; i++)
                if (customSlotKind(c, i) == 0) f(c->values[i].p);
            break;
        }
        case Tag_Record: {
            Record* r = static_cast<Record*>(obj);
            const u32 n = hdr->size, h = n < RECORD_HDR_SLOTS ? n : RECORD_HDR_SLOTS;
            for (u32 i = 0; i < h; i++)
                if (kindInWord(r->unboxed, i) == 0) f(r->values[i].p);
            for (u32 i = h; i < n; i++)
                if (recordSlotKind(r, i) == 0) f(r->values[i].p);
            break;
        }
        case Tag_DynRecord: {
            DynRecord* dr = static_cast<DynRecord*>(obj);
            f(dr->fieldgroup);
            for (u32 i = 0; i < hdr->size; i++) f(dr->values[i]);
            break;
        }
        case Tag_Closure: {
            Closure* cl = static_cast<Closure*>(obj);
            for (u32 i = 0; i < cl->n_values; i++)
                if (closureSlotKind(cl, i) == 0) f(cl->values[i].p);
            break;
        }
        case Tag_Cons: {
            Cons* c = static_cast<Cons*>(obj);
            if (tupleFieldKind(hdr->unboxed, 0) == 0) f(c->head.p);
            f(c->tail);
            break;
        }
        case Tag_ConsChunk: {
            ConsChunk* cv = static_cast<ConsChunk*>(obj);
            f(cv->backing);
            f(cv->next);
            break;
        }
        case Tag_ListBacking: {
            if ((hdr->unboxed & 0x3) != 0) break;
            ListBacking* lb = static_cast<ListBacking*>(obj);
            for (u32 i = lb->hd; i < hdr->size; i++) f(lb->elems[i].p);
            break;
        }
        case Tag_Task: {
            Task* t = static_cast<Task*>(obj);
            if ((t->header.unboxed & 0x3) == 0) f(t->value.p);
            f(t->callback);
            f(t->kill);
            f(t->task);
            break;
        }
        case Tag_Process: {
            Process* p = static_cast<Process*>(obj);
            f(p->root);
            f(p->stack);
            f(p->mailbox);
            break;
        }
        case Tag_Array: {
            ElmArray* arr = static_cast<ElmArray*>(obj);
            if ((arr->header.unboxed & 0x3) != 0) break;
            for (u32 i = 0; i < arr->length; i++) f(arr->elements[i].p);
            break;
        }
        case Tag_StringSlice: f(static_cast<ElmStringSlice*>(obj)->base); break;
        case Tag_StringUtf8View: f(static_cast<ElmStringUtf8View*>(obj)->base); break;
        case Tag_ByteBufferSlice: f(static_cast<ElmByteBufferSlice*>(obj)->base); break;
        case Tag_Hashed: {
            ElmHashed* hd = static_cast<ElmHashed*>(obj);
            if (hashedValueKind(hd) == 0) f(hd->value.p);
            break;
        }
        case Tag_StringRope: {
            ElmStringRope* r = static_cast<ElmStringRope*>(obj);
            f(r->left);
            f(r->right);
            break;
        }
        default:
            break;
    }
}

/// Returns whether an object with tag `tag` can have a child slot, that is, whether `forEachChildSlot` has a case for
/// it.
///
/// True does not mean that a given object has one: an `ElmArray` of raw Ints, for example, has none. A large String or
/// Bytes header gives false, although its `body` refers to memory that the collector must keep.
inline bool nurseryTagHasChildren(uint32_t tag) {
    switch (tag) {
        case Tag_Tuple2: case Tag_Tuple3: case Tag_Custom: case Tag_Record:
        case Tag_DynRecord: case Tag_Closure: case Tag_Cons: case Tag_ConsChunk:
        case Tag_ListBacking: case Tag_Task: case Tag_Process: case Tag_Array:
        case Tag_StringSlice: case Tag_StringUtf8View: case Tag_ByteBufferSlice:
        case Tag_StringRope: case Tag_Hashed:
            return true;
        default:
            return false;
    }
}

}  // namespace Elm
