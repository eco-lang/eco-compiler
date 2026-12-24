//===- RuntimeExports.h - C-linkage runtime functions for LLVM calls ------===//
//
// Native code compiled from Elm, whether built ahead of time or by the JIT, cannot call C++ member functions or
// include headers: it calls runtime functions by symbol name. This header declares such functions, a C ABI through
// which generated code and C++ code build Elm values, read them, apply closures and talk to the collector.
//
// A value crosses this ABI in one of two forms. A boxed value is an `HPtr`, the 64-bit HPointer word that `Heap.hpp`
// defines: it refers to a heap object, or is an embedded constant (a Bool, the Empty constant, a constructor without
// fields), told apart by its `ptr_ind` bit. Word 0 is neither. An unboxed Int, Float or Char is a raw 64-bit word: the
// Int, the Float's bits, or the Char's 32-bit code point zero-extended. Which form a slot holds is its slot kind, the
// 2-bit code `Heap.hpp` defines (0 boxed, 1 Int, 2 Float, 3 Char). Several functions take a kind bitmap that packs one
// such code per slot, slot i at bits 2i+1..2i. Bool is always boxed. A parameter kind (`ParamKind`, `PK_Boxed` to
// `PK_Char`) uses the same four codes for an argument or a result.
//
// Three facts shape the functions below.
//
// Most allocations may run a collection, and a collection moves nursery objects. A function here that allocates keeps
// the HPointer arguments it still needs rooted across that allocation, unless its comment says otherwise. It cannot see
// the caller's copies: the caller must root any HPointer it needs afterwards, as `HeapHelpers.hpp` sets out. A function
// whose comment says "May collect" or "A GC point" can make such a collection happen. One that never allocates on the
// heap or collects is called gc-leaf, and the code generator can declare it so that LLVM places no statepoint, a point
// where the collector can find the live pointers, around a call of it.
//
// A read of a heap field through a getter stays inside one runtime call. If generated code computed the field's address
// itself, LLVM could move that arithmetic past a statepoint and load from where the object used to be. The getters
// resolve the object and load the field in the same call.
//
// Allocation comes in several families with the same object layouts: a plain function that roots its arguments and may
// collect; a `_fast` function that bumps the nursery and returns 0 when that fails, never collecting; a `_slow`
// function that runs a collection before it takes nursery space; and an `_at` function that writes an object into
// storage the caller has already reserved. When the heap is exhausted, the functions that may collect print a message
// and abort; they never return 0 for it. A new object's payload is not initialised, apart from what its allocator's
// comment says is written. Unless that comment says otherwise, the caller must write every field before its next
// allocation or safepoint.
//
// Heap operations act on the calling thread's heap, which must exist (`Allocator::initThread`). Most functions here do
// not check that. This component also keeps state of its own for each thread: the print destination, the literal
// cache, the list and String scratch stacks, the rope leaf stack, the cache of flattened ropes, and the counts of the
// cons-site census.

#ifndef ECO_RUNTIME_EXPORTS_H
#define ECO_RUNTIME_EXPORTS_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "Heap.hpp"

#if !defined(_WIN32)
#include <pthread.h>
#endif

namespace Elm { struct EvalParamLayout; }

using Elm::HPtr;

/// Returns the `HPtr` whose bits are the bits of `p`. An evaluator with a boxed result returns it as a `void*`
/// (`void *(void *[])`), and this gives the value back.
inline HPtr ptr0ToHPtr(void* p) {
    return HPtr::fromBits(reinterpret_cast<uint64_t>(p));
}

