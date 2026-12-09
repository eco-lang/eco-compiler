module Compiler.GenerateMlir.TypeTable exposing (generateTypeTable, TypeKind, PrimKind)

{-| A program's runtime can print an Elm value only if it knows the value's type,
and this module writes down every type the generated code refers to, in a form
the runtime can read.

During code generation each `MonoType` that needs describing is given a _type
id_, a small integer, in the type registry of `Compiler.GenerateMlir.Context`.
Debug printing names a value's type by that id. The _type table_ is one
module-level `eco.type_table` op that says what each id means. `generateTypeTable`
builds it from the registry as it stands when called, so a type registered
afterwards is missing from it.

The table is five flat array attributes, and an entry refers to entries of
the other arrays by position:

  - `types` holds one descriptor per registered type, in type-id order. Each
    begins `[id, kind]`, where kind is the tag of a `TypeKind`, and the rest
    depends on the kind: a primitive adds its `PrimKind` tag; a list adds its
    element's type id; a tuple adds its arity, its first field and its field
    count; a record its first field and field count; a custom type its first
    constructor and constructor count; a function its first argument, its
    argument count and its result's type id; a type variable adds 1 (a
    `number` variable, which would add 0, never reaches code generation).
  - `fields` holds `[name_index, type_id]` pairs, shared by tuples, records and
    constructors. A tuple field's name index is always 0 and means nothing.
  - `ctors` holds `[tag, name_index, first_field, field_count]` per constructor.
  - `func_args` holds the type ids of function arguments.
  - `strings` holds the field, constructor and type names, each once; a name
    index is a position here.
  - `type_meta` holds one entry per type, in type-id order:
    `[name_index, builtin, flags, item...]`. `name_index` is the custom type's
    qualified name (`Module.Name`) or -1; `builtin` the `builtinTag` of a type
    the runtime treats specially (Maybe, Dict, Set, Array, `Json.Value`,
    Dynamic, `Witness`, `Type`, Bytes, `Hashed`); `flags` 1 for a type in
    `Visibility.opaqueTypes`, plus 2 for one in `Visibility.functionBearingTypes`;
    and the items a custom type's argument type ids, or a record's slot
    indices in field-name order (plans/dynamic.md).

Record fields appear in the order of the record's heap layout,
`Types.computeRecordLayout` of its field types after wrapper erasure (unboxed
fields first, each group by name), not source order; each field keeps its
type before erasure. Constructor fields carry the names `Types.computeCtorLayout`
gives them, `field0`, `field1` and so on, and a custom type's constructors are
listed by tag. Every type an entry refers to must be in the registry; a missing
one crashes the compile (a type id must never name another type's entry).

@docs generateTypeTable, TypeKind, PrimKind

-}

import Compiler.Core.Name as Name
import Compiler.Elm.ModuleName as ModuleName
import Compiler.GenerateMlir.Context as Ctx
import Compiler.GenerateMlir.Types as Types
import Compiler.IR.Kernel.Visibility as Visibility
import Compiler.IR.Mono as Mono
import Compiler.MonoOpt.EraseWrappers as EraseWrappers
import Dict
import Hash
import Set
import Mlir.Loc as Loc
import Mlir.Mlir exposing (MlirAttr(..), MlirOp)
import System.Crash



-- ====== TYPE KIND ENUMS ======


