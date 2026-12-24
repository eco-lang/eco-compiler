module Compiler.IR.Mono.Abi exposing
    ( ecoValue, ecoInt, ecoFloat, ecoChar
    , monoTypeToAbi, isEcoValueType, slotKind
    )

{-| Passes before the MLIR back end need to know which values will be raw machine
numbers and which will be boxed, and this module tells them without an import of
the back end.

The _ABI type_ of a value is the MLIR type it normally has at a boundary between
pieces of code, that is, as a function parameter or result, a closure capture,
or an operand of a partial application. (A `$sret` or `$psplit` worker returns
or takes some values in pieces instead.) Int, Float, Char and a number type variable
(`MVar _ CNumber`, which is `i64`) are unboxed there, and everything else, Bool
included, is `!eco.value`. `monoTypeToAbi` is that mapping.

`slotKind` is the same division for the elements of a list, as a number.

`Compiler.GenerateMlir.Types` gives the back end the same ABI mapping, and
describes the rules for operands and heap objects. Its `slotKindOf` is not
`slotKind`: it gives 0 for a number type variable, where `slotKind` gives 1.

@docs ecoValue, ecoInt, ecoFloat, ecoChar
@docs monoTypeToAbi, isEcoValueType, slotKind

-}

import Compiler.IR.Mono as Mono
import Mlir.Mlir exposing (MlirType(..))



-- ECO DIALECT TYPES


{-| The type of a boxed value, `!eco.value`: a reference to a heap object or
an embedded constant.
-}
ecoValue : MlirType
ecoValue =
    NamedStruct "eco.value"


{-| The type of an unboxed Int, a 64-bit integer.
-}
ecoInt : MlirType
ecoInt =
    I64


{-| The type of an unboxed Float, a 64-bit float.
-}
ecoFloat : MlirType
ecoFloat =
    F64


{-| The type of an unboxed Char, a Unicode code point in a 32-bit integer.
-}
ecoChar : MlirType
ecoChar =
    I32



-- ABI TYPE


{-| Returns the ABI type of a value of the given type: its usual MLIR type as a
function parameter or result, a closure capture, or an operand of a partial
application.

Int is `i64`, Float `f64`, Char `i32`, and a number type variable `i64`.
Every other type, Bool included, is `!eco.value`.

-}
monoTypeToAbi : Mono.MonoType -> MlirType
monoTypeToAbi monoType =
    case monoType of
        Mono.MInt ->
            ecoInt

        Mono.MFloat ->
            ecoFloat

        Mono.MChar ->
            ecoChar

        Mono.MVar _ Mono.CNumber ->
            I64

        _ ->
            ecoValue


{-| Returns the 2-bit slot kind a value of the given type has in a list cell or a
list backing: 1 for Int and a number type variable, 2 for Float, 3 for Char,
and 0 (boxed) for everything else, as `monoTypeToAbi` unboxes them.
-}
slotKind : Mono.MonoType -> Int
slotKind monoType =
    case monoType of
        Mono.MInt ->
            1

        Mono.MFloat ->
            2

        Mono.MChar ->
            3

        Mono.MVar _ Mono.CNumber ->
            1

        _ ->
            0


{-| Returns whether the MLIR type is `!eco.value`.
-}
isEcoValueType : MlirType -> Bool
isEcoValueType ty =
    case ty of
        NamedStruct "eco.value" ->
            True

        _ ->
            False