extern "C" {

//===----------------------------------------------------------------------===//
// Output Capture API (for EcoRunner)
//===----------------------------------------------------------------------===//

/// Sends the calling thread's printed output to `stream`, and returns the previous destination.
///
/// The output is what `eco_output_text` and the print functions below write; `eco_crash` always writes to stderr.
/// `stream` must be null, meaning stderr, or point to a `std::ostringstream`. The pointer is kept, so the stream must
/// outlive its use as the destination.
void* eco_set_output_stream(void* stream);

/// Returns the calling thread's print destination as `eco_set_output_stream` set it, or null for stderr.
void* eco_get_output_stream();

//===----------------------------------------------------------------------===//
// Process exit code and main thread
//===----------------------------------------------------------------------===//

/// Records `code` as the process's exit code. One value is kept for the whole process, 0 until set.
///
/// The store is relaxed: it orders no other memory access.
void eco_set_exit_code(int code);

/// Returns the code last recorded by `eco_set_exit_code`, or 0 if none was.
int eco_get_exit_code();

#if !defined(_WIN32)
/// Records `thread` as the process's main thread, for `eco_process_main_thread`.
///
/// Meant to be called once, before any other thread reads it; a second call overwrites the recorded thread
/// with no synchronisation against a concurrent reader.
void eco_set_process_main_thread(pthread_t thread);

/// Returns the thread recorded by `eco_set_process_main_thread`, or the calling thread if none was
/// recorded.
pthread_t eco_process_main_thread();
#endif

/// Sets the guest argv, a command line that `eco::guestArgv` gives in place of the operating system's.
///
///   argc >= 0: the override becomes a copy of argv[0..argc); a null argv or argv[i] gives "". argc == 0 is an
///              override with no arguments. The caller need not keep argv alive.
///   argc <  0: clears the override.
///
/// There is one override for the whole process. Setting and reading it are guarded by a lock, so any thread may do
/// either.
void eco_set_guest_argv(int argc, const char *const *argv);

//===----------------------------------------------------------------------===//
// Allocation Functions
//===----------------------------------------------------------------------===//

/// Allocates `size` bytes for an object with tag `tag`, keeping the HPointers in `roots` current across any
/// collection, and returns the object's address (not an HPointer; `Allocator::wrap` gives one). Never returns null. May
/// collect.
///
/// The header is written as `initHeaderForTag` writes it, which takes the header's size field from `tag` and `size`.
/// The caller writes the rest. Bit i of `hptr_mask` marks `roots[i]` as an HPointer to keep current; the other slots,
/// such as unboxed Int, Float or Char values, are left alone. After the call the caller must read its HPointers back
/// from `roots`, which a collection updates in place. `n_roots` must be at most 64, which is asserted only when the
/// roots are used, and `roots` may be null when `n_roots` or `hptr_mask` is 0.
///
/// A `size` at or above the large-object threshold goes through `Allocator::allocate`, which places the object as the
/// large-object policy says. A smaller one is bumped from the nursery without collecting if it fits, and otherwise
/// allocated by `Allocator::allocateSlow`, which collects.
void* eco_alloc_with_roots(uint32_t tag, uint64_t size,
                            uint64_t* roots, uint32_t n_roots,
                            uint64_t hptr_mask);

/// Allocates a Custom value with constructor tag `ctor_id` and `field_count` fields, all of kind 0 (boxed), and
/// returns it. May collect.
///
/// The extension kind words, which a value of more than `CUSTOM_HDR_SLOTS` fields needs, are zeroed; the fields are not
/// written. `field_count` must not be 0 (asserted): a constructor without fields is an embedded constant. Above
/// `CUSTOM_MAX_FIELDS` it calls `ecoFatalWideObject`, which aborts.
HPtr eco_alloc_custom(uint32_t ctor_id, uint32_t field_count);
/// Allocates as `eco_alloc_custom` does, with a hash slot after the extension kind words: the header has
/// `kHashSlotFlag`, and the slot is 0 until a hash is written there. May collect.
HPtr eco_alloc_custom_hash_slot(uint32_t ctor_id, uint32_t field_count);

/// Allocates a cons cell holding `head` and `tail`, and returns it. May collect.
///
/// `head_unboxed` is the head's slot kind; `head` is an HPointer when it is 0 and a raw Int, Float or Char word
/// otherwise. Both HPointer arguments are kept current across the allocation. When the global `eco_g_cons_sites` is
/// set, the call is counted against its return address. `ECO_HEAP_VALIDATE` builds check the head as
/// `validateListSlotKind` describes.
HPtr eco_alloc_cons(uint64_t head, HPtr tail, uint32_t head_unboxed);

// List scratch stack.
//
// A loop that builds a list by consing one element at a time can instead push each element onto this per-thread stack
// and build the list once at the end, with no cell allocated per iteration. An accumulation brackets its pushes between
// `eco_scratch_mark`, which returns the stack depth, and one of `eco_scratch_finish`, `eco_scratch_finish_fwd` or
// `eco_scratch_abandon` with that depth, which pops back to it; accumulations nest in stack order. The boxed entries
// are collector roots, kept current by an external root scanner (`RootSet::addExternalRootScanner`), so code may
// allocate between pushes.

/// Returns the current depth of the calling thread's scratch stack, to pass to the call that ends this accumulation.
///
/// Registers the stack's root scanner with the calling thread's root set the first time, and again (after emptying the
/// stack) when the heap has been reset since (`Allocator::heapGeneration`). Every accumulation must start here: the
/// push and finish functions do not check for a reset.
int64_t eco_scratch_mark(void);

/// Returns the address of the calling thread's scratch stack record, {bits at +0, kinds at +8, len at +16, cap at
/// +24}, for code that pushes inline. gc-leaf. The address is the same for the thread's life. Call it only after
/// `eco_scratch_mark`.
void* eco_list_scratch_state(void);

/// Pushes the HPointer `value` onto the calling thread's scratch stack. gc-leaf.
void eco_scratch_push_boxed(HPtr value);

/// Pushes the raw word `bits`, of slot kind `kind` (its low 2 bits), onto the calling thread's scratch stack. gc-leaf.
void eco_scratch_push_scalar(uint64_t bits, int64_t kind);

/// Returns the list `e[top-1] :: ... :: e[mark] :: next`, where `e` are the entries pushed since `eco_scratch_mark`
/// returned `mark`, and pops them. Returns `next` itself when nothing was pushed. May collect otherwise.
///
/// When list chunks are on (`eco_g_list_chunks`) and there are at least `LIST_CHUNK_MIN_ELEMS` entries, they become
/// chunk chains of the uniform kind `kind` (its low 2 bits): several if they are too many for one
/// (`alloc::chunkChainFits`), and fewer than `LIST_CHUNK_MIN_ELEMS` left over become cons cells. Every entry must then
/// have been pushed with the kind `kind`, which only `ECO_HEAP_VALIDATE` builds check, by aborting. Otherwise each
/// entry becomes a cons cell of the kind it was pushed with. `mark` must not exceed the depth (asserted).
HPtr eco_scratch_finish(int64_t mark, HPtr next, int64_t kind);

/// Returns the list `e[mark] :: e[mark+1] :: ... :: e[top-1] :: rest`, the entries in the order they were pushed, and
/// pops them. May collect unless nothing was pushed.
///
/// In all else it is as `eco_scratch_finish`, with `rest` for `next`.
HPtr eco_scratch_finish_fwd(int64_t mark, HPtr rest, int64_t kind);

/// Pops the entries pushed since `eco_scratch_mark` returned `mark`, building nothing. A `mark` above the current depth
/// is ignored. gc-leaf.
void eco_scratch_abandon(int64_t mark);

/// Returns the list that starts `idx` elements into the list node `node`: `node` itself when `idx` is 0, and otherwise
/// a new chunk view of the same run. May collect when `idx` is not 0.
///
/// A nonzero `idx` requires `node` to be a chunk view (asserted) with more than `idx` elements left in its run, which
/// is not checked.
HPtr eco_list_pos_view(HPtr node, int64_t idx);

/// Returns the first code point of the String `s`, or -1 when `s` is empty. gc-leaf. With `eco_string_uncons_rest` it
/// gives the parts of what `String.uncons` returns, without the `Maybe` and the tuple.
int32_t eco_string_uncons_char(HPtr s);

/// Returns the String of what follows the first code point of `s`, as `String.uncons` gives it. The Empty constant
/// gives itself. May collect.
HPtr eco_string_uncons_rest(HPtr s);

// String spans.
//
// Generated code can walk a String's units in place, through a pair of raw pointers into a flat String, one whose units
// lie in one run. A collection can move the units, so the pointers must be derived from the String again after each GC
// point.

/// Returns the address of the first unit of the flat String `s`: the units of a UTF-16 leaf or a large String, a
/// slice's base units at its offset, a UTF-8 leaf's bytes, or a UTF-8 view's base bytes at its offset. Null for the
/// Empty constant and for a rope. gc-leaf. Treat the address as stale after the next GC point.
void* eco_string_data(HPtr s);

/// Asserts that `s` is the Empty constant or a String whose units are `width` bytes wide, 1 for a UTF-8 form and 2 for
/// any other. gc-leaf.
void eco_string_check_width(HPtr s, int32_t width);

/// Returns `s`, or for a rope a flat copy of it: a UTF-8 form when every unit is ASCII and UTF-8 Strings are enabled,
/// else a UTF-16 one. May collect if `s` is a rope.
///
/// The calling thread's last four ropes and their copies are cached and kept alive, so that repeated calls for one rope
/// copy it once. The least recently used entry is replaced first. Older entries are also dropped while the copies
/// other than the newest hold more than 16 MiB.
HPtr eco_string_flat(HPtr s);

/// Returns the word of the flat copy that the cache of `eco_string_flat` holds for the rope word `rope`, or 0 when it
/// holds none. A hit counts as a use. gc-leaf.
uint64_t eco_string_flat_cached(uint64_t rope);

/// Returns 1 when the Strings `a` and `b` are equal, else 0. The Empty constant equals a String of length 0. gc-leaf.
int64_t eco_string_eq(HPtr a, HPtr b);

/// Returns a String of the `n` units of `s` from unit `start`, copied as `StringOps::sliceCopy` does, or the Empty
/// constant when `n <= 0` or `s` is Empty. The range must lie inside `s`. May collect.
HPtr eco_string_extract(HPtr s, int64_t start, int64_t n);

/// Returns the same range of `s` as `eco_string_extract` does, but sharing the storage of `s`, as
/// `StringOps::sliceShare` does. May collect.
HPtr eco_string_view(HPtr s, int64_t start, int64_t n);

/// Allocates a String of `n` units for the caller to write through `eco_string_data`, and returns it: a UTF-8 form when
/// `width` is 1 and UTF-8 Strings are enabled, else a UTF-16 one. The Empty constant when `n` is 0. May collect.
///
/// The units of a UTF-8 form are 0, and those of a UTF-16 one are not initialised. The String is not a builder, so
/// the caller must write all the units before its next GC point and before anything reads the String. `n` must be from
/// 0 to `UINT32_MAX` (asserted).
HPtr eco_string_builder_alloc(int64_t n, int32_t width);

/// Returns 1 when UTF-8 Strings are enabled in the allocator's configuration (`HeapConfig::utf8_strings_enabled`),
/// else 0. gc-leaf. The value can change only when the allocator is initialised or reset with another configuration.
uint8_t eco_utf8_strings_enabled();

/// The value `eco_utf8_strings_enabled` returns, as a byte that compiled code can load. `Allocator` writes it each time
/// it adopts a configuration.
extern uint8_t eco_g_utf8_strings_enabled;

/// The shared one-unit ASCII Strings, by code: the word of a UTF-8 leaf in `PermanentSpace`, or the Empty constant's
/// when that leaf could not be made. All entries are 0 until `eco_build_ascii_unit_strings` has run. The words stay
/// valid across heap resets and on every thread.
extern uint64_t eco_g_ascii_unit_strings[128];
/// Fills `eco_g_ascii_unit_strings`, on the first call in the process. Later calls do nothing.
///
/// The Strings are not made, and their entries hold the Empty constant, when `PermanentSpace` is full or disabled by
/// `ECO_CAF_PERMANENT` starting with `0`.
void eco_build_ascii_unit_strings();

/// Returns entry `unit & 127` of `eco_g_ascii_unit_strings`. gc-leaf.
HPtr eco_ascii_unit_string(uint64_t unit);

// The rope leaf stack, for walking a rope's leaves in place instead of flattening it: a per-thread stack of flat
// Strings whose entries are GC roots, so code may allocate during a walk. A walk takes a mark, pushes the rope's
// leaves, reads them, and pops back to the mark. Walks nest in stack order. None of these four functions allocates on
// the heap.

/// Returns the current depth of the calling thread's leaf stack, to pass to the calls that read and end this walk.
int64_t eco_string_leaves_mark(void);
/// Pushes the leaves of the String `s` in order, and returns how many were pushed. A flat String is its own one leaf.
/// Empty Strings are not pushed.
int64_t eco_string_leaves_push(HPtr s);
/// Returns leaf `i` of the walk that began at `mark`. A collection since the push has kept it current. The leaf must be
/// on the stack (asserted).
HPtr eco_string_leaf_at(int64_t mark, int64_t i);
/// Pops the leaf stack back to `mark`, which must not exceed the depth (asserted).
void eco_string_leaves_pop(int64_t mark);

// The String unit scratch, for a String built to a length not known in advance: a per-thread stack of UTF-16 units
// outside the heap. An accumulation brackets its pushes between `eco_string_scratch_mark` and
// `eco_string_scratch_finish` with the mark it returned; accumulations nest in stack order. The mark and the pushes
// are gc-leaf.

/// Returns the number of units on the calling thread's scratch, to pass to `eco_string_scratch_finish`. Empties the
/// scratch first if the heap has been reset since the last mark.
int64_t eco_string_scratch_mark(void);
/// Returns the address of the calling thread's String scratch record, {data at +0, len at +8, cap at +16}, for code
/// that pushes inline. gc-leaf. The address is the same for the thread's life.
void* eco_string_scratch_state(void);
/// Pushes the code point `cp`: one unit, or a surrogate pair above 0xFFFF.
void eco_string_scratch_push_cp(int64_t cp);
/// Pushes the one UTF-16 unit `unit` as it is (a lone surrogate stays one).
void eco_string_scratch_push_unit(int64_t unit);
/// Returns the String of the units pushed since `mark`, and pops them: a UTF-8 form when all are ASCII and UTF-8
/// Strings are enabled, else a UTF-16 String, or the Empty constant for none. `mark` must not exceed the number of
/// units (asserted). May collect.
HPtr eco_string_scratch_finish(int64_t mark);

/// Allocates a 2-tuple holding `a` and `b`, and returns it. May collect.
///
/// `unboxed_mask` is the slots' kind bitmap (slot 0 in bits 1..0, slot 1 in bits 3..2); a slot of kind 0
/// holds an HPointer, which is kept current across the allocation, and any other holds a raw word.
HPtr eco_alloc_tuple2(uint64_t a, uint64_t b, uint32_t unboxed_mask);

/// Allocates a 3-tuple holding `a`, `b` and `c`, and returns it. May collect.
///
/// `unboxed_mask` is the slots' kind bitmap, as for `eco_alloc_tuple2` with slot 2 in bits 5..4. Its low 8
/// bits are stored, so bits 7..6 must be 0.
HPtr eco_alloc_tuple3(uint64_t a, uint64_t b, uint64_t c, uint32_t unboxed_mask);

/// Allocates a Record of `field_count` fields whose inline kind bitmap is `unboxed_bitmap`, and returns it. May
/// collect.
///
/// The extension kind words that a record wider than `RECORD_HDR_SLOTS` needs are zeroed, so those fields read as boxed
/// until a kind is stored there. The fields are not written; the `eco_store_record_field` functions write them. Above
/// `RECORD_MAX_FIELDS` it calls `ecoFatalWideObject`, which aborts.
HPtr eco_alloc_record(uint32_t field_count, uint64_t unboxed_bitmap);

/// Stores the HPointer `value` in field `index` of `record`, and does nothing if `record` is an embedded constant.
/// gc-leaf.
///
/// `index` is not checked against the record's size. `record` must still be under construction: a store into an object
/// that a collection has already kept can go unseen by the collector (`HeapHelpers.hpp`). `ECO_HEAP_VALIDATE` builds
/// first check `value` as `alloc::validateNurseryHPtrBits` describes.
void eco_store_record_field(HPtr record, uint32_t index, HPtr value);

/// Stores the Int `value` in field `index` of `record`, as `eco_store_record_field` stores an HPointer,
/// without the check. The field's kind is not changed.
void eco_store_record_field_i64(HPtr record, uint32_t index, int64_t value);

/// Stores the Float `value` in field `index` of `record`, as `eco_store_record_field_i64` stores an Int.
void eco_store_record_field_f64(HPtr record, uint32_t index, double value);

//===----------------------------------------------------------------------===//
// Allocators that leave the fields to the caller
//===----------------------------------------------------------------------===//

/// Allocates a 2-tuple whose kind bitmap is `unboxed_mask` (its low 4 bits) and whose slots are 0, and
/// returns it. May collect. The caller fills the slots with the `eco_store_tuple_field` functions.
HPtr eco_alloc_tuple2_uninit(uint32_t unboxed_mask);

/// Allocates a 3-tuple whose kind bitmap is `unboxed_mask` (its low 6 bits) and whose slots are 0, and returns it. May
/// collect. The caller fills the slots with the `eco_store_tuple_field` functions.
HPtr eco_alloc_tuple3_uninit(uint32_t unboxed_mask);

/// Allocates a cons cell whose head kind is `head_kind` (its low 2 bits) and whose head and tail are 0,
/// and returns it. May collect. The caller fills it with the `eco_store_cons_*` functions; a tail of 0 is
/// not a list.
HPtr eco_alloc_cons_uninit(uint32_t head_kind);

//===----------------------------------------------------------------------===//
// Inline nursery allocation
//===----------------------------------------------------------------------===//

/// Returns the address of the calling thread's nursery bump state, the pair {ptr at +0, end at +8} that compiled code
/// bumps to allocate inline. gc-leaf.
///
/// The address stays the same while the thread's heap lives; only its contents change. The thread must have a heap, and
/// nothing checks it.
void* eco_bump_state(void);

/// The address `eco_bump_state` returns, cached per thread so that compiled code can read it with a thread-local load
/// instead of a call. `Allocator` keeps it current as the thread's heap comes and goes.
extern thread_local void* eco_tl_bump_state;

/// Runs a minor collection, allocates `size` bytes of nursery storage, and returns its address as an HPointer. It is
/// for code whose inline bump has failed.
///
/// The storage is not initialised, not even its header: the caller must write the whole header word and every field
/// before its next safepoint. `size` must be a multiple of 8 and at most 4096, and below the large-object threshold
/// (asserted).
HPtr eco_alloc_inline_slow(uint64_t size);

/// Sets `eco_g_list_chunks`, so that lists built from then on may be chunk chains. Nothing here clears it.
void eco_enable_list_chunks(void);

/// Counts one direct call that stands in for a call through the evaluator `evaluator_fp`, in the dispatch census that
/// the environment variable `ECO_DISPATCH_STATS` turns on. Does nothing while the census is off. gc-leaf.
void eco_dispatch_stats_fast(void* evaluator_fp);
/// Counts one generic call with the reason code `reason`, taken modulo 16, in the dispatch census. Does nothing while
/// the census is off. gc-leaf.
void eco_gencall_stats(int32_t reason);

/// Counts one execution of the constructor-census id `id` (`GCStats.hpp`), taken modulo `kCtorCensusIds`: an allocation
/// when `which` is 0, and otherwise the construction of a value without allocating it. gc-leaf. The counts are not
/// atomic.
void eco_ctor_census_count(int32_t id, int32_t which);
/// Counts one allocation of the constructor-census id `id` as `eco_ctor_census_count` does, and stamps the id in the
/// `refcount` bits of `obj`'s header, keeping `kHashSlotFlag`. An embedded constant is counted and not stamped.
/// gc-leaf.
void eco_ctor_census_mark(HPtr obj, int32_t id);

/// Returns the raw word of the first element of the list node `list`, a cons cell or chunk view: an HPointer or an
/// unboxed value, which the caller must know from the element's type. Returns 0 for a node of another kind. `list` must
/// not be an embedded constant, so the list must not be empty. gc-leaf.
HPtr eco_list_head_hybrid(HPtr list);
/// Returns the tail of the list `list`, a cons cell or chunk view. `list` must not be empty.
///
/// For a chunk view with more than one element left in its run, the tail is a new view, whose allocation may collect.
HPtr eco_list_tail_hybrid(HPtr list);

/// Makes sure that `n` bytes are free in the calling thread's nursery bump range, without allocating them, so that
/// inline allocations totalling at most `n` bytes need no further check. Collects if the room is not there already.
///
/// The room lasts until it is allocated, a collection runs, or an allocation outside the nursery makes a collection
/// due. `n` must be a multiple of 8 and at most 4096 (asserted).
void eco_ensure_nursery_slow(uint64_t n);

/// Stores the HPointer `value` in slot `index` of the 2- or 3-tuple `tuple`, and does nothing if `tuple` is an embedded
/// constant. gc-leaf.
///
/// `index` is not checked. `tuple` must still be under construction, and `ECO_HEAP_VALIDATE` builds check `value`, as
/// for `eco_store_record_field`.
void eco_store_tuple_field(HPtr tuple, uint32_t index, HPtr value);

/// Stores the Int `value` in slot `index` of `tuple`, as `eco_store_tuple_field` stores an HPointer,
/// without the check.
void eco_store_tuple_field_i64(HPtr tuple, uint32_t index, int64_t value);

/// Stores the Float `value` in slot `index` of `tuple`, as `eco_store_tuple_field_i64` stores an Int.
void eco_store_tuple_field_f64(HPtr tuple, uint32_t index, double value);

/// Stores the HPointer `value` as the head of the cons cell `cons`, and does nothing if `cons` is an embedded constant.
/// gc-leaf.
///
/// `cons` must still be under construction, and `ECO_HEAP_VALIDATE` builds check `value`, as for
/// `eco_store_record_field`. Those builds also check it as `validateListSlotKind` describes.
void eco_store_cons_head(HPtr cons, HPtr value);

/// Stores the Int `value` as the head of `cons`, as `eco_store_cons_head` stores an HPointer, without the checks.
void eco_store_cons_head_i64(HPtr cons, int64_t value);

/// Stores the Float `value` as the head of `cons`, as `eco_store_cons_head_i64` stores an Int.
void eco_store_cons_head_f64(HPtr cons, double value);

/// Stores the list `value` as the tail of the cons cell `cons`, and does nothing if `cons` is an embedded constant.
/// gc-leaf.
///
/// `cons` must still be under construction, and `ECO_HEAP_VALIDATE` builds check `value`, as for
/// `eco_store_record_field`.
void eco_store_cons_tail(HPtr cons, HPtr value);

/// Allocates a String of `length` UTF-16 units, whose units are not written, and returns it. May collect. A `length` of
/// 0 returns the Empty constant and allocates nothing.
HPtr eco_alloc_string(uint32_t length);

/// Returns the String holding the `length` UTF-16 units at `chars`, interned by the address `chars`: the first call for
/// an address on a thread builds the String and later calls on that thread return it. Never collects.
///
/// The String is allocated in `PermanentSpace`, where it is never moved or freed. When `PermanentSpace` is full, or
/// disabled by `ECO_CAF_PERMANENT` starting with `0`, it is an old-generation object instead, kept alive by a root on
/// the cached word. The cache is per thread and is dropped when the heap is reset (`Allocator::heapGeneration`). The
/// units at `chars` must not change, since a later call with the same address gets the String built from the first
/// call's units. `length` should not be 0: the result would be a heap String and not the Empty constant.
HPtr eco_alloc_string_literal(const uint16_t* chars, uint32_t length);

/// Returns the String holding the `byteLen` ASCII bytes at `bytes`, interned by the address `bytes` as
/// `eco_alloc_string_literal` interns by `chars`, with the same rules.
///
/// Every byte must be below 0x80, and nothing checks it; the String is then `byteLen` UTF-16 units long. It is a UTF-8
/// leaf, or a UTF-16 leaf when the configuration turns UTF-8 Strings off (`HeapConfig::utf8_strings_enabled`).
HPtr eco_alloc_string_literal_utf8(const uint8_t* bytes, uint32_t byteLen);

/// Returns what `eco_alloc_string_literal(chars, length)` returns, and also stores it in `*slot` when the String is in
/// `PermanentSpace`. Never collects.
///
/// `*slot` is otherwise left as it is, because a collection can change the address of an old-generation String. The
/// store is a relaxed atomic store; a word stored by any thread names an object that never moves or dies, so it is
/// valid on every thread.
HPtr eco_string_literal_fill(const uint16_t* chars, uint32_t length,
                             uint64_t* slot);

/// Returns what `eco_alloc_string_literal_utf8(bytes, byteLen)` returns, storing it in `*slot` as
/// `eco_string_literal_fill` does. Never collects.
HPtr eco_string_literal_utf8_fill(const uint8_t* bytes, uint32_t byteLen,
                                  uint64_t* slot);

/// Allocates a closure as `eco_alloc_closure_k(func_ptr, num_captures, 0)` does, with a boxed result. May collect.
HPtr eco_alloc_closure(void* func_ptr, uint32_t num_captures);

/// Allocates a closure as `eco_alloc_closure_k` does, for `fn`, a plain evaluator function rather than an
/// `EvaluatorDesc`. May collect.
///
/// The descriptor is the one `ecoDescForKernelEvaluator(fn, num_captures, result_kind)` interns, so the closure's stage
/// arity is `num_captures`.
HPtr eco_alloc_closure_fn(void* fn, uint32_t num_captures, uint8_t result_kind);

/// Allocates a closure with room for `num_captures` values and none captured yet, and returns it. May collect.
///
/// `func_ptr` must point to the closure's `EvaluatorDesc`, and is kept as the closure's evaluator; it must outlive the
/// closure. `result_kind` is the `ParamKind` the evaluator returns (asserted at most 3), which tells the apply
/// functions how to call it. Every value kind is boxed and the extension kind words are zero; the caller captures
/// values with `alloc::closureCapture`. Above `CLOSURE_MAX_ARITY` captures it prints a message and aborts.
HPtr eco_alloc_closure_k(void* func_ptr, uint32_t num_captures,
                         uint8_t result_kind);

/// Returns the closure for `func_ptr` that has captured nothing, interned by `func_ptr` as `eco_alloc_string_literal`
/// interns a String by its address: in `PermanentSpace` when it has room, otherwise in the old generation. Never
/// collects.
///
/// `func_ptr` must point to an `EvaluatorDesc` that outlives the process's use of the closure. `packed` is stored as it
/// is as the closure's packed word (count, capacity, result kind and inline kinds), and must say no value is captured.
/// `arity` is the number of value slots, which must be at most `CLOSURE_HDR_SLOTS` (asserted), so there are no
/// extension kind words. A cache hit returns the first closure whatever `arity` and `packed` are now, so both must be
/// the same on every call for one `func_ptr`. The closure is shared, so it must never be written; `eco_pap_extend_l`
/// captures into a copy.
HPtr eco_intern_closure0(void* func_ptr, uint32_t arity, uint64_t packed);

// The box census, a diagnostic: it counts the boxed Ints, Floats and Chars reported to `eco_box_census_note`, by the
// stack that made each. The environment variable `ECO_BOX_CENSUS_OUT` turns it on and names the file that the counts
// are written to at exit. Nothing here is synchronised, so only one thread may count boxes while it is on.

/// Whether the box census is on.
extern bool eco_box_census_on;
/// Counts one box of the type `tag`: `Tag_Int`, `Tag_Float`, or for any other value a Char. Does nothing while the
/// census is off. gc-leaf.
void eco_box_census_note(uint32_t tag);
/// Stores the numbers of boxes counted so far in `out`: `out[0]` Int, `out[1]` Float, `out[2]` Char. All are 0 when the
/// census is off.
void eco_box_census_totals(uint64_t out[3]);
/// Writes the stack table to the file `path` now, replacing its contents: the header `int\tfloat\tchar\tstack`, then a
/// line per stack, most boxes first. Returns 0.
///
/// Returns -1 when the census is off, nothing has been counted, `path` is null or empty, or the file cannot be opened,
/// which also prints a message to stderr. On Windows no stacks are kept, and it always returns -1.
int eco_box_census_write(const char* path);
/// Turns the box census on in this process, without a write at exit.
void eco_box_census_start(void);

// Boxed primitives. In builds with `ECO_FORBID_PRIMITIVE_BOXES`, the default, `eco_alloc_int`, `eco_alloc_float` and
// `eco_alloc_char`, and the `_fast` and `_slow` forms of each, abort when they make one, unless
// `eco_primitive_boxes_permitted` is set (`BoxPolicy.hpp`).

/// Allocates a boxed Int holding `value`, and returns it. May collect.
HPtr eco_alloc_int(int64_t value);

/// Allocates a boxed Float holding `value`, and returns it. May collect.
HPtr eco_alloc_float(double value);

/// Allocates a boxed Char holding `value`, one code point, and returns it. May collect.
HPtr eco_alloc_char(uint32_t value);

/// Allocates `size` bytes for an object with tag `tag`, as `eco_alloc_with_roots` does with no roots, and returns it.
/// May collect. Only the header is written.
HPtr eco_allocate(uint64_t size, uint32_t tag);

/// Writes the kind bitmap `bitmap` into `obj`, and does nothing if `obj` is an embedded constant. gc-leaf.
///
/// For a Custom it is the 48-bit inline bitmap (asserted to fit); for a 2-tuple, 3-tuple or cons cell the header's
/// kinds, masked to 4, 6 or 2 bits; for any other kind except Record and Closure, such as an Array's uniform kind, the
/// header's low 2 bits. A Record or Closure keeps its kinds elsewhere, so for one it prints a message and aborts.
void eco_set_unboxed(HPtr obj, uint64_t bitmap);

//===----------------------------------------------------------------------===//
// Fast Allocation Functions (bump-pointer only, no GC, return 0 on failure)
//===----------------------------------------------------------------------===//

// Each `_fast` function allocates the same object as the plain function of the same name, by bumping the calling
// thread's nursery without regard to the large-object threshold, and returns it. It never collects, so it roots
// nothing. It returns 0 if the object does not fit below the nursery's limit, normally the point at which a collection
// is due, or is larger than the nursery ever takes (`NurserySpace::regionLargeCap`), which no collection changes.

/// Allocates as `eco_alloc_custom` does, or returns 0 when the nursery has no room.
HPtr eco_alloc_custom_fast(uint32_t ctor_id, uint32_t field_count);
/// Allocates as `eco_alloc_cons` does, or returns 0 when the nursery has no room. Sites are not counted, and the head
/// is not checked.
HPtr eco_alloc_cons_fast(uint64_t head, HPtr tail, uint32_t head_unboxed);
/// Allocates as `eco_alloc_tuple2` does, or returns 0 when the nursery has no room.
HPtr eco_alloc_tuple2_fast(uint64_t a, uint64_t b, uint32_t unboxed_mask);
/// Allocates as `eco_alloc_tuple3` does, keeping the low 6 bits of `unboxed_mask`, or returns 0 when the
/// nursery has no room.
HPtr eco_alloc_tuple3_fast(uint64_t a, uint64_t b, uint64_t c, uint32_t unboxed_mask);
/// Allocates as `eco_alloc_record` does, or returns 0 when the nursery has no room.
HPtr eco_alloc_record_fast(uint32_t field_count, uint64_t unboxed_bitmap);
/// Allocates a String of `length` unwritten UTF-16 units, or returns 0 when the nursery has no room. Unlike
/// `eco_alloc_string`, a `length` of 0 allocates a heap String.
HPtr eco_alloc_string_fast(uint32_t length);
/// Allocates as `eco_alloc_closure` does, with a boxed result kind, or returns 0 when the nursery has no room.
HPtr eco_alloc_closure_fast(void* func_ptr, uint32_t num_captures);
/// Allocates as `eco_alloc_int` does, or returns 0 when the nursery has no room.
HPtr eco_alloc_int_fast(int64_t value);
/// Allocates as `eco_alloc_float` does, or returns 0 when the nursery has no room.
HPtr eco_alloc_float_fast(double value);
/// Allocates as `eco_alloc_char` does, or returns 0 when the nursery has no room.
HPtr eco_alloc_char_fast(uint32_t value);

//===----------------------------------------------------------------------===//
// Slow Allocation Functions (may GC)
//===----------------------------------------------------------------------===//

// Each `_slow` function allocates the same object as the plain function of the same name through
// `Allocator::allocateSlow`, which runs a minor collection first when the object is for the nursery. It never returns
// 0: when the heap is exhausted it prints a message and aborts.

/// Allocates as `eco_alloc_custom` does. May collect.
HPtr eco_alloc_custom_slow(uint32_t ctor_id, uint32_t field_count);
/// Allocates as `eco_alloc_cons` does, keeping `head` (when boxed) and `tail` current across a collection. May collect.
/// Sites are not counted, and the head is not checked.
HPtr eco_alloc_cons_slow(uint64_t head, HPtr tail, uint32_t head_unboxed);
/// Allocates as `eco_alloc_tuple2` does, keeping the boxed slots' values current. May collect.
HPtr eco_alloc_tuple2_slow(uint64_t a, uint64_t b, uint32_t unboxed_mask);
/// Allocates as `eco_alloc_tuple3` does, keeping the low 6 bits of `unboxed_mask` and the boxed slots'
/// values current. May collect.
HPtr eco_alloc_tuple3_slow(uint64_t a, uint64_t b, uint64_t c, uint32_t unboxed_mask);
/// Allocates as `eco_alloc_record` does. May collect.
HPtr eco_alloc_record_slow(uint32_t field_count, uint64_t unboxed_bitmap);
/// Allocates a String of `length` unwritten UTF-16 units. May collect. Unlike `eco_alloc_string`, a
/// `length` of 0 allocates a heap String.
HPtr eco_alloc_string_slow(uint32_t length);
/// Allocates as `eco_alloc_closure` does. May collect.
HPtr eco_alloc_closure_slow(void* func_ptr, uint32_t num_captures);

/// Allocates the `numSiblings` closures of one group of mutually recursive definitions in one contiguous region, writes
/// their captures, including references from one sibling to another, and stores their HPointers in
/// `outClosures[0..numSiblings)` in sibling order. May collect.
///
/// Sibling i has the evaluator `evaluators[i]` (an `EvaluatorDesc`), capacity `arities[i]` (at most
/// `CLOSURE_MAX_ARITY`, else it aborts), `numCaptured[i]` values already captured, result kind `resultKinds[i]` (low 2
/// bits) and inline kinds `hdrKinds[i]`. Its extension kind words are `extKinds[extOffsets[i] .. extOffsets[i+1])`,
/// which must number `extWords(arities[i], CLOSURE_HDR_SLOTS)` (asserted). Its captures from outside the group,
/// `captures[captureOffsets[i] .. captureOffsets[i+1])`, fill its slots from 0. Each of the `numCrossEdges` triples in
/// `crossEdges` (producer, consumer, slot) then stores sibling `producer`'s HPointer in slot `slot` of sibling
/// `consumer`. Between them, the captures and the triples must fill every slot that `numCaptured` counts.
///
/// Any collection happens before anything is written, and `captures` is not rooted here: its HPointers must be ones the
/// caller keeps current, in place, across this call. Because all the siblings are allocated together, they are in the
/// same space, and the edges between them need no further work.
void eco_alloc_closure_group_l(
    uint64_t numSiblings,
    const void* const* evaluators,
    const uint32_t* arities,
    const uint32_t* numCaptured,
    const uint64_t* hdrKinds,
    const uint64_t* extKinds,
    const uint32_t* extOffsets,
    const uint8_t*  resultKinds,
    const uint32_t* captureOffsets,
    const uint64_t* captures,
    const uint64_t* crossEdges,
    uint64_t numCrossEdges,
    uint64_t* outClosures);
/// Allocates as `eco_alloc_int` does. May collect.
HPtr eco_alloc_int_slow(int64_t value);
/// Allocates as `eco_alloc_float` does. May collect.
HPtr eco_alloc_float_slow(double value);
/// Allocates as `eco_alloc_char` does. May collect.
HPtr eco_alloc_char_slow(uint32_t value);

//===----------------------------------------------------------------------===//
// Region Allocation (fast returns nullptr, slow may GC)
//===----------------------------------------------------------------------===//

/// Bumps `total` bytes from the calling thread's nursery and returns their address, or null when a `_fast` function
/// would return 0. Never collects, and writes nothing.
void* eco_gc_alloc_region_fast(size_t total);

/// Collects, then allocates `total` contiguous bytes, which the caller divides into objects, as
/// `Allocator::allocateRegionSlow` does. Never returns null. Writes nothing.
void* eco_gc_alloc_region_slow(size_t total);

//===----------------------------------------------------------------------===//
// Init-at-pointer Functions (for group allocation)
//===----------------------------------------------------------------------===//

// Each `_at` function writes, at `ptr`, the object the plain function of the same name would allocate, and returns its
// HPointer. It never allocates. `ptr` must be the start of enough reserved, unused heap storage for the object, such as
// part of a region from `eco_gc_alloc_region_*`. The checks that the plain functions make on field counts, lengths and
// a cons cell's head are left out.

/// Writes a cons cell at `ptr`, as `eco_alloc_cons` builds one.
HPtr eco_init_cons_at(void* ptr, uint64_t head, HPtr tail, uint32_t head_unboxed);
/// Writes a 2-tuple at `ptr`, as `eco_alloc_tuple2` builds one.
HPtr eco_init_tuple2_at(void* ptr, uint64_t a, uint64_t b, uint32_t unboxed_mask);
/// Writes a 3-tuple at `ptr`, as `eco_alloc_tuple3` builds one, keeping the low 6 bits of `unboxed_mask`.
HPtr eco_init_tuple3_at(void* ptr, uint64_t a, uint64_t b, uint64_t c, uint32_t unboxed_mask);
/// Writes a Record header at `ptr`, as `eco_alloc_record` builds one; `wideByteSize(Tag_Record,
/// field_count)` bytes must be reserved.
HPtr eco_init_record_at(void* ptr, uint32_t field_count, uint64_t unboxed_bitmap);
/// Writes a Custom header at `ptr`, as `eco_alloc_custom` builds one; `wideByteSize(Tag_Custom, field_count)` bytes
/// must be reserved.
HPtr eco_init_custom_at(void* ptr, uint32_t ctor_id, uint32_t field_count);
/// Writes the header of a String of `length` unwritten UTF-16 units at `ptr`; `flatStringByteSize(length, 2)` bytes
/// must be reserved. A `length` of 0 makes a heap String.
HPtr eco_init_string_at(void* ptr, uint32_t length);

//===----------------------------------------------------------------------===//
// Field Store Functions
//===----------------------------------------------------------------------===//

/// Stores the HPointer `value` in field `index` of `obj`, a Custom, 2-tuple, 3-tuple or cons cell (index 0 the head,
/// any other the tail), and does nothing if `obj` is an embedded constant. gc-leaf.
///
/// `index` is not checked, and the field's kind is not changed. `obj` must still be under construction, and
/// `ECO_HEAP_VALIDATE` builds check `value`, as for `eco_store_record_field`. For any other kind of object it prints a
/// message and stores nothing. A Closure must not be passed: its captures are written with `alloc::closureCapture`, and
/// this function only asserts against it, so in a build without assertions it writes the slot, which the collector
/// does not trace unless it is one already captured.
void eco_store_field(HPtr obj, uint32_t index, HPtr value);

/// Stores the Int `value` in field `index` of `obj`, as `eco_store_field` stores an HPointer, without the
/// check. For a cons cell only index 0, the head, is written.
void eco_store_field_i64(HPtr obj, uint32_t index, int64_t value);

/// Stores the Float `value` in field `index` of `obj`, as `eco_store_field_i64` stores an Int, except that a cons cell
/// is not handled: it prints a message and stores nothing.
void eco_store_field_f64(HPtr obj, uint32_t index, double value);

//===----------------------------------------------------------------------===//
// Closure Operations
//===----------------------------------------------------------------------===//

// A closure holds an evaluator, a capacity (`max_values`, the stage arity) and the values captured so far (`n_values`);
// `remaining` is the difference. Applying `num_args` arguments to it has three cases: fewer than `remaining` makes a
// new closure with the arguments captured (partial application, a PAP), exactly `remaining` calls the evaluator with
// the captured values followed by the arguments, and more than `remaining` calls it with the first `remaining` and
// applies the rest to the result, which must be a closure.
//
// The evaluator's result kind is read from the closure (`Closure::result_kind`), never from a layout. An argument's
// kind as the caller holds it comes from an `EvalParamLayout`; where it differs from the kind the closure's slot
// expects, the argument is boxed or unboxed to match, and boxing allocates. Two different primitive kinds are not
// converted, and nothing reports them. Where an argument or a result has to be boxed, the rule for boxed primitives
// above applies: by default the box aborts the program.
//
// Every function here may collect, by calling the evaluator or by allocating. The caller's argument array may hold
// stale HPointers afterwards, so it must not be read again.

/// Applies the `num_args` HPointer arguments in `args` to `closure`, as described above, and returns the result, boxed
/// if the evaluator returns a primitive.
///
/// `num_args` of 0 returns `closure`. An embedded-constant `closure` gives 0. `num_args` must be at most
/// `CLOSURE_MAX_ARITY` (asserted).
HPtr eco_apply_closure(HPtr closure, uint64_t* args, uint32_t num_args);

/// Applies the `num_args` arguments in `typed_args` to `closure`, as `eco_apply_closure_eval` does, and
/// returns the result, boxed if the evaluator returns a primitive.
HPtr eco_apply_closure_typed(HPtr closure, int64_t* typed_args,
                             uint32_t num_args,
                             const Elm::EvalParamLayout* args_layout);

/// Applies the `num_args` arguments in `typed_args` to `closure`, as described above, and writes the result, converted
/// to `desired_kind`, to `result_slot`.
///
/// `args_layout->kinds[i]` is the kind of `typed_args[i]`; a null `args_layout` means every argument is boxed. Its
/// `result_kind` is not read. `result_slot` must point to an `HPtr`, `int64_t`, `double` or `uint32_t` for a
/// `desired_kind` of 0 to 3. An embedded-constant `closure` writes 0 of the wanted kind.
///
/// A primitive result wanted boxed is boxed. A boxed result wanted as a primitive prints a message and aborts, in every
/// build, after the evaluator has run. Any other mismatch is an assertion failure, and undefined behaviour without
/// assertions. Applying no arguments, or too few, gives a closure, so `desired_kind` must then be 0 (asserted).
///
/// With a null `args_layout` and more arguments than `remaining`, the arguments beyond the first `remaining` are not
/// rooted while the first call runs, so the caller must root them itself.
///
/// `ECO_HEAP_VALIDATE` builds abort if it is called while the thread is inside a host callback
/// (`ThreadLocalHeap::hostBoundary`), where a collection would not find this call's roots.
void eco_apply_closure_eval(HPtr closure, int64_t* typed_args,
                            uint32_t num_args,
                            const Elm::EvalParamLayout* args_layout,
                            void* result_slot,
                            uint8_t desired_kind);

/// Returns a new closure holding `closure`'s captured values followed by the `num_newargs` arguments in `args`, each
/// converted from the kind `caller_layout` gives it (all boxed when it is null) to the kind the closure's slot expects.
/// May collect.
///
/// The new closure has `closure`'s evaluator, result kind, capacity and kinds, including its extension kind words;
/// `closure` is not changed. More values than the capacity print a message and abort. An embedded-constant `closure`
/// gives 0.
HPtr eco_pap_extend_l(HPtr closure, uint64_t* args, uint32_t num_newargs,
                      const Elm::EvalParamLayout* caller_layout);

/// Calls `closure`'s evaluator with its captured values followed by the `num_newargs` arguments in
/// `new_args`, and returns the result, boxed if the evaluator returns a primitive.
///
/// The arguments must exactly fill the closure (asserted). `layout` gives their kinds as for
/// `eco_apply_closure_eval`, and may be null for all boxed. An embedded-constant `closure` gives 0.
HPtr eco_closure_call_saturated(HPtr closure, uint64_t* new_args, uint32_t num_newargs, const Elm::EvalParamLayout* layout);

/// Calls `closure` as `eco_closure_call_saturated` does, and writes the result, converted to `desired_kind`, to
/// `result_slot` as `eco_apply_closure_eval` does. A primitive result wanted as that primitive is not boxed. An
/// embedded-constant `closure` writes 0 of the wanted kind.
void eco_closure_call_saturated_eval(
    HPtr closure, uint64_t* new_args, uint32_t num_newargs,
    const Elm::EvalParamLayout* layout, void* result_slot,
    uint8_t desired_kind);

//===----------------------------------------------------------------------===//
// Runtime Utilities
//===----------------------------------------------------------------------===//

/// Prints `Elm runtime error: `, the String `message` and a newline to stderr, then ends the process with status 1
/// through `eco_terminate_process`.
///
/// Units of the message outside ASCII print as `?`. An empty message, or one that is not a String, prints nothing
/// between the prefix and the newline.
[[noreturn]] void eco_crash(HPtr message);

/// Ends the process with status `code`, after flushing `std::cout`, `std::cerr` and every C stdio stream.
///
/// It first records `code` with `eco_set_exit_code`, so `eco_get_exit_code` gives the status during the exit, and calls
/// `eco_run_before_exit_hook`. On POSIX it then calls `std::exit(code)`, so `atexit` handlers still run. On Windows it
/// calls `TerminateProcess` instead, and `atexit` handlers do not run: `exit` would kill the process's other threads,
/// possibly while one holds a lock that DLL detach or a static destructor then needs, and the process could hang.
[[noreturn]] void eco_terminate_process(int code);

/// Sets the function that `eco_run_before_exit_hook` calls, in place of any set before; null clears it. There is one
/// for the process. It is for work that must be done before the process exits: before the flushes, `atexit` handlers
/// and static destructors.
void eco_set_before_exit_hook(void (*hook)(void));

/// Calls the function `eco_set_before_exit_hook` set, on the calling thread, once per process.
///
/// The first call uses up the one run even if no function is set. A call from another thread while the function runs
/// waits until it has finished. Later calls, and a nested call from the function itself, do nothing.
void eco_run_before_exit_hook(void);

// The print functions below write to the calling thread's print destination (`eco_set_output_stream`). They never
// allocate on the heap or collect.
//
// Two printers render a value, both in the style of Elm's `Debug.toString`. The untyped printer works from the heap
// representation alone: Ints, Floats, Chars and Strings in Elm syntax, a list as `[a,b]`, a tuple as `(a,b)`, a Custom
// as `Ctor<n>` and its fields, a Record as `{ f0 = 1, f1 = 2 }`, an array object as `Array.fromList [a,b]`, a closure
// as `<function>`, Bytes as `<n bytes>`, and an embedded constant as `True`, `False`, `<empty>` or `<ctor n>`. A Custom
// with constructor tag 1 and two fields, the second boxed, is taken for a list cell. The typed printer also reads the
// value's type from the registered type graph, and so names constructors and record fields. Both print `...` in place
// of a boxed value nested more than 1000 levels deep, except that the typed printer leaves out, with no mark, the nodes
// of a Dict, Set or Array tree that lie deeper. Neither limits the length of a list.

/// Prints `[eco.dbg] `, then each of the `num_args` boxed values in `args` with the untyped printer,
/// separated by spaces, then a newline.
void eco_dbg_print(uint64_t* args, uint32_t num_args);

/// Prints `[eco.dbg] `, the Int `value` and a newline.
void eco_dbg_print_int(int64_t value);

/// Prints `[eco.dbg] `, the Float `value` as Elm prints it (`Infinity`, `NaN`, `0` for -0.0) and a newline.
void eco_dbg_print_float(double value);

/// Prints `[eco.dbg] `, the Char `value` (one code point) in Elm syntax and a newline.
void eco_dbg_print_char(int32_t value);

/// Prints the `num_args` values in `values` with the typed printer, each with the type its word in `type_ids` gives. A
/// type word holds a type id of the registered type graph in bits 29:0 and the value's slot kind in bits 31:30: 0 for a
/// boxed word, 1 to 3 for a raw Int, Float or Char.
///
/// When there are two values and the first is a boxed one of type String, it prints `label: value` on one line, as
/// `Debug.log` does; otherwise it prints each value on its own line. For a type of kind `EcoTypeKind::Custom` other
/// than elm/core's Dict, Set and Array and eco/system's `Hashed`, a heap Custom whose constructor or field count the
/// type does not list prints as `<internals>`. A boxed value needs a registered type graph that holds its type id
/// (asserted); a build without assertions falls back to the untyped printer. A raw value without one prints as the
/// primitive its kind names.
void eco_dbg_print_typed(uint64_t* values, uint32_t* type_ids, uint32_t num_args);

/// Makes `graph`, an `Elm::EcoTypeGraph`, the type graph that the typed printers use, on every thread, in place of any
/// registered before. Null leaves none registered.
///
/// The graph is not copied, and must stay valid and unchanged for as long as any thread may read it. The pointer is
/// published with a release store, so a thread that sees it also sees the graph. If the environment variable
/// `ECO_DUMP_TYPE_GRAPH` asks for it, the graph is also dumped (`TypeGraph.hpp`).
void eco_register_type_graph(const void* graph);

/// Builds a type graph from the `n` type descriptors (`EcoTypeDesc`) at `roots` and those they reach, writes each
/// descriptor's runtime id, and registers the graph as `eco_register_type_graph` does.
///
/// `TypeDesc.hpp` gives the rules for the descriptors, and a descriptor that breaks them can end the program. A second
/// call with the same array, holding the same registered descriptors, registers the graph of the first call again.
void eco_register_type_descs(const void* const* roots, uint32_t n);

/// Writes the C string `text` to the calling thread's print destination.
void eco_output_text(const char* text);

/// Prints `value` with the untyped printer.
void eco_print_value(HPtr value);

/// Prints `value` with the untyped printer, except that when `value` itself is a Custom with constructor tag 0 and one
/// field, it prints that field alone, by the same rule. Such a Custom inside a list, tuple or other value is not
/// unwrapped.
///
/// When the unwrapped field is boxed and its word is below 0x10000, it prints as a number. That takes in the embedded
/// constants with index 0, such as True.
void eco_print_elm_value(HPtr value);

/// Returns a new String holding what `eco_print_value(value)` would print. May collect.
HPtr eco_value_to_string(HPtr value);

/// Returns a new String holding what the typed printer prints for `value` of type `type_id`, or what the untyped
/// printer prints when `type_id` is negative or out of range or no type graph is registered. May collect.
HPtr eco_value_to_string_typed(HPtr value, int64_t type_id);

/// Returns a new String as `eco_value_to_string_typed` does, for a value in a slot: `bits`, of slot kind `kind` (0
/// boxed, 1 Int, 2 Float, 3 Char). A raw value is printed without being boxed, and where there is no type it prints as
/// the primitive its kind names. May collect.
HPtr eco_value_to_string_typed_slot(uint64_t bits, uint8_t kind, int64_t type_id);

//===----------------------------------------------------------------------===//
// GC Interface
//===----------------------------------------------------------------------===//

/// Does nothing.
void eco_safepoint();

/// Runs the collection the calling thread's heap wants at a safepoint, if it wants one
/// (`Allocator::shouldCollectAtSafepoint`).
void __eco_safepoint_poll();

/// Runs a minor collection on the calling thread's heap.
void eco_minor_gc();

/// Runs a major collection on the calling thread's heap.
void eco_major_gc();

/// Registers `root_ptr`, the address of a word holding a raw heap address, as a root of the calling
/// thread's heap until `eco_gc_remove_root`, as `RootSet::addJitRoot` describes.
///
/// The word must stay valid while registered. A word holding an embedded constant is skipped.
void eco_gc_add_root(uint64_t* root_ptr);

/// Unregisters `root_ptr` from the calling thread's heap. An address that is not registered is ignored.
void eco_gc_remove_root(uint64_t* root_ptr);

/// Returns the number of words registered with `eco_gc_add_root` on the calling thread's heap.
uint64_t eco_gc_jit_root_count();

/// Registers `value_ptr`, the address of a word holding an Elm value as an HPointer, as a root of the calling thread's
/// heap until `eco_gc_remove_value_root`, as `RootSet::addRoot` describes.
///
/// The word must stay valid while registered. A collection keeps the object it refers to alive and updates the word
/// when the object moves; an embedded constant is left alone. Registering an address twice registers it once.
void eco_gc_add_value_root(uint64_t* value_ptr);

/// Unregisters `value_ptr` from the calling thread's heap. An address that is not registered is ignored.
void eco_gc_remove_value_root(uint64_t* value_ptr);

// The stack root ranges of the calling thread's root set: runs of up to 64 words, such as an argument array on the
// stack, whose HPointer words a collection keeps alive and updates in place. A caller takes a restore point, pushes its
// ranges, and restores the point when it no longer needs them.

/// Returns a restore point for the calling thread's root ranges. It is meaningful only to
/// `eco_gc_restore_stack_range_point` on the same thread.
size_t   eco_gc_stack_range_point();
/// Pushes the `count` words at `base` as a root range in which bit i of `hpointer_mask` marks word i as an
/// HPointer. A null `base` or a `count` of 0 pushes nothing; a `count` above 64 is an assertion failure.
/// The words must stay valid until the range is popped.
void     eco_gc_push_stack_range(uint64_t* base, size_t count, uint64_t hpointer_mask);
/// Pops the root ranges that the calling thread has pushed since it took `point`.
void     eco_gc_restore_stack_range_point(size_t point);

//===----------------------------------------------------------------------===//
// Tag Extraction
//===----------------------------------------------------------------------===//

/// Returns the header tag of the heap object `obj`, or 0 if `obj` is an embedded constant. gc-leaf.
///
/// 0 is also a real tag, so the result alone cannot tell the two apart.
uint32_t eco_get_header_tag(HPtr obj);

/// Returns the constructor tag of the Custom `obj`, or 0 if `obj` is an embedded constant. gc-leaf. The
/// object's kind is not checked.
uint32_t eco_get_custom_ctor(HPtr obj);

/// Returns the constructor tag a `case` dispatches on for `val`. gc-leaf.
///
/// For a constructor without fields that has a null-cons constant, it is the index the word carries; for the Empty
/// constant (Nil, Nothing, Unit, the empty record or String) `CONSTANT_TAG`; for a Bool constant 0 for False and 1 for
/// True. For a heap object it is 1 for a cons cell or chunk view (the list's Cons), the `ctor` field for a Custom, and
/// 0 for anything else.
///
/// `val` must not be 0 (asserted), nor a heap word that carries a constructor index or a view bit in its upper bits
/// (`WORD_KEEP_MASK`), on which `ECO_HEAP_VALIDATE` builds abort.
uint32_t eco_get_tag(HPtr val);

//===----------------------------------------------------------------------===//
// List Element Access
//===----------------------------------------------------------------------===//

/// Returns the first element of the list node `cons`, a cons cell or chunk view, as an Int. gc-leaf.
///
/// The slot is read raw whatever kind it records, because a list of Ints must hold them raw; `ECO_HEAP_VALIDATE` builds
/// abort if the kind is 0. A node of any other kind gives 0. `cons` must not be an embedded constant, so the list must
/// not be empty.
int64_t eco_cons_head_i64(HPtr cons);

/// Returns the first element of the list node `cons` as a Float, as `eco_cons_head_i64` returns an Int.
double eco_cons_head_f64(HPtr cons);

/// Returns the first element of the list node `cons` as a Char word, as `eco_cons_head_i64` returns an
/// Int.
uint32_t eco_cons_head_char(HPtr cons);

//===----------------------------------------------------------------------===//
// Tuple field access (gc-leaf, non-allocating).
//===----------------------------------------------------------------------===//

// Each function returns slot N of `tup`, a 2-tuple or 3-tuple as its name says, read as the type its name gives (Int,
// Float or Char word). The slot is read as that type whatever kind the tuple records for it, so it must hold that
// primitive raw. `tup` must be a heap object of the named kind, which is not checked.

/// Returns slot 0 of the 2-tuple `tup` as an Int.
int64_t eco_tuple2_get0_i64(HPtr tup);
/// Returns slot 1 of the 2-tuple `tup` as an Int.
int64_t eco_tuple2_get1_i64(HPtr tup);
/// Returns slot 0 of the 2-tuple `tup` as a Float.
double  eco_tuple2_get0_f64(HPtr tup);
/// Returns slot 1 of the 2-tuple `tup` as a Float.
double  eco_tuple2_get1_f64(HPtr tup);
/// Returns slot 0 of the 2-tuple `tup` as a Char word.
uint32_t eco_tuple2_get0_char(HPtr tup);
/// Returns slot 1 of the 2-tuple `tup` as a Char word.
uint32_t eco_tuple2_get1_char(HPtr tup);

/// Returns slot 0 of the 3-tuple `tup` as an Int.
int64_t eco_tuple3_get0_i64(HPtr tup);
/// Returns slot 1 of the 3-tuple `tup` as an Int.
int64_t eco_tuple3_get1_i64(HPtr tup);
/// Returns slot 2 of the 3-tuple `tup` as an Int.
int64_t eco_tuple3_get2_i64(HPtr tup);
/// Returns slot 0 of the 3-tuple `tup` as a Float.
double  eco_tuple3_get0_f64(HPtr tup);
/// Returns slot 1 of the 3-tuple `tup` as a Float.
double  eco_tuple3_get1_f64(HPtr tup);
/// Returns slot 2 of the 3-tuple `tup` as a Float.
double  eco_tuple3_get2_f64(HPtr tup);
/// Returns slot 0 of the 3-tuple `tup` as a Char word.
uint32_t eco_tuple3_get0_char(HPtr tup);
/// Returns slot 1 of the 3-tuple `tup` as a Char word.
uint32_t eco_tuple3_get1_char(HPtr tup);
/// Returns slot 2 of the 3-tuple `tup` as a Char word.
uint32_t eco_tuple3_get2_char(HPtr tup);

//===----------------------------------------------------------------------===//
// Record / Custom field access (gc-leaf, non-allocating).
//===----------------------------------------------------------------------===//

// As the tuple getters: field `field_index` of a Record or Custom, read as the named type whatever its recorded kind.
// `field_index` is not checked. For a Custom, `ECO_HEAP_VALIDATE` builds abort on a word that carries a constructor
// index or a view bit, as for `eco_get_tag`.

/// Returns field `field_index` of the Record `rec` as an Int.
int64_t eco_record_get_i64(HPtr rec, uint32_t field_index);
/// Returns field `field_index` of the Record `rec` as a Float.
double  eco_record_get_f64(HPtr rec, uint32_t field_index);
/// Returns field `field_index` of the Record `rec` as a Char word.
uint32_t eco_record_get_char(HPtr rec, uint32_t field_index);

/// Returns field `field_index` of the Custom `val` as an Int.
int64_t eco_custom_get_i64(HPtr val, uint32_t field_index);
/// Returns field `field_index` of the Custom `val` as a Float.
double  eco_custom_get_f64(HPtr val, uint32_t field_index);
/// Returns field `field_index` of the Custom `val` as a Char word.
uint32_t eco_custom_get_char(HPtr val, uint32_t field_index);

//===----------------------------------------------------------------------===//
// Array element access (gc-leaf, non-allocating).
// The index is an `int64_t`, as an Elm Int is.
//===----------------------------------------------------------------------===//

// As the tuple getters: element `index` of an Array, read as the named type. `index` is not checked.

/// Returns element `index` of the Array `arr` as an Int.
int64_t eco_array_get_i64(HPtr arr, int64_t index);
/// Returns element `index` of the Array `arr` as a Float.
double  eco_array_get_f64(HPtr arr, int64_t index);
/// Returns element `index` of the Array `arr` as a Char word.
uint32_t eco_array_get_char(HPtr arr, int64_t index);

//===----------------------------------------------------------------------===//
// Arithmetic Helpers
//===----------------------------------------------------------------------===//

/// Returns `base` raised to the power `exp`, wrapped to 64 bits as Int multiplication is. gc-leaf.
///
/// An `exp` of 0 gives 1 for every `base`. For a negative `exp`, a `base` of 1 gives 1, a `base` of -1 gives 1 or -1 as
/// `exp` is even or odd, and any other gives 0.
int64_t eco_int_pow(int64_t base, int64_t exp);

//===----------------------------------------------------------------------===//
// HPointer Conversion
//===----------------------------------------------------------------------===//

/// Returns the address of the heap object `hptr` refers to, following forward headers as `Allocator::resolve` does, or
/// null if `hptr` is an embedded constant. gc-leaf, and must stay so: generated code calls it with no statepoint.
/// Treat the address as stale after the next GC point.
///
/// `hptr` must not be 0. `ECO_HEAP_VALIDATE` builds assert that it is no constant, and abort on a word that carries a
/// constructor index or a view bit, as for `eco_get_tag`.
void* eco_resolve_hptr(HPtr hptr);

/// Returns the address `hptr` refers to after following any chain of forward headers, or `hptr`'s own address when its
/// header is not a forward header. gc-leaf.
///
/// `hptr` must refer to a heap object, not be an embedded constant or 0. `ECO_HEAP_VALIDATE` builds abort on a word
/// that carries a constructor index or a view bit, as for `eco_get_tag`; nothing else is checked.
void* eco_follow_forward(HPtr hptr);

/// Checks `bits`, an HPointer about to be stored in a heap field, as `alloc::validateNurseryHPtrBits`
/// describes: in `ECO_HEAP_VALIDATE` builds it aborts when `bits` points into a free part of the calling
/// thread's nursery, and in other builds it does nothing.
void eco_validate_nursery_hptr_bits(uint64_t bits);

/// Returns a new Array with the length, element kind and elements of `array_hptr`. May collect; the source
/// is kept current across that.
///
/// `array_hptr` must be a heap Array, not an embedded constant.
HPtr eco_clone_array(HPtr array_hptr);

/// Asserts that the Array `array_hptr` is empty or has the element kind `intended_kind` (0 boxed, 1 Int, 2 Float, 3
/// Char). `ECO_HEAP_VALIDATE` builds also abort if an array of kind 0 holds a boxed Int, Float or Char. An embedded
/// constant passes. gc-leaf, and never writes.
void eco_array_check_kind(HPtr array_hptr, uint32_t intended_kind);

/// Allocates an Array with room for `capacity` elements, length 0 and element kind `kind` (0 boxed, 1 Int, 2 Float, 3
/// Char; 0 whatever `kind` is when `capacity` is 0), and returns it. May collect.
///
/// The Array is a builder, so code may fill it across GC points and calls of Elm code. A collection updates only the
/// elements below the Array's length, so when `kind` is 0 the length must cover every element written before the next
/// GC point. The caller must root it, and must end the fill with `eco_array_builder_finish` before Elm code can reach
/// it. `capacity` must be from 0 to `UINT32_MAX` (asserted).
HPtr eco_array_builder_alloc(int64_t capacity, uint32_t kind);

/// Ends the fill of an Array from `eco_array_builder_alloc`: sets its length to `length`, at most its capacity
/// (asserted), and clears its builder bit. gc-leaf.
void eco_array_builder_finish(HPtr array_hptr, int64_t length);

/// Writes the slot word `word` into the slots [pos, pos + count) of the array builder `array_hptr`. gc-leaf.
///
/// If the Array is boxed and `count` is not 0, its length becomes `pos + count`, so that a collection traces the new
/// elements. The slots must lie within the capacity (asserted).
void eco_array_fill(HPtr array_hptr, int64_t pos, int64_t count, int64_t word);

} // extern "C"