{-| The kind of a type-table descriptor, which decides how the rest of the
descriptor is read.

Each kind is written as its tag from `typeKindToTag`, `TKPrimitive` 0 through
`TKPolymorphic` 6 in declaration order. The runtime reads these numbers, so they
must agree with its own numbering of type kinds.

`TKPolymorphic` is a type variable left open by monomorphization.

`TKWrapper` (7) is a type `EraseWrappers` erased (MONO_031): it is laid out like
a `TKCustom` with its one constructor, but a value of it is the constructor's
field itself, so the printer prints the constructor's name and then the value
as that field's type.

`TKNullable` (8) is a type `NullableMaybe` made nullable (REP_CONSTANT_003):
`[typeId, 8, fieldTypeId, nullNameIndex, valueNameIndex, nullCons, index]`,
where `nullCons` (1 or 0) and `index` are the parts of the type's null word
(`Mono.NullWord`). A value that is exactly the null word prints as the nullary
constructor's name; any other value is the field constructor's field.

`TKTagged` (9) is a tagged union (`Compiler.MonoOpt.TaggedUnions`, HEAP_086),
laid out as a `TKCustom`: its word carries the constructor's index in bits
43-52, and the field count of a bare constructor's entry has bit 31 set (its
value is its one field's word, tagged).

-}
type TypeKind
    = TKPrimitive
    | TKList
    | TKTuple
    | TKRecord
    | TKCustom
    | TKFunction
    | TKPolymorphic
    | TKWrapper
    | TKNullable
    | TKTagged


{-| The primitive type a `TKPrimitive` descriptor stands for.

Each is written as its tag from `primKindToTag`, `PKInt` 0 through `PKUnit` 5 in
declaration order, and the runtime must number them the same way. `PKUnit` is
the unit type `()`.

-}
type PrimKind
    = PKInt
    | PKFloat
    | PKChar
    | PKBool
    | PKString
    | PKUnit


{-| Returns the integer written into a descriptor for `kind`.
-}
typeKindToTag : TypeKind -> Int
typeKindToTag kind =
    case kind of
        TKPrimitive ->
            0

        TKList ->
            1

        TKTuple ->
            2

        TKRecord ->
            3

        TKCustom ->
            4

        TKFunction ->
            5

        TKPolymorphic ->
            6

        TKWrapper ->
            7

        TKNullable ->
            8

        TKTagged ->
            9


{-| Returns the integer written into a primitive descriptor for `primKind`.
-}
primKindToTag : PrimKind -> Int
primKindToTag primKind =
    case primKind of
        PKInt ->
            0

        PKFloat ->
            1

        PKChar ->
            2

        PKBool ->
            3

        PKString ->
            4

        PKUnit ->
            5



-- ====== TYPE TABLE GENERATION ======


{-| The type table part-built: the arrays so far, each held newest first, and
the position the next entry of each will take.

`strings` maps each name to its index in the string array. `registry` is the
context's type registry, carried so that a custom type can find its
constructors (`Ctx.printShapesOf`) and whether it was erased.

-}
type alias TypeTableAccum =
    { strings : Dict.Dict String Int
    , nextStringIndex : Int
    , fields : List MlirAttr
    , nextFieldIndex : Int
    , ctors : List MlirAttr
    , nextCtorIndex : Int
    , funcArgs : List Int
    , nextFuncArgIndex : Int
    , typeAttrs : List MlirAttr
    , meta : List MlirAttr
    , registry : Ctx.TypeRegistry
    }


{-| Builds the `eco.type_table` op describing every type in the context's type
registry, as the module docstring lays it out.
-}
generateTypeTable : Ctx.Context -> MlirOp
generateTypeTable ctx =
    let
        sortedTypes : List ( Int, Mono.MonoType )
        sortedTypes =
            ctx.typeRegistry.typeInfos
                |> List.sortBy Tuple.first

        typeIds =
            ctx.typeRegistry.typeIds

        emptyAccum =
            { strings = Dict.empty
            , nextStringIndex = 0
            , fields = []
            , nextFieldIndex = 0
            , ctors = []
            , nextCtorIndex = 0
            , funcArgs = []
            , nextFuncArgIndex = 0
            , typeAttrs = []
            , meta = []
            , registry = ctx.typeRegistry
            }

        finalAccum =
            List.foldl (processType typeIds) emptyAccum sortedTypes

        typesAttr =
            ArrayAttr Nothing (List.reverse finalAccum.typeAttrs)

        fieldsAttr =
            ArrayAttr Nothing (List.reverse finalAccum.fields)

        ctorsAttr =
            ArrayAttr Nothing (List.reverse finalAccum.ctors)

        funcArgsAttr =
            ArrayAttr Nothing (List.reverse finalAccum.funcArgs |> List.map (\i -> IntAttr Nothing i))

        metaAttr =
            ArrayAttr Nothing (List.reverse finalAccum.meta)

        stringsAttr =
            finalAccum.strings
                |> Dict.toList
                |> List.sortBy Tuple.second
                |> List.map (\( s, _ ) -> StringAttr s)
                |> ArrayAttr Nothing
    in
    { name = "eco.type_table"
    , id = ""
    , operands = []
    , results = []
    , attrs =
        Dict.empty
            |> Dict.insert "types" typesAttr
            |> Dict.insert "fields" fieldsAttr
            |> Dict.insert "ctors" ctorsAttr
            |> Dict.insert "func_args" funcArgsAttr
            |> Dict.insert "strings" stringsAttr
            |> Dict.insert "type_meta" metaAttr
    , regions = []
    , isTerminator = False
    , loc = Loc.unknown
    , successors = []
    }


