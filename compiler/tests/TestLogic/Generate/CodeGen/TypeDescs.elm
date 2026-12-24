module TestLogic.Generate.CodeGen.TypeDescs exposing (expectTypeDescs, typeDescsConfig, descsToTable)

{-| The checks on a program compiled with `names.typeDescs` on (CGEN\_109): the
`names.typeDescs` variants of the type-table uniqueness (CGEN\_035), dbg type id
(CGEN\_036) and type metadata checks, and an oracle against the type table of
the same program compiled with the switch off.

`expectTypeDescs` compiles a source module twice with
`TestLogic.TestPipeline.runToMlirWith`: under `typeDescsConfig` (the default
since plans/incremental-front-end-02-type-descriptors.md T11) and under
`TestLogic.TestPipeline.typeTableConfig` (`names.typeDescs` off). It passes
when:

  - uniqueness and no positions: the first module has no `eco.type_table`, no
    `type_keys`, no `arith.constant` marked `eco.type_key`, no `eco.dbg`
    carrying `arg_type_ids` and no `eco.value.eq` carrying `type_id`; its
    descriptors' symbols are distinct, each is `StableNames.typeDescSymbol` of
    its own `key`, and they come in strictly ascending key order;
  - references: every symbol a descriptor holds (element, fields, constructor
    fields, arguments, result, type arguments, nullable field), every
    `eco.type_id`'s `desc`, every `eco.dbg`'s `arg_types` entry (one per
    operand), every `eco.value.eq`'s `type` and `@main`'s symbol-valued
    `eco.flags_type` names a descriptor of the module;
  - metadata: a custom-family descriptor (Custom, Wrapper, Nullable, Tagged)
    has a `type_name`; any other has neither `type_name` nor `type_args`; a
    record's `name_order` is a permutation of its slots whose field names are
    in ascending order, and no field stored unboxed (an Int, Float or Char, or
    an erased wrapper of one) comes after a boxed one;
  - the oracle: the descriptors, turned into a table by `descsToTable` (the
    ranks are their positions in key order, laid out as
    `Compiler.GenerateMlir.TypeTable.generateTypeTable` lays out a table), equal
    the second module's `eco.type_table` attribute by attribute (`types`,
    `fields`, `ctors`, `func_args`, `strings`, `type_meta`), and the second
    module's `type_keys` are 2^32 plus the descriptors' first lanes. So the
    descriptors carry every fact the table carries and number the types the
    same way (when no first lane clashes, which no catalogue program has).

@docs expectTypeDescs, typeDescsConfig, descsToTable

-}

import Compiler.Config as Config
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.IR.Source as Src
import Dict exposing (Dict)
import Expect exposing (Expectation)
import Mlir.Mlir exposing (MlirAttr(..), MlirModule, MlirOp)
import Set
import TestLogic.Generate.CodeGen.Invariants exposing (Violation, getArrayAttr, violationsToExpectation, walkAllOps)
import TestLogic.TestPipeline exposing (runToMlirWith, typeTableConfig)


{-| `Config.default` with `names.typeDescs` on, as it is by default; spelled
out so that the check does not depend on the default.
-}
typeDescsConfig : Config.EcoConfig
typeDescsConfig =
    let
        d =
            Config.default
    in
    { d | names = { stable = True, typeDescs = True, monoKeys = False, monoKeysDump = "", monoKeysParts = 7, dump = "", unitsDump = "", bundle = True, slicesDump = "", unitCache = Config.CacheOff, specState = Config.CacheOff } }


{-| Returns an expectation that `srcModule` compiles both ways and passes the
checks the module docs list.
-}
expectTypeDescs : Src.Module -> Expectation
expectTypeDescs srcModule =
    case ( runToMlirWith typeDescsConfig srcModule, runToMlirWith typeTableConfig srcModule ) of
        ( Ok on, Ok off ) ->
            violationsToExpectation (checkDescModule on.mlirModule ++ checkOracle on.mlirModule off.mlirModule)

        ( Err err, _ ) ->
            Expect.fail ("Compilation with names.typeDescs failed: " ++ err)

        ( _, Err err ) ->
            Expect.fail ("Compilation without names.typeDescs failed: " ++ err)



-- ====== READING DESCRIPTORS ======


