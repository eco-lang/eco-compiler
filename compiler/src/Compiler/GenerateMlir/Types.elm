module Compiler.GenerateMlir.Types exposing
    ( ecoValue, ecoInt, ecoFloat, ecoChar
    , monoTypeToAbi
    , mlirTypeToString
    , isFunctionType, countTotalArity, isEcoValueType
    , isUnboxable, mlirTypeToKind
    , RecordLayout, FieldInfo, TupleLayout, CtorLayout
    , computeRecordLayout, computeTupleLayout, computeCtorLayout
    , ctorSlotKinds, recordSlotKinds, slotKindOf
    , ctorSlotTypes, isAggCustomType, isAggValueType, tupleSlotTypes
    )

{-| The MLIR back end has to know whether an Elm value travels as a raw machine
value or as a reference, and this module gives it rules for that.

A value that travels as a machine value is _unboxed_: an Int is an `i64`, a
Float an `f64`, a Char an `i32`. A _boxed_ value is a `!eco.value`, a reference
to a heap object or an embedded constant. The decision depends on the context the
value is in, and the module rests on three rules, one per context.

The _ABI type_ of a value, given by `monoTypeToAbi`, is its usual type at a
boundary between pieces of code: function parameters and results, closure captures,
and the operands of partial applications. As ABI types Int, Float and Char are
unboxed, and other types, Bool included, are `!eco.value`. No number type
variable (`MVar _ CNumber`) should reach this module, because
`Compiler.Monomorphize.Prune` closes them to Int. The functions here do not agree
on one: `monoTypeToAbi` gives `i64`, and the heap functions a boxed slot.

The _operand type_ of a value is its type as an SSA value inside a function.
It is usually the ABI type. A Bool, though, can be an `i1`, so that it can
drive a branch directly: a Bool literal is an `i1` constant. A Bool read from a
boundary or from the heap is a `!eco.value` and has to be unboxed before it can
be used as an `i1`. A tuple or constructor can be a value aggregate, described below.

Inside a heap object (a record, tuple or constructor) only Int, Float and Char
fields are stored unboxed.

Much of the module is the heap rule worked out for each kind of object. A
_layout_ says where each field of a record, tuple or constructor goes and
whether it is unboxed. Every Int, Float and Char field of a record or
constructor is stored unboxed, whatever its index. A slot's kind (0 boxed,
1 Int, 2 Float, 3 Char) is recorded per slot (`ctorSlotKinds`,
`recordSlotKinds`), and the lowering to LLVM packs them into the object. Tuples
keep a small bitmap instead (`TupleLayout.unboxedBitmap`, at most 3 slots, two
bits per slot).

The module also recognises _value aggregates_: tuples and constructors held
as SSA values, of types such as `!eco.tuple2<..>` and `!eco.custom<..>`,
rather than as heap objects.

@docs ecoValue, ecoInt, ecoFloat, ecoChar
@docs monoTypeToAbi
@docs mlirTypeToString
@docs isFunctionType, countTotalArity, isEcoValueType
@docs isUnboxable, mlirTypeToKind
@docs RecordLayout, FieldInfo, TupleLayout, CtorLayout
@docs computeRecordLayout, computeTupleLayout, computeCtorLayout
@docs ctorSlotKinds, recordSlotKinds, slotKindOf
@docs ctorSlotTypes, isAggCustomType, isAggValueType, tupleSlotTypes

-}

import Compiler.Core.Name exposing (Name)
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Abi as MonoAbi
import Dict exposing (Dict)
import Hash exposing (Hashed)
import Mlir.Mlir exposing (MlirType(..))



-- ECO DIALECT TYPES


{-| The type of a boxed value, `!eco.value`: a reference to a heap object or
an embedded constant.
-}
ecoValue : MlirType
ecoValue =
    MonoAbi.ecoValue


{-| The type of an unboxed Int, a 64-bit integer.
-}
ecoInt : MlirType
ecoInt =
    MonoAbi.ecoInt


{-| The type of an unboxed Float, a 64-bit float.
-}
ecoFloat : MlirType
ecoFloat =
    MonoAbi.ecoFloat


{-| The type of an unboxed Char, a Unicode code point in a 32-bit integer.
-}
ecoChar : MlirType
ecoChar =
    MonoAbi.ecoChar



-- TYPE CONVERSION BY CONTEXT


{-| Returns whether a value of the given type is stored unboxed in a heap
object: true for Int, Float and Char only.
-}
canUnbox : Mono.MonoType -> Bool
canUnbox monoType =
    case monoType of
        Mono.MInt ->
            True

        Mono.MFloat ->
            True

        Mono.MChar ->
            True

        _ ->
            False