{-| Returns the index of `str` in the string table, adding it at the next
index if it is not there yet.
-}
getOrCreateStringIndex : String -> TypeTableAccum -> ( Int, TypeTableAccum )
getOrCreateStringIndex str accum =
    case Dict.get str accum.strings of
        Just idx ->
            ( idx, accum )

        Nothing ->
            ( accum.nextStringIndex
            , { accum
                | strings = Dict.insert str accum.nextStringIndex accum.strings
                , nextStringIndex = accum.nextStringIndex + 1
              }
            )


{-| Adds the descriptor for one registered type, with any fields, constructors
and argument entries it needs, and its metadata entry, to the table.
-}
processType : Mono.LayoutMap Int -> ( Int, Mono.MonoType ) -> TypeTableAccum -> TypeTableAccum
processType typeIds ( typeId, monoType ) accum =
    addTypeMeta typeIds monoType (addTypeDescriptor typeIds ( typeId, monoType ) accum)


{-| Adds the descriptor for one registered type, with any fields, constructors
and argument entries it needs.
-}
addTypeDescriptor : Mono.LayoutMap Int -> ( Int, Mono.MonoType ) -> TypeTableAccum -> TypeTableAccum
addTypeDescriptor typeIds ( typeId, monoType ) accum =
    case monoType of
        Mono.MInt ->
            addPrimitiveType typeId PKInt accum

        Mono.MFloat ->
            addPrimitiveType typeId PKFloat accum

        Mono.MChar ->
            addPrimitiveType typeId PKChar accum

        Mono.MBool ->
            addPrimitiveType typeId PKBool accum

        Mono.MString ->
            addPrimitiveType typeId PKString accum

        Mono.MUnit ->
            addPrimitiveType typeId PKUnit accum

        Mono.MList elemType ->
            addListType typeIds typeId (Hash.value elemType) accum

        Mono.MTuple elementTypes ->
            addTupleType typeIds typeId (Types.computeTupleLayout (Mono.tupleMap Hash.value elementTypes)) accum

        Mono.MRecord fields ->
            addRecordType typeIds typeId (heapRecordLayout accum.registry fields) accum

        Mono.MCustom _ _ _ ->
            case Ctx.nullableOfPrintType accum.registry monoType of
                Just info ->
                    addNullableType typeIds typeId monoType info accum

                Nothing ->
                    case Ctx.taggedOfPrintType accum.registry monoType of
                        Just forms ->
                            addTaggedType typeIds typeId monoType forms accum

                        Nothing ->
                            addCustomType typeIds typeId monoType accum

        Mono.MFunction _ argTypes resultType ->
            addFunctionType typeIds typeId (List.map Hash.value argTypes) (Hash.value resultType) accum

        Mono.MVar _ constraint ->
            addPolymorphicType typeId constraint accum


{-| Adds the descriptor `[typeId, 0, primKind]`.
-}
addPrimitiveType : Int -> PrimKind -> TypeTableAccum -> TypeTableAccum
addPrimitiveType typeId primKind accum =
    let
        typeAttr =
            ArrayAttr Nothing
                [ IntAttr Nothing typeId
                , IntAttr Nothing (typeKindToTag TKPrimitive)
                , IntAttr Nothing (primKindToTag primKind)
                ]
    in
    { accum | typeAttrs = typeAttr :: accum.typeAttrs }


