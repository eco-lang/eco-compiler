module Compiler.GenerateMlir.UnitRecord exposing (UnitRecord, encode, decode)

{-| A build that takes a unit's code from the cache does not generate it, but the
rest of the build still needs what generating it would have reported. This module
is that report, the `UnitRecord`, and its form as bytes. A _unit_ is a part of the
output that is generated as a whole (`Compiler.GenerateMlir.Units`).
`Compiler.GenerateMlir.Store` keeps the record under the unit's key and the
generated code, the _fragment_, under the hash of its bytes, which the record
holds.

The bytes must not depend on which build wrote them, so that the record found
under a key can be compared with one just made. So a type is written without two
parts that can differ between builds. The lambda set of a function type is read
back as `Mono.topLegacy`, and the id of a type variable as
`TypeIds.firstMVarId`. `Compiler.GenerateMlir.Context.typeInfosResolved` says why
the readers of a registered type do not need them.

@docs UnitRecord, encode, decode

-}

import Array exposing (Array)
import Bytes exposing (Bytes)
import Bytes.Decode as BD
import Bytes.Encode as BE
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Dict exposing (Dict)
import Hash


{-| What is kept of one unit.

  - `unit` is its label (`Units.unitLabel`), and `fragment` the hash of its
    fragment's bytes.
  - `specs` and `ops` are the numbers of specs and of top-level ops in it.
  - `symbols` are the symbols of its top-level ops other than kernel
    declarations, `lambdas` the names of the lambdas generated in it, and `decls`
    the symbols of its kernel declarations, each with the hash of the op
    (`Slices.opHash`).
  - `managers` are the module names of the eco/system effect managers it reaches.
  - `types` are the types whose TypeIds were asked for while it was generated
    (`Context.usedTypes`), in the order of their descriptor keys. Their
    descriptors are not in the fragment.

-}
type alias UnitRecord =
    { unit : String
    , fragment : String
    , specs : Int
    , ops : Int
    , symbols : List String
    , lambdas : List String
    , decls : List ( String, String )
    , managers : List String
    , types : List Mono.MonoType
    }



-- ====== ENCODE ======


{-| The tables of the types being written. A string or type that occurs again is
not written again but referred to by its position in its table, and a type comes
after the types in it. Two types are one entry when their layout keys are equal
(`Mono.LayoutMap`).

`revStrings` and `revTypes` are newest first.

-}
type alias Tables =
    { strings : Dict String Int
    , revStrings : List String
    , types : Mono.LayoutMap Int
    , typeCount : Int
    , revTypes : List BE.Encoder
    }


{-| Returns the record as bytes, which `decode` reads back.
-}
encode : UnitRecord -> Bytes
encode r =
    let
        ( revRoots, tables ) =
            List.foldl
                (\t ( acc, tb ) ->
                    let
                        ( i, tb1 ) =
                            typeRef t tb
                    in
                    ( u32 i :: acc, tb1 )
                )
                ( [], { strings = Dict.empty, revStrings = [], types = Mono.layoutMapEmpty, typeCount = 0, revTypes = [] } )
                r.types
    in
    BE.encode
        (BE.sequence
            [ str r.unit
            , str r.fragment
            , u32 r.specs
            , u32 r.ops
            , list str r.symbols
            , list str r.lambdas
            , list (\( sym, h ) -> BE.sequence [ str sym, str h ]) r.decls
            , list str r.managers
            , list str (List.reverse tables.revStrings)
            , u32 tables.typeCount
            , BE.sequence (List.reverse tables.revTypes)
            , u32 (List.length revRoots)
            , BE.sequence (List.reverse revRoots)
            ]
        )