type alias Desc =
    { op : MlirOp
    , sym : String
    , key : ( Int, Int )
    , kind : Int
    }


descsOf : MlirModule -> List Desc
descsOf mlirModule =
    mlirModule.body
        |> List.filter (\op -> op.name == "eco.type_desc")
        |> List.map
            (\op ->
                { op = op
                , sym = str "sym_name" op |> Maybe.withDefault ""
                , key =
                    case ints "key" op of
                        [ a, b ] ->
                            ( a, b )

                        _ ->
                            ( -1, -1 )
                , kind = int "kind" op |> Maybe.withDefault -1
                }
            )


int : String -> MlirOp -> Maybe Int
int name op =
    case Dict.get name op.attrs of
        Just (IntAttr _ n) ->
            Just n

        _ ->
            Nothing


str : String -> MlirOp -> Maybe String
str name op =
    case Dict.get name op.attrs of
        Just (StringAttr s) ->
            Just s

        _ ->
            Nothing


sym : String -> MlirOp -> Maybe String
sym name op =
    case Dict.get name op.attrs of
        Just (SymbolRefAttr s) ->
            Just s

        _ ->
            Nothing


ints : String -> MlirOp -> List Int
ints name op =
    getArrayAttr name op |> Maybe.withDefault [] |> List.filterMap intOf


intOf : MlirAttr -> Maybe Int
intOf a =
    case a of
        IntAttr _ n ->
            Just n

        _ ->
            Nothing


syms : String -> MlirOp -> List String
syms name op =
    getArrayAttr name op |> Maybe.withDefault [] |> List.filterMap symOf


symOf : MlirAttr -> Maybe String
symOf a =
    case a of
        SymbolRefAttr s ->
            Just s

        _ ->
            Nothing


{-| `[[name, @type], ...]` as pairs.
-}
namedList : MlirAttr -> List ( String, String )
namedList a =
    case a of
        ArrayAttr _ items ->
            List.filterMap
                (\item ->
                    case item of
                        ArrayAttr _ [ StringAttr n, SymbolRefAttr t ] ->
                            Just ( n, t )

                        _ ->
                            Nothing
                )
                items

        _ ->
            []


type alias Ctor =
    { tag : Int, name : String, bare : Int, fields : List ( String, String ) }


ctorsOf : MlirOp -> List Ctor
ctorsOf op =
    getArrayAttr "ctors" op
        |> Maybe.withDefault []
        |> List.filterMap
            (\c ->
                case c of
                    ArrayAttr _ [ IntAttr _ tag, StringAttr name, IntAttr _ bare, fs ] ->
                        Just { tag = tag, name = name, bare = bare, fields = namedList fs }

                    _ ->
                        Nothing
            )


fieldsOf : MlirOp -> List ( String, String )
fieldsOf op =
    Dict.get "fields" op.attrs |> Maybe.map namedList |> Maybe.withDefault []


{-| Every descriptor symbol a descriptor refers to.
-}
refsOf : MlirOp -> List String
refsOf op =
    List.filterMap (\n -> sym n op) [ "elem", "ret", "field" ]
        ++ syms "elems" op
        ++ syms "args" op
        ++ syms "type_args" op
        ++ List.map Tuple.second (fieldsOf op)
        ++ List.concatMap (\c -> List.map Tuple.second c.fields) (ctorsOf op)



-- ====== CHECKS ON THE DESCRIPTOR MODULE ======


violation : String -> String -> Violation
violation opName message =
    { opId = "", opName = opName, message = message }