{-| Adds the descriptor of a type variable: `[typeId, 6, 1]`. A `number`
variable never reaches code generation (MONO\_002, MONO\_028: Prune closes
every one to Int), so one crashes the compile.
-}
addPolymorphicType : Int -> Mono.Constraint -> TypeTableAccum -> TypeTableAccum
addPolymorphicType typeId constraint accum =
    let
        constraintValue =
            case constraint of
                Mono.CNumber ->
                    System.Crash.crash "TypeTable.addPolymorphicType: MONO_002 a number type variable reached MLIR code generation"

                Mono.CEcoValue ->
                    1

        typeAttr =
            ArrayAttr Nothing
                [ IntAttr Nothing typeId
                , IntAttr Nothing (typeKindToTag TKPolymorphic)
                , IntAttr Nothing constraintValue
                ]
    in
    { accum | typeAttrs = typeAttr :: accum.typeAttrs }


{-| Returns the type id registered for `monoType`, crashing if it has none: a
made-up id would name another type's entry (the CGEN row on type ids).

The lookup uses the layout key (see `Mono.LayoutMap`), under which types that
differ only in lambda sets, a `number` variable and `Int`, or any two
unconstrained variables share an id.

-}
lookupTypeId : Mono.LayoutMap Int -> Mono.MonoType -> Int
lookupTypeId typeIds monoType =
    case Mono.layoutMapGet monoType typeIds of
        Just id ->
            id

        Nothing ->
            System.Crash.crash "TypeTable.lookupTypeId: a type the type table refers to was never registered (CGEN type ids: every id must come from Ctx.getOrCreateTypeIdForMonoType in a context that reaches generateTrailer)"


{-| Returns the heap layout of a record whose field types are `fields` (before
wrapper erasure): slots ordered as `Types.computeRecordLayout` orders the
fields' erased types, which is how the record is stored, each field keeping
its type before erasure, which is what the printer and Dynamic describe.
-}
heapRecordLayout : Ctx.TypeRegistry -> Dict.Dict Name.Name (Hash.Hashed Mono.MonoType) -> Types.RecordLayout
heapRecordLayout registry fields =
    let
        erasedLayout =
            Types.computeRecordLayout
                (Dict.map (\_ t -> Hash.hashed (EraseWrappers.eraseType registry.erasable (Hash.value t))) fields)
    in
    { erasedLayout
        | fields =
            List.map
                (\fi ->
                    case Dict.get fi.name fields of
                        Just t ->
                            { fi | monoType = Hash.value t }

                        Nothing ->
                            fi
                )
                erasedLayout.fields
    }



-- ====== TYPE METADATA ======


{-| Adds the metadata entry of `monoType` (see the module docs).
-}
addTypeMeta : Mono.LayoutMap Int -> Mono.MonoType -> TypeTableAccum -> TypeTableAccum
addTypeMeta typeIds monoType accum =
    let
        entry nameIdx builtin flags items =
            ArrayAttr Nothing (List.map (IntAttr Nothing) (nameIdx :: builtin :: flags :: items))
    in
    case monoType of
        Mono.MCustom home name args ->
            let
                (ModuleName.Canonical _ moduleName) =
                    home

                ref =
                    ( ModuleName.toComparableCanonical home, name )

                ( nameIdx, accum1 ) =
                    getOrCreateStringIndex (moduleName ++ "." ++ name) accum

                flags =
                    (if Set.member ref Visibility.opaqueTypes then
                        1

                     else
                        0
                    )
                        + (if Set.member ref Visibility.functionBearingTypes then
                            2

                           else
                            0
                          )

                items =
                    List.map (\a -> lookupTypeId typeIds (Hash.value a)) args
            in
            { accum1 | meta = entry nameIdx (builtinTag ref) flags items :: accum1.meta }

        Mono.MRecord fields ->
            let
                layout =
                    heapRecordLayout accum.registry fields

                nameOrder =
                    layout.fields
                        |> List.sortBy (\fi -> Name.toElmString fi.name)
                        |> List.map .index
            in
            { accum | meta = entry -1 0 0 nameOrder :: accum.meta }

        _ ->
            { accum | meta = entry -1 0 0 [] :: accum.meta }


