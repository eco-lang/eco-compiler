//===- ValueHash.hpp - The hash of any Elm value --------------------------===//
//
// A hash table keyed by Elm values needs a number for any value, and the same number for any two values that `==`
// finds equal, even when they are stored in different ways: a String in one piece or as a rope, a list as cells or as
// chunks. This component defines that number, the value hash, for native code.
//
// The value hash is in [1, 2^32). 0 is kept free to mean "not computed". Values that are not equal may share a hash.
// The number depends on how the compiler represents the type, so it may differ between two builds of a program.
//
// `eco_hash_value` gives the value hash of any value, by a walk over its contents. The walk keeps a running 32-bit
// state (FNV-1a), into which it mixes each thing it meets, and at the end the state is scrambled (MurmurHash3's
// `fmix32`) into the result. It is limited, so that it looks at only part of a large structure: at most 16 levels of
// nesting are entered, and no structure is entered once 256 *items* have been used. Each list or array element, Dict
// or SeqDict entry, and field of a custom type or record uses one item. There are two exceptions. Up to 32 members of
// a JSON object are hashed, each with 8 items of its own, at every level of nested objects. And a `Hash.Hashed` met
// in the walk whose hash is not computed yet has its value hashed first, by a walk with limits of its own. Strings,
// Bytes and tensors are read whole, whatever the limits.
//
// Of the other `eco_hash_...` functions, some give the value hash of one type. The others continue a walk with one
// more value, so that compiled code can walk a tuple or record itself. Compiled code does the steps for Int, Float,
// Char and Bool inline, and the JVM runtime has the same walk in Java, except that it gives other numbers for some
// values, such as Bytes, so a change to the definition must be made in those places too. The JavaScript backend has a
// hash of its own, which gives other numbers.
//
// Some objects store their hash, in a hash slot, which `Heap.hpp` describes. The slot of a `Custom` or `Record` holds
// the value hash of the word it was filled through, with any constructor tag in that word. A String's holds its *raw
// state*, the CRC32C state of its UTF-16 units (`Crc32c.hpp`), because the raw state of a String built from parts can
// be computed from theirs. The value hash follows from the raw state and the length. In either slot 0 means "not
// computed".
//
// A `Hash.Hashed` is an Elm value paired with its hash. It is either a wrapper object that holds both (`ElmHashed`), or
// a *view*: the word of an object that has a hash slot, with one more bit set (`VIEW_BIT`).
//
// No function here allocates on the Elm heap, so none is a GC point and no object moves during a call. Some do fill
// empty hash slots, also in objects that have survived a collection or lie in permanent space. Slots are read and
// written with relaxed atomics. Writers that reach an object through words with the same constructor tag store the
// same number, so a store lost between them costs only a second computation.
//
// The hash census, which the environment variable `ECO_HASH_CENSUS=1` turns on, counts the Strings hashed, and those
// built with a hash slot in one of the ways `BuildSite` lists, and prints the counts to stderr at exit. Its counters
// are plain variables, so it needs all hashing and building of Strings to be on one thread.
//
//===----------------------------------------------------------------------===//

#pragma once

#include "Heap.hpp"

#include <cstdint>