{-| Returns the position of `t` in the type table, and the tables with `t` and the
types in it added where they are new.
-}
typeRef : Mono.MonoType -> Tables -> ( Int, Tables )
typeRef t tables0 =
    case Mono.layoutMapGet t tables0.types of
        Just i ->
            ( i, tables0 )

        Nothing ->
            let
                refs : List (Hash.Hashed Mono.MonoType) -> Tables -> ( List BE.Encoder, Tables )
                refs children tb0 =
                    List.foldl
                        (\child ( acc, tb ) ->
                            let
                                ( i, tb1 ) =
                                    typeRef (Hash.value child) tb
                            in
                            ( u32 i :: acc, tb1 )
                        )
                        ( [], tb0 )
                        children
                        |> Tuple.mapFirst List.reverse

                counted : List (Hash.Hashed Mono.MonoType) -> Tables -> ( List BE.Encoder, Tables )
                counted children tb0 =
                    Tuple.mapFirst ((::) (u32 (List.length children))) (refs children tb0)

                names : List String -> Tables -> ( List BE.Encoder, Tables )
                names strings tb0 =
                    List.foldl
                        (\s ( acc, tb ) ->
                            let
                                ( i, tb1 ) =
                                    stringRef s tb
                            in
                            ( u32 i :: acc, tb1 )
                        )
                        ( [], tb0 )
                        strings
                        |> Tuple.mapFirst List.reverse

                ( encoders, tables1 ) =
                    case t of
                        Mono.MInt ->
                            ( [ tag 0 ], tables0 )

                        Mono.MFloat ->
                            ( [ tag 1 ], tables0 )

                        Mono.MBool ->
                            ( [ tag 2 ], tables0 )

                        Mono.MChar ->
                            ( [ tag 3 ], tables0 )

                        Mono.MString ->
                            ( [ tag 4 ], tables0 )

                        Mono.MUnit ->
                            ( [ tag 5 ], tables0 )

                        Mono.MVar _ Mono.CEcoValue ->
                            ( [ tag 6 ], tables0 )

                        Mono.MVar _ Mono.CNumber ->
                            ( [ tag 7 ], tables0 )

                        Mono.MList e ->
                            Tuple.mapFirst ((::) (tag 8)) (refs [ e ] tables0)

                        Mono.MTuple shape ->
                            Tuple.mapFirst ((::) (tag 9)) (counted (Mono.tupleToList shape) tables0)

                        Mono.MRecord fields ->
                            let
                                ( keys, tb1 ) =
                                    names (Dict.keys fields) tables0

                                ( values, tb2 ) =
                                    refs (Dict.values fields) tb1
                            in
                            ( tag 10 :: u32 (Dict.size fields) :: keys ++ values, tb2 )

                        Mono.MCustom (ModuleName.Canonical ( author, project ) moduleName) name args ->
                            let
                                ( home, tb1 ) =
                                    names [ author, project, moduleName, name ] tables0

                                ( children, tb2 ) =
                                    counted args tb1
                            in
                            ( tag 11 :: home ++ children, tb2 )

                        Mono.MFunction _ args result ->
                            let
                                ( res, tb1 ) =
                                    refs [ result ] tables0

                                ( children, tb2 ) =
                                    counted args tb1
                            in
                            ( tag 12 :: res ++ children, tb2 )
            in
            ( tables1.typeCount
            , { tables1
                | types = Mono.layoutMapInsert t tables1.typeCount tables1.types
                , typeCount = tables1.typeCount + 1
                , revTypes = BE.sequence encoders :: tables1.revTypes
              }
            )


{-| Returns the position of `s` in the string table, and the tables with `s` added
if it is new.
-}
stringRef : String -> Tables -> ( Int, Tables )
stringRef s tables =
    case Dict.get s tables.strings of
        Just i ->
            ( i, tables )

        Nothing ->
            let
                i : Int
                i =
                    Dict.size tables.strings
            in
            ( i, { tables | strings = Dict.insert s i tables.strings, revStrings = s :: tables.revStrings } )


{-| Writes the byte that says which form of type follows. `typeD` reads it.
-}
tag : Int -> BE.Encoder
tag =
    BE.unsignedInt8


{-| Writes a number as 32 bits, little-endian.
-}
u32 : Int -> BE.Encoder
u32 =
    BE.unsignedInt32 Bytes.LE


{-| Writes a string as its length in UTF-8 bytes and then those bytes.
-}
str : String -> BE.Encoder
str s =
    BE.sequence [ u32 (BE.getStringWidth s), BE.string s ]


{-| Writes a list as its length and then its elements, each with `enc`.
-}
list : (a -> BE.Encoder) -> List a -> BE.Encoder
list enc xs =
    BE.sequence (u32 (List.length xs) :: List.map enc xs)



-- ====== DECODE ======


{-| Reads back what `encode` wrote, except for the parts of a type that the module
docstring says are not kept. Gives `Nothing` for bytes that cannot be read as a
record. Bytes left over after the record are ignored.
-}
decode : Bytes -> Maybe UnitRecord
decode bytes =
    BD.decode recordD bytes


{-| A decoder for a record as `encode` writes it.
-}
recordD : BD.Decoder UnitRecord
recordD =
    let
        census : BD.Decoder (List String -> List String -> List ( String, String ) -> List String -> List Mono.MonoType -> UnitRecord)
        census =
            BD.map2
                (\( unit, fragment ) ( specs, ops ) -> UnitRecord unit fragment specs ops)
                (BD.map2 Tuple.pair strD strD)
                (BD.map2 Tuple.pair u32D u32D)
    in
    BD.map5 (\f symbols lambdas decls managers -> f symbols lambdas decls managers)
        census
        (listD strD)
        (listD strD)
        (listD (BD.map2 Tuple.pair strD strD))
        (listD strD)
        |> BD.andThen (\f -> BD.map f typesD)


