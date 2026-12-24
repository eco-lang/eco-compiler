module Compiler.IR.Runtime.CtorTag exposing
    ( effective
    , checkNullConsCapacity, constantTag, embedsAsNullCons, isEmbeddedConstantCtor
    , seqDictModule
    )

{-| In native and JVM code, a constructor's tag must be worked out the same way
wherever a value is built and wherever one is matched, and must agree with
numbers fixed in the runtime, so the rules for it live here.

A constructor's runtime tag is the number that says which of its type's
constructors built a value, where the value's representation holds a tag at all.
For most constructors it is the zero-based position at which the constructor is
declared in its type, its declaration index. The exception is a reserved tag: a
value at the top of the 16-bit range the runtime keeps tags in, which the
runtime recognises and treats specially. `effective`, which computes the tag,
gives two: 0xFFFF, for `elm/core`'s `Dict.RBNode_elm_builtin`, so that the
runtime's `==` compares two dictionaries by their contents in key order rather
than by the shape of their trees; and 0xFFFB, for `eco/system`'s
`SeqDict.SeqDict_elm_builtin`, so that `==` compares two of those by their
entries in insertion order rather than by their hash trie and the holes that
removing entries leaves.

A nullary constructor, one with no fields, needs no heap object in native code.
It can be represented by a single word marked as a constant that holds the
constructor's declaration index in a 10-bit field, which is called a null-cons
constant. `embedsAsNullCons` says which nullary constructors have one.
Canonicalization rejects a program with a nullary constructor whose index does
not fit (`Compiler.IR.Runtime.HeapLimits.maxNullaryCtorIndex`), and
`checkNullConsCapacity` stops the compile for one that gets here anyway.

`Nothing`, `True` and `False` are not null-cons constants, and
`isEmbeddedConstantCtor` picks them out. `True` and `False` are the two Bool
constants. `Nothing` is usually the constant that other empty values, such as
`()` and `[]`, share, so its value cannot say which constructor it is, and the
runtime reports `constantTag` as the tag of that shared constant.
`isEmbeddedConstantCtor` and `embedsAsNullCons` go by the constructor's name and
the module that declares it, so a program's own constructor named `Nothing`,
`True` or `False` is an ordinary one.

The numbers here must equal the native runtime's: 0xFFFF its `CTOR_DICT_RBNODE`,
0xFFFB its `CTOR_SEQDICT`, 0xFFFD its `CONSTANT_TAG`, and 1023
(`HeapLimits.maxNullaryCtorIndex`) its `NULL_CONS_MAX`. Nothing in the compiler
checks that they agree.

@docs effective
@docs checkNullConsCapacity, constantTag, embedsAsNullCons, isEmbeddedConstantCtor
@docs seqDictModule

-}

import Compiler.Core.Index as Index
import Compiler.Core.Name exposing (Name)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.IR.Runtime.HeapLimits as HeapLimits
import System.Crash exposing (crash)



-- ============================================================================
-- ====== RESERVED CTOR TAGS ======
-- ============================================================================


{-| The reserved runtime tag of `elm/core`'s `Dict.RBNode_elm_builtin`, the
constructor of a node in a dictionary's tree. It must equal the runtime's
`CTOR_DICT_RBNODE`.

`RBEmpty_elm_builtin`, the empty dictionary, has no reserved tag. It is
nullary, so it is a null-cons constant carrying its declaration index like other
nullary constructors.

-}
dictRBNode : Int
dictRBNode =
    0xFFFF


{-| The reserved runtime tag of `eco/system`'s `SeqDict.SeqDict_elm_builtin`,
the one constructor of a `SeqDict`. It must equal the runtime's `CTOR_SEQDICT`.
-}
seqDict : Int
seqDict =
    0xFFFB


{-| The module that declares `SeqDict_elm_builtin`, a constructor with a
reserved tag: `seqDict` in native and JVM code, and another number, chosen in
`Compiler.GenerateJs.Expression`, in optimized JavaScript.
-}
seqDictModule : ModuleName.Canonical
seqDictModule =
    ModuleName.Canonical Pkg.ecoSystem "SeqDict"


{-| The runtime tag reported for the shared empty constant, which `Nothing`
usually is, along with `()`, `{}`, `[]` and `""`. Those values cannot be told
apart by the constant, so it reports this one tag for them all. It must equal the
runtime's `CONSTANT_TAG`.
-}
constantTag : Int
constantTag =
    0xFFFD


{-| Returns whether the constructor `name` declared in module `home` is
`elm/core`'s `Maybe.Nothing`, `Basics.True` or `Basics.False`, which are not
represented by null-cons constants. `Nothing` is usually the shared empty
constant, and `True` and `False` are the Bool constants. For a program's own
constructor with one of these names the result is `False`.
-}
isEmbeddedConstantCtor : ModuleName.Canonical -> Name -> Bool
isEmbeddedConstantCtor home name =
    case name of
        "Nothing" ->
            home == ModuleName.maybe

        "True" ->
            home == ModuleName.basics

        "False" ->
            home == ModuleName.basics

        _ ->
            False



-- ============================================================================
-- ====== NULL-CONS EMBEDDING ======
-- ============================================================================


{-| The largest declaration index a null-cons constant can hold. The index
occupies a 10-bit field of the word, so this is 2^10 - 1, the limit
canonicalization enforces.
-}
nullConsCapacity : Int
nullConsCapacity =
    HeapLimits.maxNullaryCtorIndex


{-| Returns whether the nullary constructor `name` declared in module `home` has
a null-cons constant, which it has unless `isEmbeddedConstantCtor` picks it
out. A type in the nullable representation (`Compiler.MonoOpt.NullableMaybe`)
can use another constant in its place.
-}
embedsAsNullCons : ModuleName.Canonical -> Name -> Bool
embedsAsNullCons home name =
    not (isEmbeddedConstantCtor home name)


{-| Returns `tag` unchanged when it fits in a null-cons constant, that is when
it is at most `nullConsCapacity`. A larger `tag` crashes the compiler, naming
the constructor `name` and its index: canonicalization has already rejected
such a constructor with a `TOO MANY CONSTRUCTORS` report, so this is a
backstop for a tag computed some other way.
-}
checkNullConsCapacity : Name -> Int -> Int
checkNullConsCapacity name tag =
    if tag > nullConsCapacity then
        crash
            ("nullary constructor '"
                ++ name
                ++ "' has declaration index "
                ++ String.fromInt tag
                ++ ", exceeding the 10-bit HPointer null_cons_idx capacity ("
                ++ String.fromInt nullConsCapacity
                ++ "); canonicalization should have rejected it (HEAP_044)"
            )

    else
        tag



-- ============================================================================
-- ====== TAG COMPUTATION ======
-- ============================================================================


{-| Returns the runtime tag of the constructor `name`, declared at position
`index` in a type of module `home`. This is the declaration index, except for
`Dict.RBNode_elm_builtin` in `elm/core`, which gets the reserved tag 0xFFFF, and
`SeqDict.SeqDict_elm_builtin` in `eco/system`, which gets 0xFFFB.

For `Nothing` the result is still its declaration index, although at run time a
`Nothing` reports `constantTag`.

-}
effective : ModuleName.Canonical -> Name -> Index.ZeroBased -> Int
effective home name index =
    if home == ModuleName.dict && name == "RBNode_elm_builtin" then
        dictRBNode

    else if name == "SeqDict_elm_builtin" && home == seqDictModule then
        seqDict

    else
        Index.toMachine index