checkDescModule : MlirModule -> List Violation
checkDescModule mlirModule =
    let
        descs =
            descsOf mlirModule

        bySym : Dict String Desc
        bySym =
            Dict.fromList (List.map (\d -> ( d.sym, d )) descs)

        allOps =
            walkAllOps mlirModule

        known s =
            Dict.member s bySym

        unknownRefs where_ refs =
            refs
                |> List.filter (not << known)
                |> List.map (\s -> violation where_ (s ++ " names no eco.type_desc of the module"))

        noPositions =
            List.concat
                [ if List.any (\op -> op.name == "eco.type_table") mlirModule.body then
                    [ violation "eco.type_table" "a module with names.typeDescs on has an eco.type_table" ]

                  else
                    []
                , allOps
                    |> List.filter (\op -> Dict.member "eco.type_key" op.attrs || Dict.member "type_keys" op.attrs)
                    |> List.map (\op -> violation op.name "a type key (eco.type_key or type_keys) with names.typeDescs on")
                , allOps
                    |> List.filter (\op -> op.name == "eco.dbg" && Dict.member "arg_type_ids" op.attrs)
                    |> List.map (\op -> violation op.name "eco.dbg with arg_type_ids with names.typeDescs on")
                , allOps
                    |> List.filter (\op -> op.name == "eco.value.eq" && Dict.member "type_id" op.attrs)
                    |> List.map (\op -> violation op.name "eco.value.eq with type_id with names.typeDescs on")
                ]

        naming =
            List.concat
                [ if Set.size (Set.fromList (List.map .sym descs)) /= List.length descs then
                    [ violation "eco.type_desc" "two descriptors have one symbol" ]

                  else
                    []
                , descs
                    |> List.filter (\d -> d.sym /= StableNames.typeDescSymbol d.key)
                    |> List.map (\d -> violation "eco.type_desc" (d.sym ++ " is not the name of its key"))
                , if strictlyAscending (List.map .key descs) then
                    []

                  else
                    [ violation "eco.type_desc" "the descriptors are not in strictly ascending key order" ]
                ]

        references =
            List.concat
                [ List.concatMap (\d -> unknownRefs d.sym (refsOf d.op)) descs
                , allOps
                    |> List.filter (\op -> op.name == "eco.type_id")
                    |> List.concatMap
                        (\op ->
                            case sym "desc" op of
                                Just s ->
                                    unknownRefs "eco.type_id" [ s ]

                                Nothing ->
                                    [ violation "eco.type_id" "eco.type_id without a desc symbol" ]
                        )
                , allOps
                    |> List.filter (\op -> op.name == "eco.dbg" && Dict.member "arg_types" op.attrs)
                    |> List.concatMap
                        (\op ->
                            let
                                types =
                                    syms "arg_types" op
                            in
                            (if List.length types /= List.length op.operands then
                                [ violation "eco.dbg" "arg_types does not have one symbol per operand" ]

                             else
                                []
                            )
                                ++ unknownRefs "eco.dbg" types
                        )
                , allOps
                    |> List.filter (\op -> op.name == "eco.value.eq")
                    |> List.concatMap (\op -> unknownRefs "eco.value.eq" (List.filterMap identity [ sym "type" op ]))
                , mlirModule.body
                    |> List.filter (\op -> op.name == "func.func")
                    |> List.concatMap (\op -> unknownRefs "eco.flags_type" (List.filterMap identity [ sym "eco.flags_type" op ]))
                ]
    in
    noPositions ++ naming ++ references ++ List.concatMap (checkMeta bySym) descs


strictlyAscending : List comparable -> Bool
strictlyAscending xs =
    case xs of
        a :: ((b :: _) as rest) ->
            a < b && strictlyAscending rest

        _ ->
            True


isCustomFamily : Int -> Bool
isCustomFamily kind =
    kind == 4 || kind == 7 || kind == 8 || kind == 9


checkMeta : Dict String Desc -> Desc -> List Violation
checkMeta bySym d =
    let
        where_ =
            d.sym

        -- Whether a field of the type `s` is stored unboxed: an Int, Float or Char, or an erased wrapper of one.
        unboxable depth s =
            case Dict.get s bySym of
                Just t ->
                    if t.kind == 0 then
                        List.member (int "prim" t.op |> Maybe.withDefault -1) [ 0, 1, 2 ]

                    else if t.kind == 7 && depth < 10 then
                        case ctorsOf t.op of
                            [ { fields } ] ->
                                case fields of
                                    [ ( _, f ) ] ->
                                        unboxable (depth + 1) f

                                    _ ->
                                        False

                            _ ->
                                False

                    else
                        False

                Nothing ->
                    False
    in
    if isCustomFamily d.kind then
        if str "type_name" d.op == Nothing then
            [ violation where_ "a custom type has no type_name" ]

        else
            []

    else if Dict.member "type_name" d.op.attrs || Dict.member "type_args" d.op.attrs then
        [ violation where_ "a structural type has a type_name or type_args" ]

    else if d.kind == 3 then
        let
            fields =
                fieldsOf d.op

            order =
                ints "name_order" d.op

            names =
                List.filterMap (\i -> List.drop i fields |> List.head |> Maybe.map Tuple.first) order

            layoutKinds =
                List.map (\( _, t ) -> unboxable 0 t) fields

            unboxedAfterBoxed =
                List.foldl (\u ( seenBoxed, bad ) -> ( seenBoxed || not u, bad || (seenBoxed && u) )) ( False, False ) layoutKinds
                    |> Tuple.second
        in
        (if List.sort order /= List.range 0 (List.length fields - 1) then
            [ violation where_ "a record's name_order is not a permutation of its slots" ]

         else if List.sort names /= names then
            [ violation where_ "a record's name_order is not in ascending name order" ]

         else
            []
        )
            ++ (if unboxedAfterBoxed then
                    [ violation where_ "a record has an unboxed field after a boxed one, unlike its heap layout" ]

                else
                    []
               )

    else
        []