namespace Elm {
/// Returns the String hash of the non-empty String `s`, in any form, from its units, without reading or writing its
/// hash slot. `s` must not be null.
///
/// This is the one word that a String adds to a walk: its raw state and length, scrambled, with 0 changed to 1. It is
/// not the String's value hash, which `eco_hash_string` gives.
uint32_t stringHashUncached(void* s);
/// Returns the raw state of the String `s` from its units, without reading or writing any slot. It is the number that
/// a filled slot of `s` must hold. `s` must not be null.
uint32_t stringRawUncached(void* s);
/// Returns the raw state of the non-empty String `s`: from its hash slot when that is filled, and otherwise computed
/// and stored in the slot, if `s` has one. `s` must not be null.
///
/// Most ropes are computed from their two children, whose slots, if they have them, are filled in the same way. A
/// rope whose recorded height is `kRopeHeightMax` is read from its units instead. A raw state that happens to be 0 is
/// returned, but the slot then still means "not computed".
uint32_t stringRaw(void* s);
/// Returns the stored hash of the `Hashed` view whose word is `viewBits`: the number in the hash slot of a `Custom`
/// or `Record`, or the value hash of a String. A constructor tag in the word of a String view is ignored.
///
/// The word must refer to a `Custom`, `Record` or String that has a hash slot. If the slot is empty it is filled
/// first, and so are the empty slots of views that the walk of the value meets within its limits.
uint32_t hashedViewHash(uint64_t viewBits);
/// Checks the hash slot of the heap object `obj`, which must not be null. Returns null if nothing is wrong, and
/// otherwise a description of the fault, a string literal.
///
/// A filled slot of a String must hold `stringRawUncached(obj)`, so checking one reads the whole String. Null is also
/// returned for an object that is not a String, a String without a slot, and a slot that is 0.
const char* checkStringHashSlot(void* obj);

/// The ways of building a String that the hash census tells apart. The census prints them in this order, and
/// `kBuildSiteCount` is their number. `kBuildPropagate` is a flat UTF-16 copy of a String in another form, which can
/// take over the raw state of its source.
enum BuildSite : int { kBuildAppend, kBuildConcat, kBuildJoin, kBuildRope, kBuildCons, kBuildPropagate, kBuildSiteCount };
/// Returns whether the hash census is on. The environment is read on the first call only.
bool hashCensusEnabled();
/// Counts in the hash census the newly built String `obj`, which must have a hash slot. `site` is a `BuildSite`,
/// `given` says whether the String was given its raw state when it was built, and `unitsHashed` is the number of units
/// read to do so.
///
/// It does not test `hashCensusEnabled`, so the caller must.
void hashCensusNoteBuilt(void* obj, int site, bool given, uint64_t unitsHashed);
} // namespace Elm

extern "C" {

/// Returns the value hash of `value`, which may be any boxed value. For a `Hash.Hashed`, view or wrapper, that is its
/// stored hash.
int64_t eco_hash_value(Elm::HPtr value);

/// Returns `Elm::hashedViewHash` of the `Hashed` view `value`. It is what compiled code calls when it cannot read the
/// hash inline: when the object viewed is a String, or its slot is still 0. It never collects.
int64_t eco_hashed_view_hash(Elm::HPtr value);

/// Returns the value hash of the String `value`, in any form, the Empty constant included. It is what
/// `eco_hash_value` returns, without the test for each other kind of value.
int64_t eco_hash_string(Elm::HPtr value);

/// Returns the state after the walk's step for the String `value`, which may be the Empty constant, starting from the
/// state `h`. A state is a 32-bit number held in an i64. The step uses no items and is made at any depth.
int64_t eco_hash_mix_string(int64_t h, Elm::HPtr value);

/// Continues a walk with `value`, any boxed value, at nesting depth `depth`, from the state `h` with `items` items
/// left. Depth 0 is the value a hash was asked for, and each level of nesting adds 1.
///
/// Returns the new state in bits 0-31 and the items left, as a signed number, in bits 32-63. The items left can be
/// negative: a field or array element takes its item after it has been walked, even if what is inside it took the
/// last one, and a JSON object takes one for each member at once.
int64_t eco_hash_walk(int64_t h, int64_t items, Elm::HPtr value, int64_t depth);

/// Returns the value hash of the Int `value`, as `eco_hash_value` gives it for a boxed Int.
int64_t eco_hash_i64(int64_t value);
/// Returns the value hash of the Float `value`, as `eco_hash_value` gives it for a boxed Float. -0 hashes as 0.
int64_t eco_hash_f64(double value);
/// Returns the value hash of the Char with code point `value`, as `eco_hash_value` gives it for a boxed Char.
int64_t eco_hash_char(int32_t value);

}
