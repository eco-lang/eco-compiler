module Compiler.MonoOpt.NullableMaybeTest exposing (suite)

{-| In a _nullable_ type, such as `Maybe Rec`, `Just x` is held as its payload `x` and `Nothing` as
a constant word, the _null word_. If a payload could be that same word, `Just x` would be read as
`Nothing`. These tests check how `Compiler.MonoOpt.NullableMaybe` refuses payloads and picks null
words. The types are built by hand and nothing is compiled.

`Mono.NullWord` describes the kinds of word: the Empty constant, which is also `""`, the null-cons
word of a constructor without fields, and the _spare words_, numbered by level.

The tests establish:

  - `admissiblePayload` refuses `Int`, `Float`, `Char`, the kernel-owned type `Bytes` and a type
    variable. It accepts `Bool`, `String`, unit, a list, a tuple, a function, two records, a custom
    type and a `Maybe`.
  - `censusClass` says "spare" for a payload that can be the word the type would take first (Empty
    for `Maybe`, a null-cons word for a user type), "adm" for the other admissible payloads tested,
    and "inadm" for `Int`.
  - `choose`, with no kernel-visible types and no meets, gives these null words:
      - Empty for `Maybe Rec`.
      - The spare word of level 1 for `Maybe String` and `Maybe (Maybe Rec)`, of level 2 for
        `Maybe (Maybe String)` and of level 3 for `Maybe (Maybe (Maybe String))`.
      - The null-cons word of `None` for `Opt Bool` and `Opt String`, whose payloads cannot be a
        null-cons word.
      - The spare word of level 1 for `Opt Color`, because `Red` is a null-cons word, and for
        `Maybe (Opt String)`, because `Some ""` is Empty.
  - `choose` drops the recursive `type Nat = Z | S Nat`, where `S Z` would be the same word as `Z`,
    and counts it. It gives `Maybe Int` no null word.

-}

import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.MonoOpt.KernelVisible as KernelVisible
import Compiler.MonoOpt.NullableMaybe as NullableMaybe
import Dict
import Expect
import Test exposing (Test, describe, test)


{-| The module that declares `Color`, `Opt` and `Nat`.
-}
home : ModuleName.Canonical
home =
    ModuleName.Canonical ( "author", "project" ) "Main"


{-| The record type `{ x : Int }`, called `Rec` in the module docstring.
-}
rec : Mono.MonoType
rec =
    Mono.mRecord (Dict.fromList [ ( "x", Mono.MInt ) ])


{-| The type `Color`, declared as `type Color = Red | Rgb Int Int`.
-}
color : Mono.MonoType
color =
    Mono.mCustom home "Color" []


{-| Returns the type `Maybe t`.
-}
maybe : Mono.MonoType -> Mono.MonoType
maybe t =
    Mono.mCustom ModuleName.maybe "Maybe" [ t ]


{-| Returns the type `Opt t`, declared as `type Opt a = None | Some a`.
-}
opt : Mono.MonoType -> Mono.MonoType
opt t =
    Mono.mCustom home "Opt" [ t ]


{-| The type `Nat`, declared as `type Nat = Z | S Nat`.
-}
nat : Mono.MonoType
nat =
    Mono.mCustom home "Nat" []


{-| Returns the constructors of `Maybe payload`.
-}
maybeShapes : Mono.MonoType -> List Mono.CtorShape
maybeShapes payload =
    [ { name = "Just", tag = 0, fieldTypes = [ payload ] }, { name = "Nothing", tag = 1, fieldTypes = [] } ]


{-| Returns the constructors of `Opt payload`.
-}
optShapes : Mono.MonoType -> List Mono.CtorShape
optShapes payload =
    [ { name = "None", tag = 0, fieldTypes = [] }, { name = "Some", tag = 1, fieldTypes = [ payload ] } ]


{-| The table of constructors that `choose` picks from.
-}
shapes : List ( Mono.MonoType, List Mono.CtorShape )
shapes =
    [ ( color, [ { name = "Red", tag = 0, fieldTypes = [] }, { name = "Rgb", tag = 1, fieldTypes = [ Mono.MInt, Mono.MInt ] } ] )
    , ( maybe rec, maybeShapes rec )
    , ( maybe Mono.MString, maybeShapes Mono.MString )
    , ( maybe (maybe rec), maybeShapes (maybe rec) )
    , ( maybe (maybe Mono.MString), maybeShapes (maybe Mono.MString) )
    , ( maybe (maybe (maybe Mono.MString)), maybeShapes (maybe (maybe Mono.MString)) )
    , ( opt Mono.MBool, optShapes Mono.MBool )
    , ( opt Mono.MString, optShapes Mono.MString )
    , ( opt color, optShapes color )
    , ( maybe (opt Mono.MString), maybeShapes (opt Mono.MString) )
    , ( nat, [ { name = "Z", tag = 0, fieldTypes = [] }, { name = "S", tag = 1, fieldTypes = [ nat ] } ] )
    , ( maybe Mono.MInt, maybeShapes Mono.MInt )
    ]