-- ====== THE ORACLE ======


{-| The type table a module's descriptors stand for, as
`Compiler.GenerateMlir.TypeTable.generateTypeTable` writes the table of the
same types under `names.stable`: each attribute's entries as lists of
integers (`strings` as strings), and `type_keys` as 2^32 plus each
descriptor's first lane.
-}
descsToTable :
    MlirModule
    ->
        { types : List (List Int)
        , fields : List (List Int)
        , ctors : List (List Int)
        , funcArgs : List Int
        , strings : List String
        , meta : List (List Int)
        , typeKeys : List Int
        }
descsToTable mlirModule =
    let
        descs =
            descsOf mlirModule |> List.sortBy .key

        rank : Dict String Int
        rank =
            Dict.fromList (List.indexedMap (\i d -> ( d.sym, i )) descs)

        rankOf s =
            Dict.get s rank |> Maybe.withDefault -1

        empty =
            { types = [], fields = [], ctors = [], funcArgs = [], strings = Dict.empty, nextString = 0, meta = [], nFields = 0, nCtors = 0, nArgs = 0 }

        intern s acc =
            case Dict.get s acc.strings of
                Just i ->
                    ( i, acc )

                Nothing ->
                    ( acc.nextString, { acc | strings = Dict.insert s acc.nextString acc.strings, nextString = acc.nextString + 1 } )

        addField nameIdx t acc =
            { acc | fields = [ nameIdx, rankOf t ] :: acc.fields, nFields = acc.nFields + 1 }

        addNamedFields fs acc =
            List.foldl
                (\( n, t ) a ->
                    let
                        ( ni, a1 ) =
                            intern n a
                    in
                    addField ni t a1
                )
                acc
                fs

        step ( id, d ) acc =
            let
                op =
                    d.op

                acc1 =
                    case d.kind of
                        0 ->
                            { acc | types = [ id, 0, int "prim" op |> Maybe.withDefault -1 ] :: acc.types }

                        6 ->
                            { acc | types = [ id, 6, int "constraint" op |> Maybe.withDefault -1 ] :: acc.types }

                        1 ->
                            { acc | types = [ id, 1, sym "elem" op |> Maybe.map rankOf |> Maybe.withDefault -1 ] :: acc.types }

                        2 ->
                            let
                                elems =
                                    syms "elems" op

                                first =
                                    acc.nFields

                                n =
                                    List.length elems

                                a1 =
                                    List.foldl (addField 0) acc elems
                            in
                            { a1 | types = [ id, 2, n, first, n ] :: a1.types }

                        3 ->
                            let
                                fs =
                                    fieldsOf op

                                first =
                                    acc.nFields

                                a1 =
                                    addNamedFields fs acc
                            in
                            { a1 | types = [ id, 3, first, List.length fs ] :: a1.types }

                        8 ->
                            let
                                ( nullIdx, a1 ) =
                                    intern (str "null_name" op |> Maybe.withDefault "") acc

                                ( valueIdx, a2 ) =
                                    intern (str "value_name" op |> Maybe.withDefault "") a1

                                word =
                                    int "null_word" op |> Maybe.withDefault 0
                            in
                            { a2
                                | types =
                                    [ id, 8, sym "field" op |> Maybe.map rankOf |> Maybe.withDefault -1, nullIdx, valueIdx, modBy 2 word, word // 2 ]
                                        :: a2.types
                            }

                        5 ->
                            let
                                args =
                                    syms "args" op

                                first =
                                    acc.nArgs
                            in
                            { acc
                                | funcArgs = List.reverse (List.map rankOf args) ++ acc.funcArgs
                                , nArgs = acc.nArgs + List.length args
                                , types = [ id, 5, first, List.length args, sym "ret" op |> Maybe.map rankOf |> Maybe.withDefault -1 ] :: acc.types
                            }

                        _ ->
                            -- Custom (4), Wrapper (7), Tagged (9)
                            let
                                cs =
                                    ctorsOf op

                                firstCtor =
                                    acc.nCtors

                                a1 =
                                    List.foldl
                                        (\c a ->
                                            let
                                                ( ni, b1 ) =
                                                    intern c.name a

                                                firstField =
                                                    b1.nFields

                                                b2 =
                                                    addNamedFields c.fields b1

                                                count =
                                                    List.length c.fields + c.bare * 2147483648
                                            in
                                            { b2 | ctors = [ c.tag, ni, firstField, count ] :: b2.ctors, nCtors = b2.nCtors + 1 }
                                        )
                                        acc
                                        cs
                            in
                            { a1 | types = [ id, d.kind, firstCtor, List.length cs ] :: a1.types }

                ( nameIdx, acc2 ) =
                    case str "type_name" op of
                        Just n ->
                            intern n acc1

                        Nothing ->
                            ( -1, acc1 )

                items =
                    if d.kind == 3 then
                        ints "name_order" op

                    else
                        List.map rankOf (syms "type_args" op)

                entry =
                    nameIdx :: (int "builtin" op |> Maybe.withDefault 0) :: (int "flags" op |> Maybe.withDefault 0) :: items
            in
            { acc2 | meta = entry :: acc2.meta }

        final =
            List.foldl step empty (List.indexedMap Tuple.pair descs)
    in
    { types = List.reverse final.types
    , fields = List.reverse final.fields
    , ctors = List.reverse final.ctors
    , funcArgs = List.reverse final.funcArgs
    , strings = Dict.toList final.strings |> List.sortBy Tuple.second |> List.map Tuple.first
    , meta = List.reverse final.meta
    , typeKeys = List.map (\d -> Tuple.first d.key + 4294967296) descs
    }


checkOracle : MlirModule -> MlirModule -> List Violation
checkOracle onModule offModule =
    case List.filter (\op -> op.name == "eco.type_table") offModule.body of
        [ table ] ->
            let
                rows name =
                    getArrayAttr name table
                        |> Maybe.withDefault []
                        |> List.map
                            (\r ->
                                case r of
                                    ArrayAttr _ xs ->
                                        List.filterMap intOf xs

                                    _ ->
                                        []
                            )

                flat name =
                    ints name table

                strings =
                    getArrayAttr "strings" table
                        |> Maybe.withDefault []
                        |> List.filterMap
                            (\a ->
                                case a of
                                    StringAttr s ->
                                        Just s

                                    _ ->
                                        Nothing
                            )

                fromDescs =
                    descsToTable onModule

                compare name show a b =
                    if a == b then
                        []

                    else
                        [ violation "eco.type_desc"
                            ("the descriptors' " ++ name ++ " differ from the type table's: " ++ show a ++ " /= " ++ show b)
                        ]

                showInts xs =
                    "[" ++ String.join "," (List.map String.fromInt xs) ++ "]"

                showRows rs =
                    "[" ++ String.join "," (List.map showInts rs) ++ "]"
            in
            List.concat
                [ compare "types" showRows fromDescs.types (rows "types")
                , compare "fields" showRows fromDescs.fields (rows "fields")
                , compare "ctors" showRows fromDescs.ctors (rows "ctors")
                , compare "func_args" showInts fromDescs.funcArgs (flat "func_args")
                , compare "strings" (String.join ",") fromDescs.strings strings
                , compare "type_meta" showRows fromDescs.meta (rows "type_meta")
                , compare "type_keys" showInts fromDescs.typeKeys (flat "type_keys")
                ]

        [] ->
            if List.isEmpty (descsOf onModule) then
                []

            else
                [ violation "eco.type_desc" "descriptors where the table form has no eco.type_table" ]

        _ ->
            [ violation "eco.type_table" "more than one eco.type_table" ]
