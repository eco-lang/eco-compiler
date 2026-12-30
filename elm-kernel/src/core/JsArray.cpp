#include "JsArray.hpp"
#include "allocator/Allocator.hpp"

namespace Elm::Kernel::JsArray {

HPointer initializeFromList(u32 max, HPointer list, int wantedKind) {

    // `list` is copied into a rooted local because `allocArray` may move it. `arr` is rooted for the allocation of a
    // new chunk view after the walk.
    HPointer current = list;
    HPointer arr = alloc::listNil();
    Elm::StackRootGuard roots(&current, &arr);

    arr = alloc::allocArray(max);

    // A list may mix cons cells and chunk views, and the cursor reads both. `arr` is not a builder, so there must be no
    // GC point until it is filled. The cursor and the pushes never allocate.
    u32 count = 0;
    alloc::RootedListCursor cursor(current);
    Unboxable head;
    u8 kind;
    while (count < max && cursor.read(head, kind)) {
        void* arrObj = Allocator::resolveFast(arr);
        if (wantedKind > 0) {
            // A list of Ints, Floats or Chars must hold them raw, so a boxed head is a defect and is not converted.
            if (kind != wantedKind) canonicalKindDefect("a list head of the wrong kind", "JsArray.initializeFromList");
            Unboxable v = head;
            alloc::arrayPushKind(arrObj, v, static_cast<u8>(wantedKind));
        } else {
            alloc::arrayPushConverted(arrObj, head, kind);
        }
        cursor.advance();
        ++count;
    }

    // The walk may have stopped inside the run of a chunk view, with `cursor.idx` elements of it taken. The rest is
    // then a new view that starts after those. `advance` does not leave a run that is used up (the next `read` would),
    // so in that case the rest is the view's `next`. In every other case it is the cursor's node.
    HPointer remaining = cursor.node;
    if (cursor.idx > 0 && !alloc::isNil(remaining) && remaining.ptr_ind == 0) {
        void* obj = Allocator::resolveFast(remaining);
        if (getHeader(obj)->tag == Tag_ConsChunk) {
            ConsChunk* cv = static_cast<ConsChunk*>(obj);
            ListBacking* lb = static_cast<ListBacking*>(
                Allocator::resolveFast(cv->backing));
            u32 run = lb->header.size - cv->offset;
            if (cv->len < run) run = cv->len;
            if (cursor.idx >= run) {
                remaining = cv->next;
            } else {
                remaining = alloc::consChunkView(
                    cv->backing, cv->offset + cursor.idx,
                    cv->len - cursor.idx, cv->next,
                    static_cast<u8>(getHeader(obj)->unboxed & 0x3));
            }
        }
    }

    Elm::StackRootGuard remGuard(&remaining);
    return alloc::tuple2(alloc::boxed(arr), alloc::boxed(remaining), 0);
}

} // namespace Elm::Kernel::JsArray
