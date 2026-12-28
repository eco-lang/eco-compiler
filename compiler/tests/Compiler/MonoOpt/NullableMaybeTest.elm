module Compiler.MonoOpt.NullableMaybeTest exposing (suite)

{-| In a _nullable_ type, such as `Maybe Rec`, `Just x` is held as its payload `x` and `Nothing` as
a constant word, the _null word_. If a payload could be that same word, `Just x` would be read as
`Nothing`. These tests check how `Compiler.MonoOpt.NullableMaybe` refuses payloads and picks null
words. The types are built by hand and nothing is compiled.

`Mono.NullWord` describes the kinds of word. The ones chosen are all _spare words_, which are
numbered by level.

The tests establish:

  - `admissiblePayload` refuses `Int`, `Float`, `Char`, the kernel-owned type `Bytes` and a type
    variable. It accepts `Bool`, `String`, unit, a list, a tuple, a function, two records, a custom
    type and a `Maybe`.
  - `censusClass` says "adm" for the admissible payloads tested and "inadm" for `Int`.
  - `choose`, with no kernel-visible types and no meets, gives these null words:
      - The spare word of the highest level, 1,023, for a `Maybe` or an `Opt` whose payload is not
        nullable itself, whatever words the payload can be: `Maybe Rec`, `Maybe String`,
        `Maybe Color`, `Opt Bool`, `Opt String` and `Opt Color`.
      - One level less for each further layer: 1,022 for `Maybe (Maybe Rec)`,
        `Maybe (Maybe String)` and `Maybe (Opt String)`, and 1,021 for
        `Maybe (Maybe (Maybe String))`.
  - A type has the same null word when it is the only one there is.
  - Of 257 `Maybe`s round a String, each the payload of the next, the outermost is dropped and the
    others are nullable.
  - `choose` notes that `None` is declared before `Some`, and `Nothing` after `Just`.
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
    , ( maybe color, maybeShapes color )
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


{-| The nullable types chosen among `shapes`, with user types allowed.
-}
choice : NullableMaybe.Choice
choice =
    choiceOf shapes


{-| Returns the nullable types chosen among those given, with user types allowed.
-}
choiceOf : List ( Mono.MonoType, List Mono.CtorShape ) -> NullableMaybe.Choice
choiceOf types =
    NullableMaybe.choose { userTypes = True }
        KernelVisible.empty
        []
        (List.foldl (\( k, s ) acc -> Mono.layoutMapInsert k s acc) Mono.layoutMapEmpty types)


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
                List.map NullableMaybe.censusClass [ rec, Mono.MString, color, Mono.MInt ]
                    |> Expect.equal [ "adm", "adm", "adm", "inadm" ]
        , test "a payload that is not nullable gives the highest level" <|
            \_ ->
                List.map nullWordOf [ maybe rec, maybe Mono.MString, maybe color, opt Mono.MBool, opt Mono.MString, opt color ]
                    |> Expect.equal (List.repeat 6 (spare 1023))
        , test "each nullable layer takes one level less" <|
            \_ ->
                List.map nullWordOf [ maybe (maybe rec), maybe (maybe Mono.MString), maybe (opt Mono.MString), maybe (maybe (maybe Mono.MString)) ]
                    |> Expect.equal [ spare 1022, spare 1022, spare 1022, spare 1021 ]
        , test "the other types do not matter" <|
            \_ ->
                let
                    alone t =
                        (choiceOf (List.filter (\( k, _ ) -> k == t) shapes)).nullable
                            |> Mono.layoutMapGet t
                            |> Maybe.map (\i -> i.info.nullWord)
                in
                List.map alone [ maybe rec, maybe Mono.MString, opt color ]
                    |> Expect.equal (List.map nullWordOf [ maybe rec, maybe Mono.MString, opt color ])
        , test "one nesting too deep is dropped" <|
            \_ ->
                let
                    layers : List Mono.MonoType
                    layers =
                        List.foldl (\_ acc -> maybe (List.head acc |> Maybe.withDefault Mono.MString) :: acc) [] (List.range 1 257)

                    deep : NullableMaybe.Choice
                    deep =
                        choiceOf (List.map2 (\t payload -> ( t, maybeShapes payload )) layers (List.drop 1 layers ++ [ Mono.MString ]))
                in
                List.map (\t -> Mono.layoutMapMember t deep.nullable) layers
                    |> Expect.equal (False :: List.repeat 256 True)
        , test "which constructor is declared first" <|
            \_ ->
                List.map (\t -> Mono.layoutMapGet t choice.nullable |> Maybe.map (\i -> i.info.nullFirst)) [ opt color, maybe color ]
                    |> Expect.equal [ Just True, Just False ]
        , test "a recursive candidate is dropped and counted" <|
            \_ ->
                ( nullWordOf nat, choice.stats.excludedRecursive )
                    |> Expect.equal ( Nothing, 1 )
        , test "Maybe Int is not a candidate" <|
            \_ -> nullWordOf (maybe Mono.MInt) |> Expect.equal Nothing
        ]
