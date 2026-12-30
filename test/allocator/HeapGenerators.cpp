// Property tests of the collector need arbitrary object graphs. A generated graph is only a description, a list of
// nodes and the indices of its roots, and this file turns the nodes into real heap objects.
//
// The nodes are built in order, and a node's boxed fields may refer only to nodes built before it, so a graph has no
// cycles. A description holds arbitrary child numbers. Each is reduced modulo the number of objects built so far, and
// where there are none yet the field holds the Empty constant. The field group of a `DynRecord` is the exception: its
// number is not reduced, and the field is Empty when the number is out of range. When it is in range, the object it
// names may have any tag.
//
// The objects are for a collector to trace, not for Elm code to use:
//   - every unboxed field of one object holds the same value, and its slot is marked as an Int whatever the value is,
//     even a Float or the word of an embedded constant. A collector does not trace a slot of any unboxed kind;
//   - a closure's evaluator is an arbitrary word, so the closure must never be called.
//
// Nothing here roots an object. `allocateHeapGraph` and `allocateList` allocate through `Allocator::allocate`, which
// may collect, and they keep plain addresses between allocations. The caller must therefore give them a nursery with
// room for everything they build, or a collection may leave those addresses stale. The addresses that
// `allocateHeapGraph` returns can go stale at any later collection in the same way. An address that
// `allocateHeapGraphInOldGen` returns goes stale when a major collection frees its object or a compaction moves it.

#include <cassert>
#include <algorithm>
#include "Allocator.hpp"
#include "HeapGenerators.hpp"
#include "OldGenSpace.hpp"
#include "HeapHelpers.hpp"

