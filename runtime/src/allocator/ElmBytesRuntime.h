// Byte fusion compiles a Bytes encoder or decoder to code that reads or writes the bytes directly, instead of building
// encoder or decoder values and running them. Some steps still depend on how a Bytes value or a String is laid out, or
// on the Elm heap, and this component gives the fused code functions with C linkage for those steps.
//
// They allocate a Bytes value and give its length and the address of its bytes, convert between Strings and UTF-8,
// write the parts of an encoder that could not be fused, make a Maybe and reverse a list. The forms that Bytes and
// Strings can take are defined in `Heap.hpp`.
//
// Fused code moves through the bytes with a raw pointer, and the rules here are about keeping that pointer good. Every
// Elm value is passed as an `HPtr`, the 64-bit word that refers to a heap object or is an embedded constant. A
// *GC point* is a call that may run a garbage collection, which may move or free heap objects. After one, a caller must
// not use the word of a heap object that it did not root, nor a raw pointer into an object that may have moved: it must
// ask for the pointer again. Each function's comment says whether it is a GC point.
//
// The functions are for the thread that runs Elm code, because most of them allocate on its heap or read objects in it.
// An `HPtr` argument that refers to a heap object must be current, which means that no GC point has run since the
// caller got it or read it back from a root.
//
// The LLVM back end declares most of these functions again, by name and type, so a change to the signature of one that
// it declares must be made there too. It may also replace a call of `elm_bytebuffer_len` or `elm_bytebuffer_data` with
// an inline read of the object, which must give the same answer.
//
// The header declares `u8` and `u32` at global scope and names `Elm::HPtr`, so it can be included only
// from C++, despite the `extern "C"` block.

#pragma once
#include <stdint.h>
#include "Heap.hpp"

