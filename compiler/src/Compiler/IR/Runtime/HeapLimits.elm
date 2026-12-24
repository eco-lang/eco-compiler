module Compiler.IR.Runtime.HeapLimits exposing (maxStageArity, maxCtorFields, maxRecordFields, maxNullaryCtorIndex, maxCtorIndex)

{-| The size limits of Eco's heap objects that an Elm program can exceed, so
that the compiler can reject such a program with an error instead of producing
code the runtime cannot represent.

Every closure, custom type value and record on the Eco heap records, for each of
its slots, whether the slot holds a boxed value or an unboxed Int, Float or Char.
Those per-slot kinds live in a fixed number of header bits plus extra "tail kind
words" after the slots. The widths of the header fields that count the slots or
the tail kind words bound how many slots an object can have.

A custom type value stored as a heap object holds a 16-bit constructor tag, some
of whose values are reserved. The tag is usually the constructor's declaration
index, its position in its type counting from zero
(`Compiler.IR.Runtime.CtorTag.effective` has the exceptions). A constructor
without fields is no heap object but a constant word, which has only 10 bits for
the index.

The runtime defines the same limits in `runtime/src/allocator/Heap.hpp`:
`CLOSURE_MAX_ARITY`, `CUSTOM_MAX_FIELDS`, `RECORD_MAX_FIELDS` and
`NULL_CONS_MAX` equal the first four numbers here, and `CTOR_RESERVED_MIN` is one
more than `maxCtorIndex`. Nothing in the compiler checks that they agree, so a
change to one side must be made to the other by hand.

@docs maxStageArity, maxCtorFields, maxRecordFields, maxNullaryCtorIndex, maxCtorIndex

-}


{-| The largest stage arity a closure may have: its parameters plus its captured
variables. It is the most the closure's 11-bit `max_values` field can hold, and
`CLOSURE_MAX_ARITY` in the runtime.
-}
maxStageArity : Int
maxStageArity =
    2047


{-| The most fields a custom type variant may have: 24 slots whose kinds live in
the object's own bitmap plus at most 63 tail kind words of 32 slots each. It is
`CUSTOM_MAX_FIELDS` in the runtime.
-}
maxCtorFields : Int
maxCtorFields =
    2040


{-| The most fields a record may have. The object's own bitmap holds the kinds of
32 slots and at most 63 tail kind words hold 32 each, which would allow 2048. The
limit is one less so that a record alias's constructor function, which takes one
argument per field, also fits `maxStageArity`. It is `RECORD_MAX_FIELDS` in the
runtime.
-}
maxRecordFields : Int
maxRecordFields =
    2047


{-| The largest declaration index, counting from zero, a constructor without
fields may have. Such a value is not a heap object but a constant word with a
10-bit field for the index, and this is the most that field can hold. It is
`NULL_CONS_MAX` in the runtime. The index of a constructor with fields is limited
only by `maxCtorIndex`.
-}
maxNullaryCtorIndex : Int
maxNullaryCtorIndex =
    1023


{-| The largest declaration index, counting from zero, any constructor may have.
The index is usually the 16-bit constructor tag of a heap object, and the tags
above this one are reserved for values the runtime recognises without knowing
their type, such as the nodes of a `Dict`. The first reserved tag is
`CTOR_RESERVED_MIN` in the runtime.
-}
maxCtorIndex : Int
maxCtorIndex =
    0xFFEF