namespace Elm {

/// Returns the word for the embedded constant `c`. For `Const_NullCons`, the index in the word is 0.
static HPointer createConstant(Constant c) {
    HPointer ptr{};
    ptr.ptr_ind = 1;
    ptr.constant = c;
    return ptr;
}

/// Returns the bitmap of 2-bit slot kinds for `boxed_flags`: 0, boxed, where the flag is true, and 1, Int, where it is
/// false.
///
/// `max_bits` is the width in bits of the container's bitmap field. Flags past the `max_bits / 2` slots it covers are
/// ignored. An object may have fewer fields than there are flags, and the kinds past its last field are then set too.
static u64 buildUnboxedBitmap(const std::vector<bool>& boxed_flags, size_t max_bits) {
    u64 bitmap = 0;
    const size_t max_slots = max_bits / 2;
    for (size_t i = 0; i < std::min(boxed_flags.size(), max_slots); i++) {
        if (!boxed_flags[i]) {
            bitmap |= (1ULL << (2 * i));
        }
    }
    return bitmap;
}

/// Returns the slot value that `head` describes for the head of a list cell.
///
/// A boxed head refers to the object of `allocated` at `head.child_index` modulo their number, or is Empty when there
/// are none. Otherwise the value is the one `head.unboxed` selects: a raw Int, Float or Char from `head`, or the word
/// of an embedded constant.
static Unboxable makeUnboxableFromConsHead(const ConsHeadDesc& head, const std::vector<void*>& allocated) {
    Unboxable val;
    if (head.head_boxed && !allocated.empty()) {
        size_t idx = head.child_index % allocated.size();
        val.p = AllocatorTestAccess::toPointer(allocated[idx]);
    } else if (head.head_boxed && allocated.empty()) {
        val.p = createConstant(Const_Empty);
    } else {
        switch (head.unboxed) {
            case UnboxedInt:
                val.i = head.int_val;
                break;
            case UnboxedFloat:
                val.f = head.float_val;
                break;
            case UnboxedChar:
                val = alloc::unboxedChar(head.char_val);
                break;
            case UnboxedUnit:
                val.p = createConstant(Const_Empty);
                break;
            case UnboxedEmptyRec:
                val.p = createConstant(Const_Empty);
                break;
            case UnboxedTrue:
                val.p = createConstant(Const_True);
                break;
            case UnboxedFalse:
                val.p = createConstant(Const_False);
                break;
            case UnboxedNil:
                val.p = createConstant(Const_Empty);
                break;
            case UnboxedNothing:
                val.p = createConstant(Const_Empty);
                break;
            case UnboxedEmptyString:
                val.p = createConstant(Const_Empty);
                break;
        }
    }
    return val;
}

/// Returns the value for one field of the object that `desc` describes.
///
/// When `is_boxed`, the field refers to the object of `allocated` at `child_index` modulo their number, or is Empty
/// when there are none. Otherwise the value is the one `desc.unboxed` selects: a raw Int, Float or Char from `desc`,
/// or the word of an embedded constant.
static Unboxable makeUnboxable(bool is_boxed, const HeapObjectDesc &desc, const std::vector<void *> &allocated,
                               size_t child_index) {
    Unboxable val;

    if (is_boxed && !allocated.empty()) {
        size_t idx = child_index % allocated.size();
        val.p = AllocatorTestAccess::toPointer(allocated[idx]);
    } else if (is_boxed && allocated.empty()) {
        val.p = createConstant(Const_Empty);
    } else {
        switch (desc.unboxed) {
            case UnboxedInt:
                val.i = desc.int_val;
                break;
            case UnboxedFloat:
                val.f = desc.float_val;
                break;
            case UnboxedChar:
                val = alloc::unboxedChar(desc.char_val);
                break;
            case UnboxedUnit:
                val.p = createConstant(Const_Empty);
                break;
            case UnboxedEmptyRec:
                val.p = createConstant(Const_Empty);
                break;
            case UnboxedTrue:
                val.p = createConstant(Const_True);
                break;
            case UnboxedFalse:
                val.p = createConstant(Const_False);
                break;
            case UnboxedNil:
                val.p = createConstant(Const_Empty);
                break;
            case UnboxedNothing:
                val.p = createConstant(Const_Empty);
                break;
            case UnboxedEmptyString:
                val.p = createConstant(Const_Empty);
                break;
        }
    }

    return val;
}

// The cells are built from the last element to the first, so that each cell's tail exists before the cell does.
HPointer allocateList(const ListDesc& list_desc, const std::vector<void*>& allocated) {
    auto& alloc = Allocator::instance();

    HPointer tail = createConstant(Const_Empty);

    for (auto it = list_desc.elements.rbegin(); it != list_desc.elements.rend(); ++it) {
        void* cons_obj = alloc.allocate(sizeof(Cons), Tag_Cons);
        Cons* cons = static_cast<Cons*>(cons_obj);
        Header* hdr = getHeader(cons_obj);

        cons->head = makeUnboxableFromConsHead(*it, allocated);

        cons->tail = tail;

        // The kind of the head: boxed, or Int whatever the raw value is.
        hdr->unboxed = it->head_boxed ? 0 : 1;

        tail = AllocatorTestAccess::toPointer(cons_obj);
    }

    return tail;
}

// `Allocator::allocate` writes the whole header, `size` included. Only a String's `size` is set again here, because the
// allocator works it out from a byte count that has been rounded up. For the same reason a `FieldGroup`'s `size` may be
// one more than its `count`.
std::vector<void *> allocateHeapGraph(const std::vector<HeapObjectDesc> &nodes) {
    auto &alloc = Allocator::instance();
    std::vector<void *> allocated;
    allocated.reserve(nodes.size());

    for (const auto &desc: nodes) {
        void *obj = nullptr;

        switch (desc.type) {
            case HeapObjectDesc::Int: {
                obj = alloc.allocate(sizeof(ElmInt), Tag_Int);
                ElmInt *elm_int = static_cast<ElmInt *>(obj);
                elm_int->value = desc.int_val;
                break;
            }

            case HeapObjectDesc::Float: {
                obj = alloc.allocate(sizeof(ElmFloat), Tag_Float);
                ElmFloat *elm_float = static_cast<ElmFloat *>(obj);
                elm_float->value = desc.float_val;
                break;
            }

            case HeapObjectDesc::Char: {
                obj = alloc.allocate(sizeof(ElmChar), Tag_Char);
                ElmChar *elm_char = static_cast<ElmChar *>(obj);
                elm_char->value = desc.char_val;
                break;
            }

            case HeapObjectDesc::String: {
                // An empty String is the Empty constant, never a heap object. The generator makes no such description.
                if (desc.string_chars.empty()) {
                    std::cerr << "ERROR: Empty string generated - should use Const_Empty" << std::endl;
                    std::abort();
                }

                size_t size = flatStringByteSize(desc.string_chars.size(), sizeof(u16));
                obj = alloc.allocate(size, Tag_String);
                ElmString *elm_string = static_cast<ElmString *>(obj);
                elm_string->header.size = static_cast<u32>(desc.string_chars.size());
                initStringHashSlot(elm_string);
                for (size_t i = 0; i < desc.string_chars.size(); i++) {
                    elm_string->chars[i] = desc.string_chars[i];
                }
                break;
            }

            case HeapObjectDesc::Tuple2: {
                obj = alloc.allocate(sizeof(Tuple2), Tag_Tuple2);
                Tuple2 *tuple = static_cast<Tuple2 *>(obj);
                Header *hdr = getHeader(obj);

                tuple->a = makeUnboxable(desc.a_boxed, desc, allocated, desc.child_a);
                tuple->b = makeUnboxable(desc.b_boxed, desc, allocated, desc.child_b);

                // One 2-bit kind per field: 0 is boxed, 1 is Int.
                hdr->unboxed = 0;
                if (!desc.a_boxed)
                    hdr->unboxed |= 1;
                if (!desc.b_boxed)
                    hdr->unboxed |= (1u << 2);
                break;
            }

            case HeapObjectDesc::Tuple3: {
                obj = alloc.allocate(sizeof(Tuple3), Tag_Tuple3);
                Tuple3 *tuple = static_cast<Tuple3 *>(obj);
                Header *hdr = getHeader(obj);

                tuple->a = makeUnboxable(desc.a_boxed, desc, allocated, desc.child_a);
                tuple->b = makeUnboxable(desc.b_boxed, desc, allocated, desc.child_b);
                tuple->c = makeUnboxable(desc.c_boxed, desc, allocated, desc.child_c);

                // One 2-bit kind per field: 0 is boxed, 1 is Int.
                hdr->unboxed = 0;
                if (!desc.a_boxed)
                    hdr->unboxed |= 1;
                if (!desc.b_boxed)
                    hdr->unboxed |= (1u << 2);
                if (!desc.c_boxed)
                    hdr->unboxed |= (1u << 4);
                break;
            }

            case HeapObjectDesc::Custom: {
                size_t num_values = std::min(desc.custom_values_boxed.size(), desc.custom_child_values.size());
                // A constructor without fields is an embedded constant, never a heap Custom, and heap validation
                // aborts on one. A description with no fields gets one unboxed Int field instead.
                const bool pad = (num_values == 0);
                size_t size = sizeof(Custom) + (pad ? 1 : num_values) * sizeof(Unboxable);
                obj = alloc.allocate(size, Tag_Custom);
                Custom *custom = static_cast<Custom *>(obj);

                custom->ctor = desc.ctor;
                custom->unboxed = pad ? 1 : buildUnboxedBitmap(desc.custom_values_boxed, 48);
                if (pad) custom->values[0].i = 0;

                for (size_t i = 0; i < num_values; i++) {
                    custom->values[i] = makeUnboxable(desc.custom_values_boxed[i], desc, allocated,
                                                      desc.custom_child_values[i]);
                }
                break;
            }

            case HeapObjectDesc::Record: {
                size_t num_values = std::min(desc.record_values_boxed.size(), desc.record_child_values.size());
                size_t size = sizeof(Record) + num_values * sizeof(Unboxable);
                obj = alloc.allocate(size, Tag_Record);
                Record *record = static_cast<Record *>(obj);

                record->unboxed = buildUnboxedBitmap(desc.record_values_boxed, 64);

                for (size_t i = 0; i < num_values; i++) {
                    record->values[i] = makeUnboxable(desc.record_values_boxed[i], desc, allocated,
                                                      desc.record_child_values[i]);
                }
                break;
            }

            case HeapObjectDesc::DynRecord: {
                size_t num_values = desc.dynrec_child_values.size();
                size_t size = sizeof(DynRecord) + num_values * sizeof(HPointer);
                obj = alloc.allocate(size, Tag_DynRecord);
                DynRecord *dynrec = static_cast<DynRecord *>(obj);

                dynrec->unboxed = 0;

                // Not reduced modulo the count, unlike the values below.
                if (!allocated.empty() && desc.dynrec_child_fieldgroup < allocated.size()) {
                    dynrec->fieldgroup = AllocatorTestAccess::toPointer(allocated[desc.dynrec_child_fieldgroup]);
                } else {
                    dynrec->fieldgroup = createConstant(Const_Empty);
                }

                for (size_t i = 0; i < num_values; i++) {
                    if (!allocated.empty()) {
                        size_t idx = desc.dynrec_child_values[i] % allocated.size();
                        dynrec->values[i] = AllocatorTestAccess::toPointer(allocated[idx]);
                    } else {
                        dynrec->values[i] = createConstant(Const_Empty);
                    }
                }
                break;
            }

            case HeapObjectDesc::FieldGroup: {
                size_t num_fields = desc.fieldgroup_ids.size();
                size_t size = sizeof(FieldGroup) + num_fields * sizeof(u32);
                obj = alloc.allocate(size, Tag_FieldGroup);
                FieldGroup *fieldgroup = static_cast<FieldGroup *>(obj);

                fieldgroup->count = num_fields;
                for (size_t i = 0; i < num_fields; i++) {
                    fieldgroup->fields[i] = desc.fieldgroup_ids[i];
                }
                break;
            }

            case HeapObjectDesc::Closure: {
                // With at most `CLOSURE_HDR_SLOTS` values, every kind fits in the closure's own bitmap and no extension
                // kind words are needed.
                size_t num_values = std::min({desc.closure_values_boxed.size(), desc.closure_child_values.size(),
                                              size_t{CLOSURE_HDR_SLOTS}});
                size_t size = sizeof(Closure) + num_values * sizeof(Unboxable);
                obj = alloc.allocate(size, Tag_Closure);
                Closure *closure = static_cast<Closure *>(obj);

                closure->n_values = num_values;
                closure->max_values = num_values;
                closure->unboxed = buildUnboxedBitmap(desc.closure_values_boxed, 40);
                closure->evaluator = reinterpret_cast<const EvaluatorDesc *>(desc.closure_evaluator_dummy);

                for (size_t i = 0; i < num_values; i++) {
                    closure->values[i] = makeUnboxable(desc.closure_values_boxed[i], desc, allocated,
                                                       desc.closure_child_values[i]);
                }
                break;
            }
        }

        if (obj) {
            allocated.push_back(obj);
        }
    }

    return allocated;
}

// A node whose allocation fails is left out of the result, so later objects then have a lower index than their nodes,
// and references are resolved against the objects actually built.
//
// `OldGenSpace::allocate` writes a header that holds only a colour, so the tag and the kinds are set here, and so is
// the size of a String, Custom, Record, DynRecord or FieldGroup.
std::vector<void *> allocateHeapGraphInOldGen(OldGenSpace& oldgen,
                                               const std::vector<HeapObjectDesc> &nodes) {
    std::vector<void *> allocated;
    allocated.reserve(nodes.size());

    // Returns a new object with its tag set, or null if the old generation has no room. `header.size` is left at 0,
    // and `getObjectSize` needs it for an object of variable size.
    auto allocInOldGen = [&oldgen](size_t size, Tag tag) -> void* {
        void* obj = oldgen.allocate(size);
        if (obj) {
            Header* hdr = getHeader(obj);
            hdr->tag = tag;
            // The colour is left alone: `allocate` chose it by the collector's phase, and an object allocated during
            // a mark or sweep must stay black.
            hdr->age = 0;
            hdr->unboxed = 0;
        }
        return obj;
    };

    for (const auto &desc: nodes) {
        void *obj = nullptr;

        switch (desc.type) {
            case HeapObjectDesc::Int: {
                obj = allocInOldGen(sizeof(ElmInt), Tag_Int);
                if (!obj) break;
                ElmInt *elm_int = static_cast<ElmInt *>(obj);
                elm_int->value = desc.int_val;
                break;
            }

            case HeapObjectDesc::Float: {
                obj = allocInOldGen(sizeof(ElmFloat), Tag_Float);
                if (!obj) break;
                ElmFloat *elm_float = static_cast<ElmFloat *>(obj);
                elm_float->value = desc.float_val;
                break;
            }

            case HeapObjectDesc::Char: {
                obj = allocInOldGen(sizeof(ElmChar), Tag_Char);
                if (!obj) break;
                ElmChar *elm_char = static_cast<ElmChar *>(obj);
                elm_char->value = desc.char_val;
                break;
            }

            case HeapObjectDesc::String: {
                // An empty String is the Empty constant, never a heap object. The generator makes no such description.
                if (desc.string_chars.empty()) {
                    std::cerr << "ERROR: Empty string generated - should use Const_Empty" << std::endl;
                    std::abort();
                }

                size_t size = flatStringByteSize(desc.string_chars.size(), sizeof(u16));
                obj = allocInOldGen(size, Tag_String);
                if (!obj) break;
                ElmString *elm_string = static_cast<ElmString *>(obj);
                Header* hdr = getHeader(obj);
                hdr->size = desc.string_chars.size();
                initStringHashSlot(elm_string);
                for (size_t i = 0; i < desc.string_chars.size(); i++) {
                    elm_string->chars[i] = desc.string_chars[i];
                }
                break;
            }

            case HeapObjectDesc::Tuple2: {
                obj = allocInOldGen(sizeof(Tuple2), Tag_Tuple2);
                if (!obj) break;
                Tuple2 *tuple = static_cast<Tuple2 *>(obj);
                Header *hdr = getHeader(obj);

                tuple->a = makeUnboxable(desc.a_boxed, desc, allocated, desc.child_a);
                tuple->b = makeUnboxable(desc.b_boxed, desc, allocated, desc.child_b);

                // One 2-bit kind per field: 0 is boxed, 1 is Int.
                hdr->unboxed = 0;
                if (!desc.a_boxed)
                    hdr->unboxed |= 1;
                if (!desc.b_boxed)
                    hdr->unboxed |= (1u << 2);
                break;
            }

            case HeapObjectDesc::Tuple3: {
                obj = allocInOldGen(sizeof(Tuple3), Tag_Tuple3);
                if (!obj) break;
                Tuple3 *tuple = static_cast<Tuple3 *>(obj);
                Header *hdr = getHeader(obj);

                tuple->a = makeUnboxable(desc.a_boxed, desc, allocated, desc.child_a);
                tuple->b = makeUnboxable(desc.b_boxed, desc, allocated, desc.child_b);
                tuple->c = makeUnboxable(desc.c_boxed, desc, allocated, desc.child_c);

                // One 2-bit kind per field: 0 is boxed, 1 is Int.
                hdr->unboxed = 0;
                if (!desc.a_boxed)
                    hdr->unboxed |= 1;
                if (!desc.b_boxed)
                    hdr->unboxed |= (1u << 2);
                if (!desc.c_boxed)
                    hdr->unboxed |= (1u << 4);
                break;
            }

            case HeapObjectDesc::Custom: {
                size_t num_values = std::min(desc.custom_values_boxed.size(), desc.custom_child_values.size());
                // As in `allocateHeapGraph`, a description with no fields gets one unboxed Int field.
                const bool pad = (num_values == 0);
                size_t size = sizeof(Custom) + (pad ? 1 : num_values) * sizeof(Unboxable);
                // More fields would need extension kind words, which this function does not write. WideObjectTest.cpp
                // tests objects that have them.
                assert(num_values <= CUSTOM_HDR_SLOTS);
                obj = allocInOldGen(size, Tag_Custom);
                if (!obj) break;
                Custom *custom = static_cast<Custom *>(obj);
                Header* hdr = getHeader(obj);
                hdr->size = pad ? 1 : num_values;

                custom->ctor = desc.ctor;
                custom->unboxed = pad ? 1 : buildUnboxedBitmap(desc.custom_values_boxed, 48);
                if (pad) custom->values[0].i = 0;

                for (size_t i = 0; i < num_values; i++) {
                    custom->values[i] = makeUnboxable(desc.custom_values_boxed[i], desc, allocated,
                                                      desc.custom_child_values[i]);
                }
                break;
            }

            case HeapObjectDesc::Record: {
                size_t num_values = std::min(desc.record_values_boxed.size(), desc.record_child_values.size());
                size_t size = sizeof(Record) + num_values * sizeof(Unboxable);
                assert(num_values <= RECORD_HDR_SLOTS);   // No extension kind words, as for a Custom.
                obj = allocInOldGen(size, Tag_Record);
                if (!obj) break;
                Record *record = static_cast<Record *>(obj);
                Header* hdr = getHeader(obj);
                hdr->size = num_values;

                record->unboxed = buildUnboxedBitmap(desc.record_values_boxed, 64);

                for (size_t i = 0; i < num_values; i++) {
                    record->values[i] = makeUnboxable(desc.record_values_boxed[i], desc, allocated,
                                                      desc.record_child_values[i]);
                }
                break;
            }

            case HeapObjectDesc::DynRecord: {
                size_t num_values = desc.dynrec_child_values.size();
                size_t size = sizeof(DynRecord) + num_values * sizeof(HPointer);
                obj = allocInOldGen(size, Tag_DynRecord);
                if (!obj) break;
                DynRecord *dynrec = static_cast<DynRecord *>(obj);
                Header* hdr = getHeader(obj);
                hdr->size = num_values;

                dynrec->unboxed = 0;

                // Not reduced modulo the count, unlike the values below.
                if (!allocated.empty() && desc.dynrec_child_fieldgroup < allocated.size()) {
                    dynrec->fieldgroup = AllocatorTestAccess::toPointer(allocated[desc.dynrec_child_fieldgroup]);
                } else {
                    dynrec->fieldgroup = createConstant(Const_Empty);
                }

                for (size_t i = 0; i < num_values; i++) {
                    if (!allocated.empty()) {
                        size_t idx = desc.dynrec_child_values[i] % allocated.size();
                        dynrec->values[i] = AllocatorTestAccess::toPointer(allocated[idx]);
                    } else {
                        dynrec->values[i] = createConstant(Const_Empty);
                    }
                }
                break;
            }

            case HeapObjectDesc::FieldGroup: {
                size_t num_fields = desc.fieldgroup_ids.size();
                size_t size = sizeof(FieldGroup) + num_fields * sizeof(u32);
                obj = allocInOldGen(size, Tag_FieldGroup);
                if (!obj) break;
                FieldGroup *fieldgroup = static_cast<FieldGroup *>(obj);
                Header* hdr = getHeader(obj);
                hdr->size = num_fields;

                fieldgroup->count = num_fields;
                for (size_t i = 0; i < num_fields; i++) {
                    fieldgroup->fields[i] = desc.fieldgroup_ids[i];
                }
                break;
            }

            case HeapObjectDesc::Closure: {
                // With at most `CLOSURE_HDR_SLOTS` values, every kind fits in the closure's own bitmap and no extension
                // kind words are needed.
                // Unlike the other variable-sized objects here, `header.size` is left at 0, so `getObjectSize` counts
                // none of the values.
                size_t num_values = std::min({desc.closure_values_boxed.size(), desc.closure_child_values.size(),
                                              size_t{CLOSURE_HDR_SLOTS}});
                size_t size = sizeof(Closure) + num_values * sizeof(Unboxable);
                obj = allocInOldGen(size, Tag_Closure);
                if (!obj) break;
                Closure *closure = static_cast<Closure *>(obj);

                closure->n_values = num_values;
                closure->max_values = num_values;
                closure->unboxed = buildUnboxedBitmap(desc.closure_values_boxed, 40);
                closure->evaluator = reinterpret_cast<const EvaluatorDesc *>(desc.closure_evaluator_dummy);

                for (size_t i = 0; i < num_values; i++) {
                    closure->values[i] = makeUnboxable(desc.closure_values_boxed[i], desc, allocated,
                                                       desc.closure_child_values[i]);
                }
                break;
            }
        }

        if (obj) {
            allocated.push_back(obj);
        }
    }

    return allocated;
}

} // namespace Elm