{-| A decoder for the end of a record: the string table, the type table, and the
positions in it of the record's `types`, which it gives.
-}
typesD : BD.Decoder (List Mono.MonoType)
typesD =
    listD strD
        |> BD.andThen
            (\strings ->
                u32D
                    |> BD.andThen (\n -> tableD (Array.fromList strings) n)
            )
        |> BD.andThen (\table -> listD (at table))


{-| Produces a decoder for a type table of `n` types. It fails if a type refers to
one that does not come before it.
-}
tableD : Array String -> Int -> BD.Decoder (Array Mono.MonoType)
tableD strings n =
    BD.loop ( n, Array.empty )
        (\( left, table ) ->
            if left <= 0 then
                BD.succeed (BD.Done table)

            else
                BD.map (\t -> BD.Loop ( left - 1, Array.push t table )) (typeD strings table)
        )


{-| Produces a decoder for one type, whose strings are positions in `strings` and
whose parts are positions in `table`, the types read so far.
-}
typeD : Array String -> Array Mono.MonoType -> BD.Decoder Mono.MonoType
typeD strings table =
    let
        ref : BD.Decoder Mono.MonoType
        ref =
            at table

        name : BD.Decoder String
        name =
            at strings
    in
    BD.unsignedInt8
        |> BD.andThen
            (\tagByte ->
                case tagByte of
                    0 ->
                        BD.succeed Mono.MInt

                    1 ->
                        BD.succeed Mono.MFloat

                    2 ->
                        BD.succeed Mono.MBool

                    3 ->
                        BD.succeed Mono.MChar

                    4 ->
                        BD.succeed Mono.MString

                    5 ->
                        BD.succeed Mono.MUnit

                    6 ->
                        BD.succeed (Mono.MVar TypeIds.firstMVarId Mono.CEcoValue)

                    7 ->
                        BD.succeed (Mono.MVar TypeIds.firstMVarId Mono.CNumber)

                    8 ->
                        BD.map Mono.mList ref

                    9 ->
                        listD ref
                            |> BD.andThen
                                (\elements ->
                                    case elements of
                                        [ a, b ] ->
                                            BD.succeed (Mono.mTuple (Mono.T2 a b))

                                        [ a, b, c ] ->
                                            BD.succeed (Mono.mTuple (Mono.T3 a b c))

                                        _ ->
                                            BD.fail
                                )

                    10 ->
                        u32D
                            |> BD.andThen
                                (\n ->
                                    BD.map2 (\keys values -> Mono.mRecord (Dict.fromList (List.map2 Tuple.pair keys values)))
                                        (timesD n name)
                                        (timesD n ref)
                                )

                    11 ->
                        BD.map5
                            (\author project moduleName typeName args ->
                                Mono.mCustom (ModuleName.Canonical ( author, project ) moduleName) typeName args
                            )
                            name
                            name
                            name
                            name
                            (listD ref)

                    12 ->
                        BD.map2 (\result args -> Mono.mFunction Mono.topLegacy args result) ref (listD ref)

                    _ ->
                        BD.fail
            )


{-| Produces a decoder that reads a position and gives the element of `table`
there. It fails for a position past the end.
-}
at : Array a -> BD.Decoder a
at table =
    u32D
        |> BD.andThen
            (\i ->
                case Array.get i table of
                    Just a ->
                        BD.succeed a

                    Nothing ->
                        BD.fail
            )


{-| A decoder for a number as `u32` writes it.
-}
u32D : BD.Decoder Int
u32D =
    BD.unsignedInt32 Bytes.LE


{-| A decoder for a string as `str` writes it.
-}
strD : BD.Decoder String
strD =
    u32D |> BD.andThen BD.string


{-| Produces a decoder for a list as `list` writes it, its elements read by `d`.
-}
listD : BD.Decoder a -> BD.Decoder (List a)
listD d =
    u32D |> BD.andThen (\n -> timesD n d)


{-| Produces a decoder for `count` elements in a row, each read by `d`, with no
length before them.
-}
timesD : Int -> BD.Decoder a -> BD.Decoder (List a)
timesD count d =
    BD.loop ( count, [] )
        (\( left, acc ) ->
            if left <= 0 then
                BD.succeed (BD.Done (List.reverse acc))

            else
                BD.map (\a -> BD.Loop ( left - 1, a :: acc )) d
        )