#ifdef __cplusplus
extern "C" {
#endif

/// An unsigned 8-bit byte.
typedef uint8_t  u8;
/// An unsigned 32-bit integer, the width of every length and count in this interface.
typedef uint32_t u32;
using Elm::HPtr;

// ============================================================================
// ByteBuffer operations
// ============================================================================

/// Allocates a Bytes value of `byteCount` bytes and leaves them unwritten, or returns the empty Bytes, an embedded
/// constant, if `byteCount` is 0. A GC point unless `byteCount` is 0.
///
/// The caller must write every byte, through `elm_bytebuffer_data`, before the value is read or Elm code can reach it.
/// It must do so before the next GC point, unless it makes the value a builder with `elm_bytebuffer_builder_begin`
/// first. Taking the address again after a GC point is not enough for a value that is not a builder, because the
/// collector may already have copied it. The result is not rooted.
HPtr elm_alloc_bytebuffer(u32 byteCount);

/// Returns the length in bytes of the Bytes value `bb`, in any of its forms, or 0 for an embedded constant, such as
/// the empty Bytes. Not a GC point.
u32 elm_bytebuffer_len(HPtr bb);

/// Returns the address of the first byte of the Bytes value `bb`, in any of its forms, or null for an embedded
/// constant, such as the empty Bytes. Not a GC point.
///
/// For large Bytes, whose contents are stored apart from the object, or a slice of them, the pointer stays good while
/// the value is reachable. Otherwise it is stale after the next GC point. A caller that cannot tell which it has must
/// treat it as stale.
///
/// The bytes may be written only while the caller is filling a value that it got from `elm_alloc_bytebuffer`.
u8* elm_bytebuffer_data(HPtr bb);

/// A function that `elm_bytebuffer_with_data` calls, before it returns, with the bytes of a Bytes value.
///
/// `data` points to `length` bytes, or is null with a `length` of 0 if the value is an embedded constant. `ctx` is the
/// pointer that the caller passed. The function must not reach a GC point, because `data` may point into an object that
/// would move, and must not keep `data`. Nothing checks this.
typedef void (*elm_bytebuffer_callback)(const u8* data, u32 length, void* ctx);

/// Calls `fn` once with the bytes of the Bytes value `bb`, in any of its forms, and `ctx`. Does nothing if `fn` is
/// null.
///
/// `ctx` is only passed on, and may be null. Not a GC point, provided that `fn` keeps the rule of
/// `elm_bytebuffer_callback`.
void elm_bytebuffer_with_data(HPtr bb, elm_bytebuffer_callback fn, void* ctx);

/// Makes the Bytes object `bb` a builder, so that its bytes may still be written after a GC point, or does nothing if
/// `bb` is an embedded constant. Not a GC point.
///
/// A builder is an object still being filled: a collection may move it, but does not promote it to the old generation.
/// So the caller must root `bb` across a GC point, and take the address of the bytes again after it. The object must be
/// one that `Elm::alloc::mark_as_builder` accepts, which a value just returned by `elm_alloc_bytebuffer` is. The
/// caller must call `elm_bytebuffer_builder_end` before Elm code can reach the object.
void elm_bytebuffer_builder_begin(HPtr bb);

/// Makes the builder `bb` an ordinary object again, which a collection may promote, or does nothing if `bb` is an
/// embedded constant. All its bytes must have been written before the next GC point. Not a GC point.
void elm_bytebuffer_builder_end(HPtr bb);

// ============================================================================
// String operations
// ============================================================================

/// Returns the number of bytes that `elm_utf8_copy` writes for the String `elmString`, or 0 for an embedded constant,
/// such as the empty String. Not a GC point.
///
/// The count is kept in 32 bits, and a String whose encoding is longer than `UINT32_MAX` bytes is not detected.
u32 elm_utf8_width(HPtr elmString);

/// Writes the String `elmString` to `dst` as UTF-8, with no terminating nul, and returns the number of bytes written.
/// Not a GC point, so a `dst` inside a heap object stays good throughout.
///
/// `dst` must have room for `elm_utf8_width(elmString)` bytes. A surrogate pair is written as one 4-byte
/// sequence, and an unpaired surrogate as the 3-byte encoding of its own value, which is not valid UTF-8.
u32 elm_utf8_copy(HPtr elmString, u8* dst);

/// Returns the String decoded from the `len` bytes at `offset` in the Bytes value `buffer`, or the word 0, which is not
/// an Elm value, if those bytes are not valid UTF-8. A GC point, unless `len` is 0 or the bytes are not valid.
///
/// This is `Elm::decodeUtf8Bytes` (`BytesOps.hpp`), which says what counts as valid and which form the String takes.
/// The Bytes kernel decodes Strings with it too, so a fused decoder and that kernel accept the same bytes.
///
/// `buffer` must hold at least `offset + len` bytes, which is not checked. It is passed as a value and not as a
/// pointer to its bytes because the function may need to find the bytes again after it allocates. The caller's own
/// copy of `buffer` is not kept current, and the result is not rooted.
HPtr elm_utf8_decode(HPtr buffer, u32 offset, u32 len);

// ============================================================================
// Encoder-tree operations, for the parts of an encoder that were not fused
// ============================================================================

/// Returns the number of bytes that `elm_encoder_write_into` writes for `encoder`, which must be a
/// `Bytes.Encode.Encoder` value. Not a GC point.
///
/// The width of a sequence or a String is stored in its encoder, so the call does not walk the tree. If the width is
/// over `UINT32_MAX`, more than a Bytes value can hold, the process prints an error and aborts. Defined by the Bytes
/// kernel, not in this component.
u32 elm_encoder_size(HPtr encoder);

/// Writes the bytes of `encoder`, which must be a `Bytes.Encode.Encoder` value, to `dst` and returns how many were
/// written. Not a GC point, so a `dst` inside a heap object stays good throughout.
///
/// `dst` must have room for `elm_encoder_size(encoder)` bytes. Defined by the Bytes kernel, not in this component.
u32 elm_encoder_write_into(HPtr encoder, u8* dst);

// ============================================================================
// Maybe operations
// ============================================================================

/// Returns `Nothing` as kernels exchange it, which is the Empty constant. Not a GC point.
///
/// In a Maybe type that the compiler has made nullable, `Nothing` may be another word, which this does not return.
HPtr elm_maybe_nothing(void);

/// Returns `Just value` as kernels exchange it, a new object with `value` as its one field. A GC point.
///
/// `value` must be the word of an Elm value, not the bits of a raw Int, Float or Char, because the collector will
/// follow it. It is kept current while this allocates, but the caller's own copy is not, and the result is not rooted.
HPtr elm_maybe_just(HPtr value);

// ============================================================================
// List operations
// ============================================================================

/// Returns the elements of `list` in reverse order, or `list` itself if it has fewer than two. Raw Int, Float and Char
/// elements stay raw. A GC point, unless it returns `list` itself. The result is not rooted.
HPtr elm_list_reverse(HPtr list);

#ifdef __cplusplus
}
#endif

