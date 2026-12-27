module Compiler.IR.Typed.TypeTableTest exposing (suite)

{-| Tests for `Compiler.IR.Typed.TypeTable`, the table of distinct types that a typed
artifact stores once per file and refers to by id. Without them, a change that
merged two types the table must keep apart, or that broke the table's encoding,
could make a cached artifact decode to the wrong types or not decode at all.

The table merges two types only when they are `==`. That is Elm's structural
equality, which compares all the data a `Can.Type` carries, so types a reader
might call the same, such as two arrows that differ only in their arrow slot,
get separate entries. Entries are numbered children first: a row refers only to
rows before it, which lets the decoder build the table in one forward pass.

The fixture types are `int` and `listOf`, both homed in elm/core, and types
written out in each test. Most tests measure a table by `TypeTable.size` after
adding a list of types to an empty builder.

The tests establish:

  - Merging: adding `Int`, `List Int` twice and `Int -> List Int` gives 3
    entries. Adding a tuple of `Int` and `List Int` after those two types adds
    exactly one. Two two-field records whose dicts were built by inserting the
    fields in opposite orders share one entry.
  - Keeping apart: each of nine pairs gets two entries. The pairs are arrows
    with `NoArrow` and with `SolverRoot 0`, arrows with `NoArrow` and with
    `Arrow`, which the row writes as the same slot number, arrows with `SolverRoot 0` and
    `SolverRoot 7`, an alias with a `Holey` and with a `Filled` body, one-field
    records with field index 0 and 1, an empty closed record and one extending
    `r`, an alias with its argument named `a` and named `b`, a type whose home
    package differs only in its author, and tuples of two and three elements.
  - Sharing: which types `sharedDecoder` marks as `Shared`, with a type for each
    rule of `SharedType.share`, and that `SharedType.expand` of what it reads
    is what `decoder` reads, for hand-written and fuzzed types.
  - Round trip: a string table, the type table and one reference per type are
    encoded together and decode back to the same list of types. This is checked
    for seven hand-written types, one of them repeated, for 300 distinct type
    variables, and for 200 lists of one to six types from `typeFuzzer 3`. With
    300 entries the table is past the 256 that one-byte references can number,
    so its references are two bytes wide; the test checks the round trip, not
    the width. The string table is built from `TypeTable.collectStrings` alone,
    so if it failed to register a string of these types, the encoding would
    crash.
  - Children-first decoding: a hand-written table whose single row is an arrow
    referring to row 0, itself, fails to decode.
  - `refMaybe` returns `Nothing` for `List Int` against a table holding only
    `Int`, and for `Int -> List Int` against one holding `Int` and `List Int`.
  - Ids: adding `Int -> List a` numbers `Int`, `a`, `List a` and the arrow 0
    to 3, children first in row order.
  - Stamped ids: with `TypeTable.fromIds` and `internMeta`, a type found
    through its variable's stamped types, as that object or an equal copy, gets
    the ids `intern` gives into an empty builder. A type that is not its
    variable's stamped type, a variable with none, and a variable past the
    table are interned as themselves (the negative control: filing the stamped
    type's id instead would add its rows), and a type interned after the
    stamping gets its rows too.

Among what is not tested: the encoded bytes themselves, since nothing is
compared with a fixed byte sequence; four-byte references; the round trip of
an `Arrow` slot; and a row with an unknown tag.

-}

import Array
import Bytes
import Bytes.Decode as BD
import Bytes.Encode as BE
import Compiler.Core.Name exposing (Name)
import Compiler.Core.StringTable as StringTable exposing (StringTable)
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Typed.SharedType as SharedType
import Compiler.IR.Typed.TypeIntern as TypeIntern
import Compiler.IR.Typed.TypeTable as TypeTable
import Compiler.IR.Typed.TypeVars as Vars
import Dict
import Expect
import Fuzz exposing (Fuzzer)
import Test exposing (Test)


{-| The home of most fixture types: elm/core's `Basics` module.
-}
home : ModuleName.Canonical
home =
    ModuleName.Canonical ( "elm", "core" ) "Basics"


{-| The type `Int`, homed in elm/core's `Basics`.
-}
int : Can.Type Name
int =
    Can.TType home "Int" []


{-| Returns the type `List t`, homed in elm/core's `List` module.
-}
listOf : Can.Type Name -> Can.Type Name
listOf t =
    Can.TType (ModuleName.Canonical ( "elm", "core" ) "List") "List" [ t ]


{-| Returns the number of entries in a table built by adding `ts`, in order, to
an empty builder.
-}
sizeOf : List (Can.Type Name) -> Int
sizeOf ts =
    TypeTable.size (List.foldl TypeTable.add TypeTable.empty ts)


{-| Returns an expectation that adding `b` after `a` grows the table by exactly
one entry.

When every child of `b` already occurs in `a`, as in each pair this module
passes, that one entry is `b` itself, so the expectation holds only if `b` was
not merged with `a`. A `b` that brought a new child of its own would grow the
table by more than one and fail.

-}
distinct : Can.Type Name -> Can.Type Name -> Expect.Expectation
distinct a b =
    Expect.equal (sizeOf [ a ] + 1) (sizeOf [ a, b ])


{-| Returns the types decoded after encoding `ts` as a string table, a type
table and one reference per type, or `Nothing` if the decode fails.

The string table holds only the strings `TypeTable.collectStrings` registers
for the type table, and the type table holds `ts` interned in order into an
empty builder; each reference is the id `TypeTable.intern` gave.

-}
roundTrip : List (Can.Type Name) -> Maybe (List (Can.Type Name))
roundTrip =
    roundTripWith TypeTable.decoder


{-| `roundTrip` with the type table read by `tableDecoder`.
-}
roundTripWith : (StringTable -> BD.Decoder (TypeTable.Decoded id)) -> List (Can.Type Name) -> Maybe (List (Can.Type id))
roundTripWith tableDecoder ts =
    let
        ( revIds, tb ) =
            List.foldl
                (\t ( acc, b ) ->
                    let
                        ( id, b1 ) =
                            TypeTable.intern t b
                    in
                    ( id :: acc, b1 )
                )
                ( [], TypeTable.empty )
                ts

        st : StringTable
        st =
            StringTable.build (StringTable.collected (TypeTable.collectStrings tb StringTable.collectAll))

        tt : TypeTable.TypeTable
        tt =
            TypeTable.freeze tb

        bytes =
            BE.encode
                (BE.sequence
                    (StringTable.tableEncoder st
                        :: TypeTable.encoder st tt
                        :: List.map (TypeTable.reference tt) (List.reverse revIds)
                    )
                )

        dec : BD.Decoder (List (Can.Type id))
        dec =
            StringTable.tableDecoder
                |> BD.andThen
                    (\st2 ->
                        tableDecoder st2
                            |> BD.andThen (\tdt -> decodeN (List.length ts) (TypeTable.refDecoder tdt))
                    )
    in
    BD.decode dec bytes


{-| Produces a decoder that runs `d` `n` times and returns the results in the
order they were read.
-}
decodeN : Int -> BD.Decoder a -> BD.Decoder (List a)
decodeN n d =
    BD.loop ( n, [] )
        (\( k, acc ) ->
            if k <= 0 then
                BD.succeed (BD.Done (List.reverse acc))

            else
                BD.map (\x -> BD.Loop ( k - 1, x :: acc )) d
        )


{-| A fuzzer for the names in fuzzed types, drawn from seven fixed strings. The
same names serve as type variables, type and alias names, record field names,
extension variables and alias argument names.
-}
nameFuzzer : Fuzzer String
nameFuzzer =
    Fuzz.oneOfValues [ "a", "number", "msg", "Int", "List", "x", "comparable" ]


{-| Produces a fuzzer for types nested at most `depth` levels above the leaves.

At depth 0 it gives a leaf: a type variable, unit or `Int`. At a greater depth
it gives a leaf or one of the following, built from types of one less depth: an
arrow whose slot comes from `slotOf`; a type homed in `Basics` with up to two
arguments; a one-field record, with a field index from 0 to 300 and an optional
extension variable; a tuple of two or three elements; or an alias with one
argument whose type is also the alias body, either `Holey` or `Filled`. Field
indexes of 128 and above take two bytes of the variable-length integer encoding.

-}
typeFuzzer : Int -> Fuzzer (Can.Type Name)
typeFuzzer depth =
    let
        leaf =
            Fuzz.oneOf
                [ Fuzz.map Can.TVar nameFuzzer
                , Fuzz.constant Can.TUnit
                , Fuzz.constant int
                ]
    in
    if depth <= 0 then
        leaf

    else
        let
            sub =
                typeFuzzer (depth - 1)
        in
        Fuzz.oneOf
            [ leaf
            , Fuzz.map3 (\s -> Can.TLambda (slotOf s)) (Fuzz.intRange 0 3) sub sub
            , Fuzz.map2 (\n args -> Can.TType home n args) nameFuzzer (Fuzz.listOfLengthBetween 0 2 sub)
            , Fuzz.map4
                (\f i ft ext -> Can.TRecord (Dict.fromList [ ( f, Can.FieldType i ft ) ]) ext)
                nameFuzzer
                (Fuzz.intRange 0 300)
                sub
                (Fuzz.maybe nameFuzzer)
            , Fuzz.map3 Can.TTuple sub sub (Fuzz.maybe sub)
            , Fuzz.map4
                (\n argName body holey ->
                    Can.TAlias home
                        n
                        [ ( argName, body ) ]
                        (if holey then
                            Can.Holey body

                         else
                            Can.Filled body
                        )
                )
                nameFuzzer
                nameFuzzer
                sub
                Fuzz.bool
            ]


{-| Returns the arrow slot the fuzzer uses for `s`: `NoArrow` for 0, otherwise
`SolverRoot (s * 7)`.
-}
slotOf : Int -> TypeIds.ArrowSlot
slotOf s =
    if s == 0 then
        TypeIds.NoArrow

    else
        TypeIds.SolverRoot (s * 7)


{-| The type-table tests, in the groups the module docstring lists.
-}
suite : Test
suite =
    Test.describe "TypeTable (cache-serialization S3, ECOT_003)"
        [ Test.describe "dedup"
            [ Test.test "Int, List Int, List Int, Int -> List Int has 3 entries" <|
                \_ ->
                    Expect.equal 3
                        (sizeOf [ int, listOf int, listOf int, Can.TLambda TypeIds.NoArrow int (listOf int) ])
            , Test.test "re-interning over existing subtrees adds exactly one" <|
                \_ ->
                    Expect.equal (sizeOf [ int, listOf int ] + 1)
                        (sizeOf [ int, listOf int, Can.TTuple int (listOf int) Nothing ])
            , Test.test "records built in opposite insertion orders merge" <|
                \_ ->
                    let
                        fa =
                            ( "a", Can.FieldType 0 int )

                        fb =
                            ( "b", Can.FieldType 1 Can.TUnit )

                        r1 =
                            Can.TRecord (Dict.insert "b" (Tuple.second fb) (Dict.fromList [ fa ])) Nothing

                        r2 =
                            Can.TRecord (Dict.insert "a" (Tuple.second fa) (Dict.fromList [ fb ])) Nothing
                    in
                    Expect.equal (sizeOf [ r1 ]) (sizeOf [ r1, r2 ])
            ]
        , Test.describe "must not merge"
            [ Test.test "NoArrow vs SolverRoot 0" <|
                \_ -> distinct (Can.TLambda TypeIds.NoArrow int int) (Can.TLambda (TypeIds.SolverRoot 0) int int)
            , Test.test "NoArrow vs Arrow (both written as slot 0)" <|
                \_ -> distinct (Can.TLambda TypeIds.NoArrow int int) (Can.TLambda (TypeIds.Arrow TypeIds.firstArrowId) int int)
            , Test.test "SolverRoot 0 vs SolverRoot 7" <|
                \_ -> distinct (Can.TLambda (TypeIds.SolverRoot 0) int int) (Can.TLambda (TypeIds.SolverRoot 7) int int)
            , Test.test "Holey vs Filled" <|
                \_ -> distinct (Can.TAlias home "A" [] (Can.Holey int)) (Can.TAlias home "A" [] (Can.Filled int))
            , Test.test "field index 0 vs 1" <|
                \_ ->
                    distinct (Can.TRecord (Dict.fromList [ ( "f", Can.FieldType 0 int ) ]) Nothing)
                        (Can.TRecord (Dict.fromList [ ( "f", Can.FieldType 1 int ) ]) Nothing)
            , Test.test "ext Nothing vs Just r" <|
                \_ ->
                    distinct (Can.TRecord Dict.empty Nothing) (Can.TRecord Dict.empty (Just "r"))
            , Test.test "alias arg names a vs b" <|
                \_ -> distinct (Can.TAlias home "A" [ ( "a", int ) ] (Can.Filled int)) (Can.TAlias home "A" [ ( "b", int ) ] (Can.Filled int))
            , Test.test "packages differing only in author" <|
                \_ ->
                    distinct (Can.TType (ModuleName.Canonical ( "elm", "core" ) "M") "T" [])
                        (Can.TType (ModuleName.Canonical ( "eco", "core" ) "M") "T" [])
            , Test.test "tuple arity 2 vs 3" <|
                \_ -> distinct (Can.TTuple int int Nothing) (Can.TTuple int int (Just int))
            ]
        , Test.describe "round trip"
            [ Test.test "hand-written types" <|
                \_ ->
                    let
                        ts =
                            [ int
                            , listOf int
                            , Can.TLambda (TypeIds.SolverRoot 3) int (listOf (Can.TVar "a"))
                            , Can.TRecord (Dict.fromList [ ( "x", Can.FieldType 2 int ) ]) (Just "r")
                            , Can.TAlias home "A" [ ( "a", int ) ] (Can.Holey (Can.TVar "a"))
                            , Can.TTuple Can.TUnit int (Just int)
                            , int
                            ]
                    in
                    Expect.equal (Just ts) (roundTrip ts)
            , Test.test "300 distinct vars use 2-byte refs and still round-trip" <|
                \_ ->
                    let
                        ts =
                            List.map (\i -> Can.TVar ("v" ++ String.fromInt i)) (List.range 1 300)
                    in
                    Expect.equal (Just ts) (roundTrip ts)
            , Test.fuzzWith { runs = 200, distribution = Test.noDistribution } (Fuzz.listOfLengthBetween 1 6 (typeFuzzer 3)) "fuzzed types" <|
                \ts -> Expect.equal (Just ts) (roundTrip ts)
            ]
        , Test.describe "children-first decode"
            [ Test.test "a self reference fails the decode" <|
                \_ ->
                    let
                        bytes =
                            BE.encode
                                (BE.sequence
                                    [ StringTable.tableEncoder (StringTable.build (StringTable.collected StringTable.collectAll))
                                    , BE.unsignedInt8 1
                                    , BE.unsignedInt32 Bytes.BE 1
                                    , BE.unsignedInt8 0
                                    , BE.unsignedInt8 0
                                    , BE.unsignedInt8 0
                                    , BE.unsignedInt8 0
                                    ]
                                )
                    in
                    Expect.equal Nothing
                        (BD.decode (StringTable.tableDecoder |> BD.andThen (\st -> TypeTable.decoder st |> BD.map (TypeTable.decodedTypes >> Array.length))) bytes)
            ]
        , Test.test "refMaybe on an un-interned type is Nothing (encoder drift)" <|
            \_ ->
                Expect.equal Nothing
                    (TypeTable.refMaybe (TypeTable.freeze (TypeTable.add int TypeTable.empty)) (listOf int))
        , Test.test "refMaybe on an un-interned type whose children are all interned is Nothing" <|
            \_ ->
                Expect.equal Nothing
                    (TypeTable.refMaybe (TypeTable.freeze (TypeTable.add (listOf int) TypeTable.empty)) (Can.TLambda TypeIds.NoArrow int (listOf int)))
        , Test.test "children get ids before their parent, in row order" <|
            \_ ->
                let
                    tt =
                        TypeTable.freeze (TypeTable.add (Can.TLambda TypeIds.NoArrow int (listOf (Can.TVar "a"))) TypeTable.empty)
                in
                Expect.equal [ Just 0, Just 1, Just 2, Just 3 ]
                    (List.map (TypeTable.refMaybe tt) [ int, Can.TVar "a", listOf (Can.TVar "a"), Can.TLambda TypeIds.NoArrow int (listOf (Can.TVar "a")) ])
        , stampedIdsTests
        , sharingTests
        ]


{-| Expects the decoded forms of `ts`, read by `TypeTable.sharedDecoder`, to be `Shared`
or not as `expected` says.
-}
expectShared : List Bool -> List (Can.Type Name) -> Expect.Expectation
expectShared expected ts =
    Expect.equal (Just expected)
        (roundTripWith TypeTable.sharedDecoder ts
            |> Maybe.map
                (List.map
                    (\t ->
                        case t of
                            Can.TVar (SharedType.Shared _ _) ->
                                True

                            _ ->
                                False
                    )
                )
        )


{-| Expects `SharedType.expand` of the types read by `TypeTable.sharedDecoder` to be the
types `TypeTable.decoder` reads.
-}
expectExpands : List (Can.Type Name) -> Expect.Expectation
expectExpands ts =
    Expect.equal (roundTrip ts)
        (Maybe.map (List.map SharedType.expand) (roundTripWith TypeTable.sharedDecoder ts))


{-| `TypeTable.sharedDecoder`: which rows it marks as `Shared`, one test per rule of
`SharedType.share`, and that `SharedType.expand` gives back what `TypeTable.decoder`
reads.
-}
sharingTests : Test
sharingTests =
    let
        var : Can.Type Name
        var =
            Can.TVar "a"

        rooted : Can.Type Name -> Can.Type Name -> Can.Type Name
        rooted =
            Can.TLambda (TypeIds.SolverRoot 3)

        record : Can.Type Name -> Maybe Name -> Can.Type Name
        record t ext =
            Can.TRecord (Dict.fromList [ ( "x", Can.FieldType 0 int ), ( "y", Can.FieldType 1 t ) ]) ext
    in
    Test.describe "shared rows (sharedDecoder, ECOT_004)"
        [ Test.test "a type variable is not shared" <|
            \_ -> expectShared [ False ] [ var ]
        , Test.test "unit is not wrapped, but does not stop the type around it" <|
            \_ -> expectShared [ False, True ] [ Can.TUnit, listOf Can.TUnit ]
        , Test.test "an arrow with a solver root is shared when both sides are shareable" <|
            \_ -> expectShared [ True, False, False ] [ rooted int int, rooted var int, rooted int var ]
        , Test.test "an arrow without a solver root is not shared, nor is a type that holds one" <|
            \_ ->
                expectShared [ False, False, False ]
                    [ Can.TLambda TypeIds.NoArrow int int
                    , listOf (Can.TLambda TypeIds.NoArrow int int)
                    , rooted int (Can.TLambda TypeIds.NoArrow int int)
                    ]
        , Test.test "a named type is shared when all its arguments are shareable" <|
            \_ -> expectShared [ True, True, True, False ] [ int, listOf int, listOf (listOf int), listOf var ]
        , Test.test "a tuple is shared when all its elements are shareable" <|
            \_ ->
                expectShared [ True, True, False, False ]
                    [ Can.TTuple int int Nothing
                    , Can.TTuple int int (Just int)
                    , Can.TTuple int var Nothing
                    , Can.TTuple int int (Just var)
                    ]
        , Test.test "a record is shared when it has no extension variable and all its fields are shareable" <|
            \_ ->
                expectShared [ True, True, False, False ]
                    [ record int Nothing, Can.TRecord Dict.empty Nothing, record var Nothing, record int (Just "r") ]
        , Test.test "an alias is shared when it has no arguments and its body is shareable" <|
            \_ ->
                expectShared [ True, True, False, False ]
                    [ Can.TAlias home "A" [] (Can.Filled (record int Nothing))
                    , Can.TAlias home "A" [] (Can.Holey int)
                    , Can.TAlias home "A" [] (Can.Filled var)
                    , Can.TAlias home "A" [ ( "a", int ) ] (Can.Filled (listOf int))
                    ]
        , Test.test "a shared type names its row, and the types inside it are shared too" <|
            \_ ->
                Expect.equal
                    (Just
                        [ Can.TVar
                            (SharedType.Shared 1
                                (Can.TType (ModuleName.Canonical ( "elm", "core" ) "List")
                                    "List"
                                    [ Can.TVar (SharedType.Shared 0 (Can.TType home "Int" [])) ]
                                )
                            )
                        ]
                    )
                    (roundTripWith TypeTable.sharedDecoder [ listOf int ])
        , Test.test "expand gives back the hand-written types" <|
            \_ ->
                expectExpands
                    [ int
                    , listOf int
                    , rooted int (listOf var)
                    , record int (Just "r")
                    , Can.TAlias home "A" [ ( "a", int ) ] (Can.Holey var)
                    , Can.TAlias home "B" [] (Can.Filled (record (listOf int) Nothing))
                    , Can.TTuple Can.TUnit int (Just int)
                    ]
        , Test.fuzzWith { runs = 200, distribution = Test.noDistribution } (Fuzz.listOfLengthBetween 1 6 (typeFuzzer 3)) "expand gives back fuzzed types" <|
            expectExpands
        ]


{-| The stamped type of variable 1 in `stampedIds`: `Int -> List Int`, with a
solver root on its arrow.
-}
stamped : Can.Type Name
stamped =
    Can.TLambda (TypeIds.SolverRoot 1) int (listOf int)


{-| A `TypeIds` with `stamped` interned and listed for variable 1. Variable 0 has
no stamped type, and there are no other variables.
-}
stampedIds : TypeIntern.TypeIds
stampedIds =
    let
        ( gid, types ) =
            TypeIntern.internType stamped TypeIntern.emptyTypes
    in
    { types = types, byVar = Array.fromList [ [], [ ( stamped, gid ) ] ] }


{-| Returns the ids and the entry count of filing each `( variable, type )` in order with
`internMeta` into `TypeTable.fromIds stampedIds`.
-}
fileMeta : List ( Maybe Int, Can.Type Name ) -> ( List Int, Int )
fileMeta xs =
    let
        ( rev, b ) =
            List.foldl
                (\( v, t ) ( acc, bb ) ->
                    let
                        ( i, bb1 ) =
                            TypeTable.internMeta (Maybe.map Vars.Pt v) t bb
                    in
                    ( i :: acc, bb1 )
                )
                ( [], TypeTable.fromIds stampedIds )
                xs
    in
    ( List.reverse rev, TypeTable.size b )


{-| Returns the ids and the entry count of interning each type in order into an empty builder: what
`fileMeta` must give.
-}
fileStructural : List (Can.Type Name) -> ( List Int, Int )
fileStructural ts =
    let
        ( rev, b ) =
            List.foldl (\t ( acc, bb ) -> let ( i, bb1 ) = TypeTable.intern t bb in ( i :: acc, bb1 )) ( [], TypeTable.empty ) ts
    in
    ( List.reverse rev, TypeTable.size b )


{-| `fromIds` and `internMeta`: a type found through its variable's stamped types gets the id
structural interning gives it, and a type that is not one of them is interned as itself.
-}
stampedIdsTests : Test
stampedIdsTests =
    Test.describe "stamped ids (fromIds, internMeta)"
        [ Test.test "the stamped type found by its variable gets intern's ids" <|
            \_ ->
                Expect.equal (fileStructural [ stamped, int, stamped ])
                    (fileMeta [ ( Just 1, stamped ), ( Nothing, int ), ( Just 1, stamped ) ])
        , Test.test "an equal copy of the stamped type is found too" <|
            \_ ->
                Expect.equal (fileStructural [ stamped ])
                    (fileMeta [ ( Just 1, Can.TLambda (TypeIds.SolverRoot 1) int (listOf int) ) ])
        , Test.test "a type that is not its variable's stamped type is interned as itself (negative control)" <|
            \_ ->
                Expect.equal (fileStructural [ listOf int ]) (fileMeta [ ( Just 1, listOf int ) ])
        , Test.test "a variable with no stamped type, or past the table, is interned structurally" <|
            \_ ->
                Expect.equal (fileStructural [ int, listOf int ]) (fileMeta [ ( Just 0, int ), ( Just 9, listOf int ) ])
        , Test.test "types interned after the stamping get rows past the interner's first ids" <|
            \_ ->
                let
                    later =
                        Can.TTuple stamped (Can.TVar "z") Nothing
                in
                Expect.equal (fileStructural [ later, stamped ]) (fileMeta [ ( Nothing, later ), ( Just 1, stamped ) ])
        ]
