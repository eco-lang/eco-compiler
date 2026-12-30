#pragma once

#include "AllocatorCommon.hpp"
#include "Heap.hpp"

namespace Elm {

// Code that copies heap objects, or that checks a collector's work by tracing the heap a second time, needs to find
// an object's children without relying on a collector's own scan. This component is that walk: one function,
// `visitHeapChildren`, which reads an object's tag and hands each of its child slots to a callable.
//
// A child slot is a field that is read as an HPointer. A field declared `HPointer` always is one. A field declared
// `Unboxable` is one only when its 2-bit slot kind, kept where `Heap.hpp` describes, is 0 (boxed); any other kind
// means that the field holds the bits of an Int, Float or Char.
//
// A child slot need not refer to an object in the collected heap. It may hold null, an embedded constant, or the
// address of an object in permanent or snapshot space. The `body` of a large String or Bytes is a child slot too, and
// addresses memory that has no `Header`. The walk passes all of these on, and leaves it to the callable to tell them
// apart. The word in a slot does not show that it addresses a large body. The tag of the object that holds the slot
// does.
//
// The walk declines some tags, which means that it visits nothing and says so in its result. `Tag_Free` and
// `Tag_Forward` do not mark live objects. A `Process` is a live object and has children, but is declined as well, so
// a caller that must follow them has to read its fields itself.
//
// The collectors copy and mark with per-tag scans of their own, which differ from this one in places:
// `forEachChildSlot` in NurseryChildWalk.hpp, for example, visits a `Process` and leaves out large bodies. A new tag
// needs a case here even if its objects have no children, because without one it is declined. In the collectors'
// scans only a tag with child slots needs one.

/// Calls `visit` on each child slot of the heap object `obj`, in field order, and returns whether the walk handles the
/// object's tag.
///
/// False means that the object was declined and nothing was visited, not that it has no children: it is the result for
/// `Tag_Process`, `Tag_Free`, `Tag_Forward` and any tag without a case here. An object that holds no HPointers gives
/// true with no calls.
///
/// `obj` must point at the `Header` of a heap object, so it must not be null or the body of a large String or Bytes.
/// The object must not move during the call.
///
/// `visit` is called as `visit(HPointer&)`, and its result is ignored. The reference is to the slot inside `obj`, so
/// `visit` may rewrite the slot, and it is valid until the object next moves or is freed. `visit` must not change the
/// object's header, counts or slot kinds, which the walk goes on reading. It must allow for a slot that holds null,
/// an embedded constant, the address of an object outside the collected heap, or the address of a large body, which
/// must not be read as an object. The word of a slot can hold other bits besides the address, so read the address
/// with `hpToAddr` and replace it with `retarget`, both in Heap.hpp.
///
/// Of an object with room for more slots than it uses, only those in use are visited, since the others may never have
/// been written: the first `n_values` of a `Closure`, `elems[hd, header.size)` of a `ListBacking` and
/// `elements[0, length)` of an `ElmArray`. Every value of a `DynRecord` is visited, whatever its `unboxed` field
/// holds. Hash slots are not visited.
template <typename F>
inline bool visitHeapChildren(void *obj, F &&visit) {
    Header *hdr = getHeader(obj);
    switch (hdr->tag) {
        // These hold no HPointers.
        case Tag_Int:
        case Tag_Float:
        case Tag_Char:
        case Tag_String:
        case Tag_StringUtf8Leaf:
        case Tag_ByteBuffer:
        case Tag_Tensor:
        case Tag_FieldGroup:
            return true;

        case Tag_Tuple2: {
            Tuple2 *t = static_cast<Tuple2 *>(obj);
            if (tupleFieldKind(hdr->unboxed, 0) == 0) visit(t->a.p);
            if (tupleFieldKind(hdr->unboxed, 1) == 0) visit(t->b.p);
            return true;
        }
        case Tag_Tuple3: {
            Tuple3 *t = static_cast<Tuple3 *>(obj);
            if (tupleFieldKind(hdr->unboxed, 0) == 0) visit(t->a.p);
            if (tupleFieldKind(hdr->unboxed, 1) == 0) visit(t->b.p);
            if (tupleFieldKind(hdr->unboxed, 2) == 0) visit(t->c.p);
            return true;
        }
        case Tag_Cons: {
            Cons *c = static_cast<Cons *>(obj);
            if (tupleFieldKind(hdr->unboxed, 0) == 0) visit(c->head.p);
            visit(c->tail);
            return true;
        }
        case Tag_ConsChunk: {
            ConsChunk *cv = static_cast<ConsChunk *>(obj);
            visit(cv->backing);
            visit(cv->next);
            return true;
        }
        case Tag_ListBacking: {
            if ((hdr->unboxed & 0x3) == 0) {
                ListBacking *lb = static_cast<ListBacking *>(obj);
                for (u32 i = lb->hd; i < hdr->size; i++)
                    visit(lb->elems[i].p);
            }
            return true;
        }
        case Tag_Custom: {
            // `customSlotKind` would serve for every field. The first loop reads the bitmap directly, without that
            // function's test for the fields whose kinds are in extension words. The `Record` case does the same.
            Custom *c = static_cast<Custom *>(obj);
            const u32 n = hdr->size, h = n < CUSTOM_HDR_SLOTS ? n : CUSTOM_HDR_SLOTS;
            for (u32 i = 0; i < h; i++)
                if (kindInWord(c->unboxed, i) == 0) visit(c->values[i].p);
            for (u32 i = h; i < n; i++)
                if (customSlotKind(c, i) == 0) visit(c->values[i].p);
            return true;
        }
        case Tag_Record: {
            Record *r = static_cast<Record *>(obj);
            const u32 n = hdr->size, h = n < RECORD_HDR_SLOTS ? n : RECORD_HDR_SLOTS;
            for (u32 i = 0; i < h; i++)
                if (kindInWord(r->unboxed, i) == 0) visit(r->values[i].p);
            for (u32 i = h; i < n; i++)
                if (recordSlotKind(r, i) == 0) visit(r->values[i].p);
            return true;
        }
        case Tag_DynRecord: {
            DynRecord *dr = static_cast<DynRecord *>(obj);
            visit(dr->fieldgroup);
            for (u32 i = 0; i < hdr->size; i++)
                visit(dr->values[i]);
            return true;
        }
        case Tag_Closure: {
            Closure *cl = static_cast<Closure *>(obj);
            for (u32 i = 0; i < cl->n_values; i++)
                if (closureSlotKind(cl, i) == 0) visit(cl->values[i].p);
            return true;
        }
        case Tag_Task: {
            Task *t = static_cast<Task *>(obj);
            if ((t->header.unboxed & 0x3) == 0) visit(t->value.p);
            visit(t->callback);
            visit(t->kill);
            visit(t->task);
            return true;
        }
        case Tag_Array: {
            ElmArray *arr = static_cast<ElmArray *>(obj);
            if ((arr->header.unboxed & 0x3) == 0)
                for (u32 i = 0; i < arr->length; i++)
                    visit(arr->elements[i].p);
            return true;
        }
        case Tag_StringSlice:
            visit(static_cast<ElmStringSlice *>(obj)->base);
            return true;
        case Tag_StringUtf8View:
            visit(static_cast<ElmStringUtf8View *>(obj)->base);
            return true;
        case Tag_ByteBufferSlice:
            visit(static_cast<ElmByteBufferSlice *>(obj)->base);
            return true;
        case Tag_Hashed: {
            ElmHashed *hd = static_cast<ElmHashed *>(obj);
            if (hashedValueKind(hd) == 0) visit(hd->value.p);
            return true;
        }
        case Tag_StringRope: {
            ElmStringRope *r = static_cast<ElmStringRope *>(obj);
            visit(r->left);
            visit(r->right);
            return true;
        }
        case Tag_LargeStringHeader:
            visit(static_cast<LargeStringHeader *>(obj)->body);
            return true;
        case Tag_LargeByteHeader:
            visit(static_cast<LargeByteHeader *>(obj)->body);
            return true;

        // Declined. A Process has children all the same: `root`, `stack` and `mailbox`.
        case Tag_Process:
        case Tag_Free:
        case Tag_Forward:
        default:
            return false;
    }
}

} // namespace Elm