{-| Returns the constructors of a type in `shapes`.
-}
shapesOf : Mono.MonoType -> Maybe (List Mono.CtorShape)
shapesOf t =
    List.filter (\( k, _ ) -> k == t) shapes |> List.head |> Maybe.map Tuple.second


{-| The nullable types chosen among `shapes`, with user types allowed.
-}
choice : NullableMaybe.Choice
choice =
    NullableMaybe.choose { userTypes = True }
        KernelVisible.empty
        []
        (List.foldl (\( k, s ) acc -> Mono.layoutMapInsert k s acc) Mono.layoutMapEmpty shapes)


{-| Returns the null word chosen for a type, or `Nothing` if the type is not nullable.
-}
nullWordOf : Mono.MonoType -> Maybe Mono.NullWord
nullWordOf t =
    Mono.layoutMapGet t choice.nullable |> Maybe.map (\i -> i.info.nullWord)


{-| Returns the spare word of the given level, in the form `nullWordOf` returns it.
-}
spare : Int -> Maybe Mono.NullWord
spare level =
    Just { nullCons = False, index = level }


{-| The tests of the module docstring.
-}
suite : Test
suite =
    describe "Compiler.MonoOpt.NullableMaybe payloads and null words"
        [ test "refused payloads" <|
            \_ ->
                [ Mono.MInt
                , Mono.MFloat
                , Mono.MChar
                , Mono.mCustom ModuleName.bytes "Bytes" []
                , Mono.MVar TypeIds.firstMVarId Mono.CEcoValue
                ]
                    |> List.filter NullableMaybe.admissiblePayload
                    |> Expect.equal []
        , test "accepted payloads" <|
            \_ ->
                [ Mono.MBool
                , Mono.MString
                , Mono.MUnit
                , Mono.mList Mono.MInt
                , Mono.mRecord Dict.empty
                , Mono.mTuple (Mono.T2 Mono.MInt Mono.MInt)
                , rec
                , Mono.mFunction Mono.topSynth [ Mono.MInt ] Mono.MInt
                , color
                , maybe rec
                ]
                    |> List.all NullableMaybe.admissiblePayload
                    |> Expect.equal True
        , test "census classes" <|
            \_ ->
                [ NullableMaybe.censusClass shapesOf True rec
                , NullableMaybe.censusClass shapesOf True Mono.MString
                , NullableMaybe.censusClass shapesOf True color
                , NullableMaybe.censusClass shapesOf False Mono.MString
                , NullableMaybe.censusClass shapesOf False color
                , NullableMaybe.censusClass shapesOf True Mono.MInt
                ]
                    |> Expect.equal [ "adm", "spare", "adm", "adm", "spare", "inadm" ]
        , test "Maybe Rec keeps the Empty word" <|
            \_ -> nullWordOf (maybe rec) |> Expect.equal (Just Mono.emptyNullWord)
        , test "Maybe String and Maybe (Maybe Rec) take the level-1 spare word" <|
            \_ -> [ nullWordOf (maybe Mono.MString), nullWordOf (maybe (maybe rec)) ] |> Expect.equal [ spare 1, spare 1 ]
        , test "nested Maybe String takes one level per layer" <|
            \_ ->
                [ nullWordOf (maybe (maybe Mono.MString)), nullWordOf (maybe (maybe (maybe Mono.MString))) ]
                    |> Expect.equal [ spare 2, spare 3 ]
        , test "Opt Bool and Opt String keep None's null-cons word" <|
            \_ ->
                [ nullWordOf (opt Mono.MBool), nullWordOf (opt Mono.MString) ]
                    |> Expect.equal [ Just { nullCons = True, index = 0 }, Just { nullCons = True, index = 0 } ]
        , test "Opt Color and Maybe (Opt String) take the level-1 spare word" <|
            \_ -> [ nullWordOf (opt color), nullWordOf (maybe (opt Mono.MString)) ] |> Expect.equal [ spare 1, spare 1 ]
        , test "a recursive candidate is dropped and counted" <|
            \_ ->
                ( nullWordOf nat, choice.stats.excludedRecursive )
                    |> Expect.equal ( Nothing, 1 )
        , test "Maybe Int is not a candidate" <|
            \_ -> nullWordOf (maybe Mono.MInt) |> Expect.equal Nothing
        ]