{-| Returns the ABI type of a value of the given type: its usual MLIR type as a
function parameter or result, a closure capture, or an operand of a partial
application.

Int and a number type variable are `i64`, Float `f64` and Char `i32`. Every other
type, Bool included, is `!eco.value`. The mapping is defined in
`Compiler.IR.Mono.Abi`, so that passes before the back end can use it too.

-}
monoTypeToAbi : Mono.MonoType -> MlirType
monoTypeToAbi monoType =
    MonoAbi.monoTypeToAbi monoType



-- FUNCTION TYPE UTILITIES


{-| Returns whether the type is a function type.
-}
isFunctionType : Mono.MonoType -> Bool
isFunctionType monoType =
    case monoType of
        Mono.MFunction _ _ _ ->
            True

        _ ->
            False


{-| Returns the number of arguments a function type takes across all its
stages, counting the arguments of each nested result function. A type that is
not a function has 0.
-}
countTotalArity : Mono.MonoType -> Int
countTotalArity monoType =
    case monoType of
        Mono.MFunction _ argTypes result ->
            List.length argTypes + countTotalArity (Hash.value result)

        _ ->
            0



-- TYPE INSPECTION


{-| Returns whether the MLIR type is `!eco.value`.
-}
isEcoValueType : MlirType -> Bool
isEcoValueType ty =
    MonoAbi.isEcoValueType ty


{-| Returns whether the MLIR type is a tuple value aggregate, a
`!eco.tuple2<..>` or `!eco.tuple3<..>`. The test is on the start of the type's
name.
-}
isAggTupleType : MlirType -> Bool
isAggTupleType ty =
    case ty of
        NamedStruct s ->
            String.startsWith "eco.tuple2<" s || String.startsWith "eco.tuple3<" s

        _ ->
            False


{-| Returns whether the MLIR type is a constructor value aggregate, a
`!eco.custom<..>`. The test is on the start of the type's name.
-}
isAggCustomType : MlirType -> Bool
isAggCustomType ty =
    case ty of
        NamedStruct s ->
            String.startsWith "eco.custom<" s

        _ ->
            False


{-| Returns whether the MLIR type is a value aggregate of either kind, tuple or
constructor.
-}
isAggValueType : MlirType -> Bool
isAggValueType ty =
    isAggTupleType ty || isAggCustomType ty


{-| Returns whether the MLIR type is one of the unboxed primitive types,
`i64`, `f64` or `i32` (Char). `i1` is not among them.
-}
isUnboxable : MlirType -> Bool
isUnboxable ty =
    case ty of
        I64 ->
            True

        F64 ->
            True

        I32 ->
            True

        _ ->
            False


{-| Returns the slot kind of a value of the given MLIR type, for `slot_kinds`
or a tuple bitmap: 1 for `i64`, 2 for `f64`, 3 for `i32` (Char), and 0 (boxed) for
anything else. These are the kinds the layouts give Int, Float and Char.
-}
mlirTypeToKind : MlirType -> Int
mlirTypeToKind ty =
    case ty of
        I64 ->
            1

        F64 ->
            2

        I32 ->
            3

        _ ->
            0


{-| Returns the MLIR type as text, such as `i64` or `(i64) -> (f64)`. A named
type such as `eco.value` is given without MLIR's leading `!`.
-}
mlirTypeToString : MlirType -> String
mlirTypeToString ty =
    case ty of
        I1 ->
            "i1"

        I8 ->
            "i8"

        I32 ->
            "i32"

        I64 ->
            "i64"

        F64 ->
            "f64"

        NamedStruct s ->
            s

        FunctionType sig ->
            let
                ins =
                    sig.inputs |> List.map mlirTypeToString |> String.join ", "

                outs =
                    sig.results |> List.map mlirTypeToString |> String.join ", "
            in
            "(" ++ ins ++ ") -> (" ++ outs ++ ")"

        IndexType ->
            "index"

        SignedIntegerType w ->
            "si" ++ String.fromInt w



-- RUNTIME LAYOUTS


{-| Where each field of a record is stored, and which fields are unboxed.

The fields are in layout order: the unboxed fields first, then the boxed ones,
each group in order of field name by string comparison. A field's `index` is
its position in that order, not in the source.

-}
type alias RecordLayout =
    { fieldCount : Int
    , fields : List FieldInfo
    }


{-| One field of a record or constructor layout: its name, its slot index, its
type, and whether it is stored unboxed.

A constructor's fields have no names in the source, so they are named
`field0`, `field1` and so on.

-}
type alias FieldInfo =
    { name : Name
    , index : Int
    , monoType : Mono.MonoType
    , isUnboxed : Bool
    }


{-| Where each field of one constructor is stored, and which fields are
unboxed, together with the constructor's name and tag. The fields are in
declaration order.
-}
type alias CtorLayout =
    { name : Name
    , tag : Int
    , fields : List FieldInfo
    }


{-| Which elements of a tuple are stored unboxed. Each entry of `elements` is
an element's type and whether it is unboxed, in element order.

`unboxedBitmap` holds the slot kind of each element, not one bit: 0 for a boxed
element, 1 for Int, 2 for Float and 3 for Char, with element `i` in bits `2i` and
`2i + 1`.

-}
type alias TupleLayout =
    { unboxedBitmap : Int
    , elements : Mono.TupleShape ( Mono.MonoType, Bool )
    }