namespace eco {
/// Copies the guest argv that `eco_set_guest_argv` set into `out` and returns true, or returns false, leaving `out`
/// untouched, when no override is set.
bool guestArgv(std::vector<std::string> &out);
}

namespace Elm {
/// Returns an `EvalParamLayout` of `n` parameters, all boxed, with result kind `K` (a `K` above 3 is taken
/// as 0).
///
/// `n` must be at most `CLOSURE_MAX_ARITY` (asserted). The layout is shared: for `n` up to 64 it is a static table
/// entry, and above that it is built once per `(n, K)` under a mutex and kept until static objects are destroyed at
/// exit.
const EvalParamLayout* getAllBoxedLayout(unsigned n, uint8_t K);
}

/// Pushes root ranges covering the `n` words at `base`, in which word i is an HPointer when `kindOf(i)` returns 0.
///
/// The words are pushed in ranges of at most 64, the limit of `eco_gc_push_stack_range`, and a range with no HPointer
/// is not pushed. The caller pops them by restoring a point it took with `eco_gc_stack_range_point`, and the words must
/// stay valid until then.
template <class KindOf>
inline void pushRootsByKinds(uint64_t* base, uint32_t n, KindOf kindOf) {
    for (uint32_t off = 0; off < n; off += 64) {
        uint32_t c = std::min<uint32_t>(64, n - off);
        uint64_t mask = 0;
        for (uint32_t i = 0; i < c; ++i) if (kindOf(off + i) == 0) mask |= uint64_t{1} << i;
        if (mask) eco_gc_push_stack_range(base + off, c, mask);
    }
}

#endif // ECO_RUNTIME_EXPORTS_H
