module Compiler.GenerateMlir.TypeTable exposing (generateTypeTable, generateTypeDescs, TypeKind, PrimKind)

{-| A program's runtime can print an Elm value with its field and constructor names
only if it knows the value's type. This module writes down the types that the
generated code may ask the runtime about, in a form the runtime can read.

While code is generated, those types are registered in the type registry of
`Compiler.GenerateMlir.Context`. This module turns the registry, as it stands when
called, into module-level ops, so a type registered afterwards is missing from
them. There are two forms, and the configuration selects one
(`Context.typeDescsOn`): one _type table_ for the program, in which types refer to
each other by number, or one _type descriptor_ per type, in which they refer to
each other by symbol.

In both forms a custom type is described by the constructors that
`Context.printShapesOf` gives. It prefers those from before the compiler erased
wrapper types, so that the wrappers can be printed. A type refers to other types,
such as those of its fields, and these must be in the registry; a missing one
crashes the compile, since a made-up number would name another type.

A record's fields appear in the order they are stored in, that of
`Types.computeRecordLayout`, and not in source order. A constructor's fields are
named `field0`, `field1` and so on, and a custom type's constructors are in the
order of their tags.


# The type table

`generateTypeTable` builds one `eco.type_table` op. Its attributes are flat arrays,
and an entry refers to entries of the other arrays by position. A _type id_ is a
position in `types`.

  - `types` holds one descriptor per registered type. Each begins `[id, kind]`,
    where kind is the tag of a `TypeKind`, and the rest depends on the kind: a
    primitive adds its `PrimKind` tag; a list its element's type id; a tuple its
    arity, first field and field count; a record its first field and field count;
    a custom type, a wrapper and a tagged union the first constructor and the
    constructor count; a function its first argument, argument count and result's
    type id; a type variable 1. A nullable type adds what `TKNullable` lists.
  - `fields` holds `[name_index, type_id]` pairs, shared by tuples, records and
    constructors. A tuple field's name index is always 0 and means nothing.
  - `ctors` holds `[tag, name_index, first_field, field_count]` per constructor.
  - `func_args` holds the type ids of function arguments.
  - `strings` holds the field, constructor and type names, each once; a name
    index is a position here.
  - `type_meta` holds one entry per type, in the order of `types`:
    `[name_index, builtin, flags, item...]`. For a custom type, `name_index` is
    that of its qualified name (`Module.Name`), `builtin` its `builtinTag`,
    `flags` is 1 for a type in `Visibility.opaqueTypes` plus 2 for one in
    `Visibility.functionBearingTypes`, and the items are the type ids of its
    arguments. For any other type these are -1, 0 and 0, and a record's items are
    its slot indices in field-name order.
  - `type_keys` is there only with `names.stable` on. The registry's own ids are
    then stable type keys (`StableNames.typeKey`), and code refers to a type by
    its key. The table lists its types in key order, and `type_keys` holds the
    keys in that order, from which the back end replaces the keys in the code by
    type ids.


# Type descriptors

`generateTypeDescs` builds one `eco.type_desc` op per registered type, in the
order of the types' keys (`StableNames.typeKeyPair`). `sym_name` is the symbol made
from the key (`StableNames.typeDescSymbol`), `key` the key itself, and `kind` the
`TypeKind` tag. The other attributes depend on the kind, and an attribute that
refers to a type holds the symbol of its descriptor:

  - a primitive's `prim`, its `PrimKind` tag; a type variable's `constraint`, 1;
  - a list's `elem`; a tuple's `elems`, in element order;
  - a record's `fields`, `[[name, @type], ...]`, and `name_order`, its slot
    indices in field-name order;
  - the `ctors` of a custom type, wrapper or tagged union,
    `[[tag, name, bare, [[field name, @type], ...]], ...]`, where `bare` is 1 for a
    bare constructor of a tagged union (`Mono.TagBare`) and 0 otherwise;
  - a nullable type's `field`, `null_name`, `value_name` and `null_word`, which is
    1 or 0 for `Mono.NullWord.nullCons`, plus twice its `index`, plus 2,048 when
    the constructor without fields is declared first (`Mono.NullableInfo.nullFirst`);
  - a function's `args` and `ret`.

An Elm custom type, whatever its kind, also has `type_name`, its qualified name,
and `builtin`, `flags` and `type_args`, which mean what they do in `type_meta`.
Each of these three is left out when it would be 0 or empty.

`shape` is the `StableHash` of the op's own text without `shape`. No attribute holds
a position among the program's types, so a descriptor does not change when other
types are registered.

@docs generateTypeTable, generateTypeDescs, TypeKind, PrimKind

-}

import Compiler.Core.Name as Name
import Compiler.Core.StableHash as StableHash
import Compiler.Elm.ModuleName as ModuleName
import Compiler.GenerateMlir.Context as Ctx
import Compiler.GenerateMlir.Layouts as Layouts
import Compiler.GenerateMlir.Types as Types
import Compiler.IR.Kernel.Visibility as Visibility
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.StableNames as StableNames
import Dict
import Hash
import Set
import Mlir.Loc as Loc
import Mlir.Mlir exposing (MlirAttr(..), MlirOp, MlirType(..))
import Mlir.Pretty as Pretty
import System.Crash



-- ====== TYPE KIND ENUMS ======