{-| Returns the `EcoBuiltin` number (runtime `TypeInfo.hpp`) of the type `ref`:
0 for none, 1 Maybe, 2 Dict, 3 Set, 4 Array, 5 `Json.Value`, 6 Dynamic,
7 `Witness`, 8 `Type`, 9 Bytes, 10 `Hashed`.
-}
builtinTag : Visibility.TypeRef -> Int
builtinTag ref =
    case ref of
        ( "elm/core:Maybe", "Maybe" ) ->
            1

        ( "elm/core:Dict", "Dict" ) ->
            2

        ( "elm/core:Set", "Set" ) ->
            3

        ( "elm/core:Array", "Array" ) ->
            4

        ( "elm/json:Json.Encode", "Value" ) ->
            5

        ( "eco/experimental:Dynamic.Internal", "Dynamic" ) ->
            6

        ( "eco/experimental:Dynamic.Internal", "Witness" ) ->
            7

        ( "eco/experimental:Dynamic.Internal", "Type" ) ->
            8

        ( "elm/bytes:Bytes", "Bytes" ) ->
            9

        ( "eco/system:Hash", "Hashed" ) ->
            10

        _ ->
            0


{-| Adds the descriptor `[typeId, 1, element type id]`.
-}
addListType : Mono.LayoutMap Int -> Int -> Mono.MonoType -> TypeTableAccum -> TypeTableAccum
addListType typeIds typeId elemType accum =
    let
        elemTypeId =
            lookupTypeId typeIds elemType

        typeAttr =
            ArrayAttr Nothing
                [ IntAttr Nothing typeId
                , IntAttr Nothing (typeKindToTag TKList)
                , IntAttr Nothing elemTypeId
                ]
    in
    { accum | typeAttrs = typeAttr :: accum.typeAttrs }


{-| Adds a tuple's descriptor and one field entry per element, in element
order, each with name index 0.

Arity and field count are written as two separate numbers and are always equal.

-}
addTupleType : Mono.LayoutMap Int -> Int -> Types.TupleLayout -> TypeTableAccum -> TypeTableAccum
addTupleType typeIds typeId layout accum =
    let
        firstField =
            accum.nextFieldIndex

        fieldCount =
            Mono.tupleArity layout.elements

        accumWithFields =
            List.foldl
                (\( elemType, _ ) acc ->
                    let
                        elemTypeId =
                            lookupTypeId typeIds elemType

                        fieldAttr =
                            ArrayAttr Nothing
                                [ IntAttr Nothing 0
                                , IntAttr Nothing elemTypeId
                                ]
                    in
                    { acc
                        | fields = fieldAttr :: acc.fields
                        , nextFieldIndex = acc.nextFieldIndex + 1
                    }
                )
                accum
                (Mono.tupleToList layout.elements)

        typeAttr =
            ArrayAttr Nothing
                [ IntAttr Nothing typeId
                , IntAttr Nothing (typeKindToTag TKTuple)
                , IntAttr Nothing (Mono.tupleArity layout.elements)
                , IntAttr Nothing firstField
                , IntAttr Nothing fieldCount
                ]
    in
    { accumWithFields | typeAttrs = typeAttr :: accumWithFields.typeAttrs }


