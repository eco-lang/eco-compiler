module Compiler.Monomorphize.Solver.StoredNamesTest exposing (suite)

{-| Tests of `Compiler.Monomorphize.Solver.StoredNames`.

  - "names: each form comes back": the names of a section with each fate, with and without a hash, a unit and a home type, and each form of a
    home type, are the same after `encodeNames` and `parseNames`.
  - "home types: variables are numbered by the parts they are in": two home types that differ only in the numbers of their variables have the
    same bytes, and two in which other parts share a variable have not.
  - "names: cut short": no part of the bytes of the names is read as names.

-}

import Bytes exposing (Bytes)
import Bytes.Decode as BD
import Compiler.IR.Mono as Mono
import Compiler.Monomorphize.Solver.StoredNames as StoredNames
import Expect
import Set
import Test exposing (Test)


suite : Test
suite =
    Test.describe "StoredNames"
        [ Test.test "names: each form comes back" <|
            \_ ->
                StoredNames.parseNames (StoredNames.encodeNames (names every))
                    |> Expect.equal (Just (names every))
        , Test.test "home types: variables are numbered by the parts they are in" <|
            \_ ->
                List.map (\home -> ints (StoredNames.encodeNames (names [ named (Just home) ])))
                    [ Mono.Parts [ part [ 40, 7 ], part [ 7 ], part [] ]
                    , Mono.Parts [ part [ 3, 900 ], part [ 3 ], part [] ]
                    , Mono.Parts [ part [ 3, 900 ], part [], part [ 3 ] ]
                    ]
                    |> (\bytes ->
                            case bytes of
                                [ a, b, c ] ->
                                    Expect.equal ( True, False ) ( a == b, a == c )

                                _ ->
                                    Expect.fail "three home types"
                       )
        , Test.test "names: cut short" <|
            \_ ->
                let
                    whole : List Int
                    whole =
                        ints (StoredNames.encodeNames (names every))

                    bytes : Bytes
                    bytes =
                        StoredNames.encodeNames (names every)
                in
                List.range 0 (List.length whole - 1)
                    |> List.filter
                        (\length ->
                            (BD.decode (BD.bytes length) bytes |> Maybe.andThen StoredNames.parseNames) /= Nothing
                        )
                    |> Expect.equal []
        ]


{-| Each form of a name. The variables are numbered as they come back.
-}
every : List StoredNames.Name
every =
    [ named Nothing
    , named (Just Mono.Unfixed)
    , named (Just (Mono.Parts [ part [] ]))
    , named (Just (Mono.Parts [ { arrow = True, declaredArrow = False, vars = Set.fromList [ 0, 1 ] }, { arrow = False, declaredArrow = True, vars = Set.fromList [ 1 ] }, part [ 1 ] ]))
    , { fate = StoredNames.Dropped, effects = True, hash = Just 4503599627370495, unit = Nothing, home = Just Mono.Unfixed }
    , { fate = StoredNames.Merged, effects = False, hash = Nothing, unit = Nothing, home = Nothing }
    ]


named : Maybe Mono.HomeType -> StoredNames.Name
named home =
    { fate = StoredNames.Kept, effects = False, hash = Just 77, unit = Just 200, home = home }


part : List Int -> Mono.TypePart
part vars =
    { arrow = False, declaredArrow = False, vars = Set.fromList vars }


names : List StoredNames.Name -> StoredNames.Names
names specs =
    { strings = [ "a" ], rows = [], customs = [ 3 ], specs = specs, members = [ Nothing, Just { hash = 5, unit = Nothing }, Just { hash = 6, unit = Just 1 } ] }


ints : Bytes -> List Int
ints bytes =
    BD.decode (BD.loop ( Bytes.width bytes, [] ) step) bytes |> Maybe.withDefault []


step : ( Int, List Int ) -> BD.Decoder (BD.Step ( Int, List Int ) (List Int))
step ( left, acc ) =
    if left <= 0 then
        BD.succeed (BD.Done (List.reverse acc))

    else
        BD.map (\n -> BD.Loop ( left - 1, n :: acc )) BD.unsignedInt8