{-| The kind of a described type, which decides how the rest of its description
is read. Each is written as its tag from `typeKindToTag`. The runtime reads these
numbers, so they must agree with its own numbering (`EcoTypeKind`).

`TKPrimitive` is one of the types of `PrimKind`.

`TKList`, `TKTuple`, `TKRecord` and `TKFunction` are the kinds of type their names
say.

`TKCustom` is a custom type that none of the last three kinds fits.

`TKPolymorphic` is a type variable left open by monomorphization.

`TKWrapper` is a type `Compiler.MonoOpt.EraseWrappers` erased. It is described like
a `TKCustom`, by its one constructor, but a value of it is the constructor's field
itself.

`TKNullable` is a type `Compiler.MonoOpt.NullableMaybe` made nullable
(`Mono.NullableInfo`): a value is either the null word, which stands for the
nullary constructor, or the other constructor's field itself. Its entry in the type
table is `[id, kind, field_type_id, null_name_index, value_name_index, null_cons,
index, null_first]`, where `null_cons` (1 or 0) and `index` are the parts of the null
word, and `null_first` is 1 when the nullary constructor is declared first and 0 when not.

`TKTagged` is a tagged union (`Mono.TagForm`). It is described like a `TKCustom`,
with its bare constructors marked: in the type table their field count has bit 31
set.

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


{-| The primitive type a `TKPrimitive` description stands for.

Each is written as its tag from `primKindToTag`, and the runtime must number them
the same way (`EcoPrimKind`). `PKUnit` is the unit type `()`, and the others are
the types their names say.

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


{-| The type table part-built: the arrays so far, and the position the next entry
of `strings`, `fields`, `ctors` and `funcArgs` will take. The lists are held newest
first.

`strings` maps each name to its index in the string array. `registry` is the
context's type registry, carried so that a type's constructors
(`Ctx.printShapesOf`) and changed representation can be looked up.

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


{-| Builds the `eco.type_table` op describing the types in the context's type
registry, as the module docstring lays it out.

It expects type descriptors to be off (`Ctx.typeDescsOn`). The registry's ids are
then stable type keys with `names.stable` on, and the table numbers the types by
rank in key order and adds `type_keys`. With `names.stable` off the ids are
already positions, and there is no `type_keys`.

-}
generateTypeTable : Ctx.Context -> MlirOp
generateTypeTable ctx =
    let
        stable =
            ctx.ecoConfig.names.stable

        byKey : List ( Int, Mono.MonoType )
        byKey =
            Ctx.typeInfosResolved ctx.typeRegistry
                |> List.sortBy Tuple.first

        -- Key -> rank, with names.stable on.
        rankOf : Dict.Dict Int Int
        rankOf =
            if stable then
                Dict.fromList (List.indexedMap (\rank ( key, _ ) -> ( key, rank )) byKey)

            else
                Dict.empty

        toRank key =
            case Dict.get key rankOf of
                Just rank ->
                    rank

                Nothing ->
                    System.Crash.crash "TypeTable.generateTypeTable: a registered type key has no rank"

        sortedTypes : List ( Int, Mono.MonoType )
        sortedTypes =
            if stable then
                List.indexedMap (\rank ( _, mt ) -> ( rank, mt )) byKey

            else
                byKey

        typeIds =
            if stable then
                Mono.layoutMapMap (\_ key -> toRank key) ctx.typeRegistry.typeIds

            else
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
            |> (if stable then
                    Dict.insert "type_keys" (ArrayAttr (Just I64) (List.map (\( key, _ ) -> IntAttr Nothing key) byKey))

                else
                    identity
               )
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


{-| Adds the descriptor of a type variable, `[typeId, 6, 1]`. A `number` variable
crashes the compile: `Compiler.Monomorphize.Prune` closes those it finds to Int, so
none should reach code generation.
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
made-up id would name another type's entry.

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


{-| Returns the heap layout of a record whose field types are `fields`, which can
mention erased wrapper types. The slots are in the order that
`Types.computeRecordLayout` gives for the erased types, which is how the record is
stored, but each field keeps the type given for it.
-}
heapRecordLayout : Ctx.TypeRegistry -> Dict.Dict Name.Name (Hash.Hashed Mono.MonoType) -> Types.RecordLayout
heapRecordLayout registry fields =
    let
        erasedLayout =
            Types.computeRecordLayout
                (Dict.map (\_ t -> Hash.hashed (Layouts.eraseType (Hash.value t) registry.layouts)) fields)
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


{-| Adds the `type_meta` entry of `monoType`, as the module docstring lays it out.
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


{-| Returns the number by which the runtime recognises `ref` as a type it treats
specially, and 0 for any other type. The numbers must agree with the runtime's
`EcoBuiltin`.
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


{-| Adds the descriptor of a custom type or an erased wrapper, and an entry for
each of its constructors, in tag order.

The constructors are those `Ctx.printShapesOf` gives. A type without any there is
described with no constructors.

-}
addCustomType : Mono.LayoutMap Int -> Int -> Mono.MonoType -> TypeTableAccum -> TypeTableAccum
addCustomType typeIds typeId monoType accum =
    let
        ctorShapes =
            Ctx.printShapesOf accum.registry monoType
                |> List.sortBy .tag

        kind =
            if Layouts.isErasedWrapper monoType accum.registry.layouts then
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


{-| Adds the descriptor of a nullable type (`TKNullable`). `info` says which of its
constructors is which, and gives its null word.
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
                , IntAttr Nothing
                    (if info.nullFirst then
                        1

                     else
                        0
                    )
                ]
    in
    { accum2 | typeAttrs = typeAttr :: accum2.typeAttrs }


{-| Adds one constructor's entry and its field entries, named `field0`,
`field1` and so on in declaration order.
-}
addCtorInfo : Mono.LayoutMap Int -> Mono.CtorShape -> TypeTableAccum -> TypeTableAccum
addCtorInfo typeIds ctorShape accum =
    addCtorInfoFlagged typeIds False ctorShape accum


{-| Adds one constructor's entry and its field entries, as `addCtorInfo` does, with
bit 31 of the field count set when `bare`, for a bare constructor of a tagged
union.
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



-- ====== TYPE DESCRIPTORS ======


{-| Builds the `eco.type_desc` ops describing the types in the context's type
registry, in ascending key order, as the module docstring lays them out. It needs
type descriptors to be on (`Ctx.typeDescsOn`), and crashes on a registered type
without a descriptor key.
-}
generateTypeDescs : Ctx.Context -> List MlirOp
generateTypeDescs ctx =
    let
        registry =
            ctx.typeRegistry

        pairOf : Int -> ( Int, Int )
        pairOf typeId =
            case Dict.get typeId registry.typeDescPairs of
                Just pair ->
                    pair

                Nothing ->
                    System.Crash.crash "TypeTable.generateTypeDescs: a registered type has no descriptor key (CGEN_114)"

        ref : Mono.MonoType -> MlirAttr
        ref monoType =
            SymbolRefAttr (StableNames.typeDescSymbol (pairOf (lookupTypeId registry.typeIds monoType)))
    in
    Ctx.typeInfosResolved registry
        |> List.map (\( typeId, monoType ) -> ( pairOf typeId, monoType ))
        |> List.sortBy Tuple.first
        |> List.map (typeDescOp registry ref)


{-| Builds the `eco.type_desc` op of one type, given its key. `ref` gives the
attribute that refers to another type.
-}
typeDescOp : Ctx.TypeRegistry -> (Mono.MonoType -> MlirAttr) -> ( ( Int, Int ), Mono.MonoType ) -> MlirOp
typeDescOp registry ref ( ( laneA, laneB ) as pair, monoType ) =
    let
        i32 n =
            IntAttr (Just I32) n

        ( kind, kindAttrs ) =
            typeDescContent registry ref monoType

        metaAttrs =
            case monoType of
                Mono.MCustom home name args ->
                    let
                        (ModuleName.Canonical _ moduleName) =
                            home

                        typeRef =
                            ( ModuleName.toComparableCanonical home, name )

                        flags =
                            (if Set.member typeRef Visibility.opaqueTypes then
                                1

                             else
                                0
                            )
                                + (if Set.member typeRef Visibility.functionBearingTypes then
                                    2

                                   else
                                    0
                                  )

                        builtin =
                            builtinTag typeRef
                    in
                    List.filterMap identity
                        [ Just ( "type_name", StringAttr (moduleName ++ "." ++ name) )
                        , if builtin /= 0 then
                            Just ( "builtin", i32 builtin )

                          else
                            Nothing
                        , if flags /= 0 then
                            Just ( "flags", i32 flags )

                          else
                            Nothing
                        , if List.isEmpty args then
                            Nothing

                          else
                            Just ( "type_args", ArrayAttr Nothing (List.map (\a -> ref (Hash.value a)) args) )
                        ]

                _ ->
                    []

        content =
            Dict.fromList
                (( "sym_name", StringAttr (StableNames.typeDescSymbol pair) )
                    :: ( "key", ArrayAttr (Just I64) [ IntAttr Nothing laneA, IntAttr Nothing laneB ] )
                    :: ( "kind", i32 (typeKindToTag kind) )
                    :: kindAttrs
                    ++ metaAttrs
                )

        op =
            { name = "eco.type_desc"
            , id = ""
            , operands = []
            , results = []
            , attrs = content
            , regions = []
            , isTerminator = False
            , loc = Loc.unknown
            , successors = []
            }

        shape =
            StableHash.finish (StableHash.string (Pretty.ppTopLevelOp op) StableHash.init)
    in
    { op | attrs = Dict.insert "shape" (IntAttr (Just I64) shape) content }


{-| Returns the kind of a type's descriptor and the attributes that kind takes.
The type is classified as `addTypeDescriptor` classifies it for the type table.
-}
typeDescContent : Ctx.TypeRegistry -> (Mono.MonoType -> MlirAttr) -> Mono.MonoType -> ( TypeKind, List ( String, MlirAttr ) )
typeDescContent registry ref monoType =
    let
        prim p =
            ( TKPrimitive, [ ( "prim", IntAttr (Just I32) (primKindToTag p) ) ] )

        named name t =
            ArrayAttr Nothing [ StringAttr name, ref t ]

        ctorsAttr isBare =
            Ctx.printShapesOf registry monoType
                |> List.sortBy .tag
                |> List.map
                    (\shape ->
                        let
                            layout =
                                Types.computeCtorLayout shape
                        in
                        ArrayAttr Nothing
                            [ IntAttr Nothing layout.tag
                            , StringAttr (Name.toElmString layout.name)
                            , IntAttr Nothing
                                (if isBare shape then
                                    1

                                 else
                                    0
                                )
                            , ArrayAttr Nothing (List.map (\fi -> named (Name.toElmString fi.name) fi.monoType) layout.fields)
                            ]
                    )
                |> ArrayAttr Nothing
    in
    case monoType of
        Mono.MInt ->
            prim PKInt

        Mono.MFloat ->
            prim PKFloat

        Mono.MChar ->
            prim PKChar

        Mono.MBool ->
            prim PKBool

        Mono.MString ->
            prim PKString

        Mono.MUnit ->
            prim PKUnit

        Mono.MVar _ constraint ->
            case constraint of
                Mono.CNumber ->
                    System.Crash.crash "TypeTable.typeDescContent: MONO_002 a number type variable reached MLIR code generation"

                Mono.CEcoValue ->
                    ( TKPolymorphic, [ ( "constraint", IntAttr (Just I32) 1 ) ] )

        Mono.MList elemType ->
            ( TKList, [ ( "elem", ref (Hash.value elemType) ) ] )

        Mono.MTuple elementTypes ->
            let
                layout =
                    Types.computeTupleLayout (Mono.tupleMap Hash.value elementTypes)
            in
            ( TKTuple, [ ( "elems", ArrayAttr Nothing (List.map (\( t, _ ) -> ref t) (Mono.tupleToList layout.elements)) ) ] )

        Mono.MRecord fields ->
            let
                layout =
                    heapRecordLayout registry fields

                nameOrder =
                    layout.fields
                        |> List.sortBy (\fi -> Name.toElmString fi.name)
                        |> List.map (\fi -> IntAttr Nothing fi.index)
            in
            ( TKRecord
            , [ ( "fields", ArrayAttr Nothing (List.map (\fi -> named (Name.toElmString fi.name) fi.monoType) layout.fields) )
              , ( "name_order", ArrayAttr (Just I32) nameOrder )
              ]
            )

        Mono.MCustom _ _ _ ->
            case Ctx.nullableOfPrintType registry monoType of
                Just info ->
                    let
                        fieldType =
                            Ctx.printShapesOf registry monoType
                                |> List.filter (\s -> s.name == info.valueCtor)
                                |> List.concatMap .fieldTypes
                                |> List.head
                                |> Maybe.withDefault Mono.MUnit
                    in
                    ( TKNullable
                    , [ ( "field", ref fieldType )
                      , ( "null_name", StringAttr (Name.toElmString info.nullCtor) )
                      , ( "value_name", StringAttr (Name.toElmString info.valueCtor) )
                      , ( "null_word"
                        , IntAttr (Just I32)
                            ((if info.nullWord.nullCons then
                                1

                              else
                                0
                             )
                                + 2
                                * info.nullWord.index
                                + (if info.nullFirst then
                                    2048

                                   else
                                    0
                                  )
                            )
                        )
                      ]
                    )

                Nothing ->
                    case Ctx.taggedOfPrintType registry monoType of
                        Just forms ->
                            ( TKTagged, [ ( "ctors", ctorsAttr (\shape -> List.member ( shape.name, Mono.TagBare ) forms) ) ] )

                        Nothing ->
                            ( if Layouts.isErasedWrapper monoType registry.layouts then
                                TKWrapper

                              else
                                TKCustom
                            , [ ( "ctors", ctorsAttr (\_ -> False) ) ]
                            )

        Mono.MFunction _ argTypes resultType ->
            ( TKFunction
            , [ ( "args", ArrayAttr Nothing (List.map (\t -> ref (Hash.value t)) argTypes) )
              , ( "ret", ref (Hash.value resultType) )
              ]
            )