{-| Adds a record's descriptor and one named field entry per field, in the
order of `layout`.
-}
addRecordType : Mono.LayoutMap Int -> Int -> Types.RecordLayout -> TypeTableAccum -> TypeTableAccum
addRecordType typeIds typeId layout accum =
    let
        firstField =
            accum.nextFieldIndex

        fieldCount =
            layout.fieldCount

        accumWithFields =
            List.foldl
                (\fieldInfo acc ->
                    let
                        ( nameIndex, accWithString ) =
                            getOrCreateStringIndex (Name.toElmString fieldInfo.name) acc

                        fieldTypeId =
                            lookupTypeId typeIds fieldInfo.monoType

                        fieldAttr =
                            ArrayAttr Nothing
                                [ IntAttr Nothing nameIndex
                                , IntAttr Nothing fieldTypeId
                                ]
                    in
                    { accWithString
                        | fields = fieldAttr :: accWithString.fields
                        , nextFieldIndex = accWithString.nextFieldIndex + 1
                    }
                )
                accum
                layout.fields

        typeAttr =
            ArrayAttr Nothing
                [ IntAttr Nothing typeId
                , IntAttr Nothing (typeKindToTag TKRecord)
                , IntAttr Nothing firstField
                , IntAttr Nothing fieldCount
                ]
    in
    { accumWithFields | typeAttrs = typeAttr :: accumWithFields.typeAttrs }


{-| Adds a custom type's descriptor and an entry for each of its constructors,
in tag order.

The constructors are those the registry's `ctorShapes` holds for `monoType`
under the layout key. A type with no entry there is described with no
constructors.

-}
addCustomType : Mono.LayoutMap Int -> Int -> Mono.MonoType -> TypeTableAccum -> TypeTableAccum
addCustomType typeIds typeId monoType accum =
    let
        ctorShapes =
            Ctx.printShapesOf accum.registry monoType
                |> List.sortBy .tag

        kind =
            if Mono.layoutMapMember monoType accum.registry.erasedKeys then
                TKWrapper

            else
                TKCustom

        firstCtor =
            accum.nextCtorIndex

        ctorCount =
            List.length ctorShapes

        accumWithCtors =
            List.foldl (addCtorInfo typeIds) accum ctorShapes

        typeAttr =
            ArrayAttr Nothing
                [ IntAttr Nothing typeId
                , IntAttr Nothing (typeKindToTag kind)
                , IntAttr Nothing firstCtor
                , IntAttr Nothing ctorCount
                ]
    in
    { accumWithCtors | typeAttrs = typeAttr :: accumWithCtors.typeAttrs }


{-| Adds the descriptor of a tagged union (`TKTagged`) and its constructors, as
`addCustomType` does, with bit 31 set in a bare constructor's field count.
-}
addTaggedType : Mono.LayoutMap Int -> Int -> Mono.MonoType -> List ( Name.Name, Mono.TagForm ) -> TypeTableAccum -> TypeTableAccum
addTaggedType typeIds typeId monoType forms accum =
    let
        ctorShapes =
            Ctx.printShapesOf accum.registry monoType
                |> List.sortBy .tag

        firstCtor =
            accum.nextCtorIndex

        isBare shape =
            List.member ( shape.name, Mono.TagBare ) forms

        accumWithCtors =
            List.foldl (\shape acc -> addCtorInfoFlagged typeIds (isBare shape) shape acc) accum ctorShapes

        typeAttr =
            ArrayAttr Nothing
                [ IntAttr Nothing typeId
                , IntAttr Nothing (typeKindToTag TKTagged)
                , IntAttr Nothing firstCtor
                , IntAttr Nothing (List.length ctorShapes)
                ]
    in
    { accumWithCtors | typeAttrs = typeAttr :: accumWithCtors.typeAttrs }


{-| Adds the descriptor of a nullable type (`TKNullable`).
-}
addNullableType : Mono.LayoutMap Int -> Int -> Mono.MonoType -> Mono.NullableInfo -> TypeTableAccum -> TypeTableAccum
addNullableType typeIds typeId monoType info accum =
    let
        fieldType =
            Ctx.printShapesOf accum.registry monoType
                |> List.filter (\s -> s.name == info.valueCtor)
                |> List.concatMap .fieldTypes
                |> List.head
                |> Maybe.withDefault Mono.MUnit

        ( nullIndex, accum1 ) =
            getOrCreateStringIndex (Name.toElmString info.nullCtor) accum

        ( valueIndex, accum2 ) =
            getOrCreateStringIndex (Name.toElmString info.valueCtor) accum1

        typeAttr =
            ArrayAttr Nothing
                [ IntAttr Nothing typeId
                , IntAttr Nothing (typeKindToTag TKNullable)
                , IntAttr Nothing (lookupTypeId typeIds fieldType)
                , IntAttr Nothing nullIndex
                , IntAttr Nothing valueIndex
                , IntAttr Nothing
                    (if info.nullWord.nullCons then
                        1

                     else
                        0
                    )
                , IntAttr Nothing info.nullWord.index
                ]
    in
    { accum2 | typeAttrs = typeAttr :: accum2.typeAttrs }