-- LAYOUT COMPUTATION


{-| Returns the slot kind of a heap slot holding a value of the given type: 1
for Int, 2 for Float, 3 for Char, the types a layout stores unboxed
(`canUnbox`), and 0 (boxed) for anything else.
-}
slotKindOf : Mono.MonoType -> Int
slotKindOf monoType =
    case monoType of
        Mono.MInt ->
            1

        Mono.MFloat ->
            2

        Mono.MChar ->
            3

        _ ->
            0


{-| Returns the slot kind of each field of a constructor layout, in field order: 1
for Int, 2 for Float, 3 for Char and 0 for a boxed field. This is the form of the
`slot_kinds` attribute of `eco.construct.custom`.
-}
ctorSlotKinds : CtorLayout -> List Int
ctorSlotKinds layout =
    List.map fieldSlotKind layout.fields


{-| Returns the slot kind of each field of a record layout, in layout order: 1 for
Int, 2 for Float, 3 for Char and 0 for a boxed field. This is the form of the
`slot_kinds` attribute of `eco.construct.record`.
-}
recordSlotKinds : RecordLayout -> List Int
recordSlotKinds layout =
    List.map fieldSlotKind layout.fields


{-| Returns the slot kind of a field, from its type.
-}
fieldSlotKind : FieldInfo -> Int
fieldSlotKind field =
    slotKindOf field.monoType


{-| Returns the bitmap of a tuple layout from its slot kinds: the sum of slot `i`'s
kind times 4^i, with `i` counted from 0.
-}
tupleBitmap : List Int -> Int
tupleBitmap kinds =
    List.foldr (\kind acc -> acc * 4 + kind) 0 kinds


{-| Returns the layout of a record with the given fields.

The unboxed fields come first, then the boxed ones, each group in order of
field name by string comparison, and the indices follow that order. Every Int,
Float or Char field is unboxed, whatever its index.

-}
computeRecordLayout : Dict Name (Hashed Mono.MonoType) -> RecordLayout
computeRecordLayout fields =
    let
        allFields =
            List.map (\( name, t ) -> ( name, Hash.value t )) (Dict.toList fields)

        ( unboxedFields, boxedFields ) =
            List.partition (\( _, ty ) -> canUnbox ty) allFields

        sortedUnboxed =
            List.sortBy Tuple.first unboxedFields

        sortedBoxed =
            List.sortBy Tuple.first boxedFields

        orderedFields =
            sortedUnboxed ++ sortedBoxed

        indexedFields =
            List.indexedMap
                (\idx ( name, ty ) ->
                    { name = name
                    , index = idx
                    , monoType = ty
                    , isUnboxed = canUnbox ty
                    }
                )
                orderedFields
    in
    { fieldCount = List.length orderedFields
    , fields = indexedFields
    }


{-| Returns the MLIR type of each slot of a tuple layout, in element order: the
ABI type of an unboxed element, and `!eco.value` for a boxed one.
-}
tupleSlotTypes : TupleLayout -> Mono.TupleShape MlirType
tupleSlotTypes layout =
    Mono.tupleMap
        (\( elemTy, isUnboxed ) ->
            if isUnboxed then
                monoTypeToAbi elemTy

            else
                ecoValue
        )
        layout.elements


{-| Returns the MLIR type of each slot of a constructor layout, in field order:
the ABI type of an unboxed field, and `!eco.value` for a boxed one.
-}
ctorSlotTypes : CtorLayout -> List MlirType
ctorSlotTypes layout =
    List.map
        (\f ->
            if f.isUnboxed then
                monoTypeToAbi f.monoType

            else
                ecoValue
        )
        layout.fields


{-| Returns the layout of a tuple with the given element types. Every Int,
Float or Char element is unboxed.
-}
computeTupleLayout : Mono.TupleShape Mono.MonoType -> TupleLayout
computeTupleLayout types =
    { unboxedBitmap = tupleBitmap (List.map slotKindOf (Mono.tupleToList types))
    , elements = Mono.tupleMap (\t -> ( t, canUnbox t )) types
    }


{-| Returns the layout of a constructor from its shape. The fields keep their
declaration order and are named `field0`, `field1` and so on. Every Int, Float
or Char field is unboxed, whatever its index.
-}
computeCtorLayout : Mono.CtorShape -> CtorLayout
computeCtorLayout shape =
    let
        fields =
            List.indexedMap
                (\idx ty ->
                    { name = "field" ++ String.fromInt idx
                    , index = idx
                    , monoType = ty
                    , isUnboxed = canUnbox ty
                    }
                )
                shape.fieldTypes
    in
    { name = shape.name
    , tag = shape.tag
    , fields = fields
    }
