module Compiler.IR.Runtime.HeapLimits exposing (maxStageArity, maxCtorFields, maxRecordFields, maxNullaryCtorIndex, maxCtorIndex)

{-| The size limits of Eco's heap objects that an Elm program can exceed, so
that the compiler can reject such a program with an error instead of producing
code the runtime cannot represent.

Every closure, custom type value and record on the Eco heap records, for each of
its slots, whether the slot holds a pointer or an unboxed Int, Float or Char.
Those per-slot kinds live in a fixed number of header bits plus a bounded number
of extra "tail kind words" after the fields, and that bound fixes the most slots
an object can have. A constructor without fields is no heap object at all but a
constant word, which has room for only so large a declaration index. The runtime
defines the same four numbers in `runtime/src/allocator/Heap.hpp`
(`CLOSURE_MAX_ARITY`, `CUSTOM_MAX_FIELDS`, `RECORD_MAX_FIELDS`,
`NULL_CONS_MAX`); the two definitions must be kept equal by hand.

The module imports nothing, so any phase of the compiler can use it, and the
limit checks in canonicalization, the optimizer and the MLIR generator all read
their numbers from here.

@docs maxStageArity, maxCtorFields, maxRecordFields, maxNullaryCtorIndex, maxCtorIndex

-}


{-| The largest stage arity a closure may have: its parameters plus its captured
variables. The closure header's `max_values` field is 11 bits, and 2047 is
`CLOSURE_MAX_ARITY` in the runtime.
-}
maxStageArity : Int
maxStageArity =
    2047


{-| The most fields a custom type variant may have: 24 slots whose kinds live in
the Custom header bitmap plus at most 63 tail kind words of 32 slots each.
2040 is `CUSTOM_MAX_FIELDS` in the runtime.
-}
maxCtorFields : Int
maxCtorFields =
    2040


{-| The most fields a record may have: 32 header slots plus at most 63 tail
kind words. 2047 (not 2048) is `RECORD_MAX_FIELDS` in the runtime, so a
record alias's constructor function (arity = field count) also fits
`maxStageArity`.
-}
maxRecordFields : Int
maxRecordFields =
    2047


{-| The largest declaration index, counting from zero, a constructor without
fields may have. Such a value is not a heap object but a constant word holding
its index in a 10-bit field (HEAP\_044), so 1023 is the runtime's
`NULL_CONS_MAX`. A constructor with fields has no such limit.
-}
maxNullaryCtorIndex : Int
maxNullaryCtorIndex =
    1023


{-| The largest declaration index, counting from zero, any constructor may have.
A heap Custom's 16-bit constructor tag holds the index, and the tags from
0xFFF0 up are reserved for objects the runtime recognises without their type
(the Json kernel's Value forms, Dynamic, SeqDict, the Empty constant's tag, Dict
nodes and more; `CTOR_RESERVED_MIN` in the runtime's `Heap.hpp`).
-}
maxCtorIndex : Int
maxCtorIndex =
    0xFFEF