{-| Adds one constructor's entry and its field entries, named `field0`,
`field1` and so on in declaration order.
-}
addCtorInfo : Mono.LayoutMap Int -> Mono.CtorShape -> TypeTableAccum -> TypeTableAccum
addCtorInfo typeIds ctorShape accum =
    addCtorInfoFlagged typeIds False ctorShape accum


{-| `addCtorInfo`, with bit 31 of the field count set when `bare` (a bare
constructor of a tagged union, HEAP_086).
-}
addCtorInfoFlagged : Mono.LayoutMap Int -> Bool -> Mono.CtorShape -> TypeTableAccum -> TypeTableAccum
addCtorInfoFlagged typeIds bare ctorShape accum =
    let
        ctorLayout =
            Types.computeCtorLayout ctorShape

        ( nameIndex, accWithName ) =
            getOrCreateStringIndex (Name.toElmString ctorLayout.name) accum

        firstField =
            accWithName.nextFieldIndex

        fieldCount =
            List.length ctorLayout.fields

        accumWithFields =
            List.foldl
                (\fieldInfo acc ->
                    let
                        fieldTypeId =
                            lookupTypeId typeIds fieldInfo.monoType

                        ( fieldNameIndex, accWithFieldName ) =
                            getOrCreateStringIndex (Name.toElmString fieldInfo.name) acc

                        fieldAttr =
                            ArrayAttr Nothing
                                [ IntAttr Nothing fieldNameIndex
                                , IntAttr Nothing fieldTypeId
                                ]
                    in
                    { accWithFieldName
                        | fields = fieldAttr :: accWithFieldName.fields
                        , nextFieldIndex = accWithFieldName.nextFieldIndex + 1
                    }
                )
                accWithName
                ctorLayout.fields

        ctorAttr =
            ArrayAttr Nothing
                [ IntAttr Nothing ctorLayout.tag
                , IntAttr Nothing nameIndex
                , IntAttr Nothing firstField
                , IntAttr Nothing
                    (if bare then
                        fieldCount + 2147483648

                     else
                        fieldCount
                    )
                ]
    in
    { accumWithFields
        | ctors = ctorAttr :: accumWithFields.ctors
        , nextCtorIndex = accumWithFields.nextCtorIndex + 1
    }


{-| Adds a function's descriptor and one `func_args` entry per argument.

The arguments are those of this `MFunction` node only, so a curried function
type whose result is another function is described with that function as its
result.

-}
addFunctionType : Mono.LayoutMap Int -> Int -> List Mono.MonoType -> Mono.MonoType -> TypeTableAccum -> TypeTableAccum
addFunctionType typeIds typeId argTypes resultType accum =
    let
        firstArgType =
            accum.nextFuncArgIndex

        argCount =
            List.length argTypes

        accumWithArgs =
            List.foldl
                (\argType acc ->
                    let
                        argTypeId =
                            lookupTypeId typeIds argType
                    in
                    { acc
                        | funcArgs = argTypeId :: acc.funcArgs
                        , nextFuncArgIndex = acc.nextFuncArgIndex + 1
                    }
                )
                accum
                argTypes

        resultTypeId =
            lookupTypeId typeIds resultType

        typeAttr =
            ArrayAttr Nothing
                [ IntAttr Nothing typeId
                , IntAttr Nothing (typeKindToTag TKFunction)
                , IntAttr Nothing firstArgType
                , IntAttr Nothing argCount
                , IntAttr Nothing resultTypeId
                ]
    in
    { accumWithArgs | typeAttrs = typeAttr :: accumWithArgs.typeAttrs }
