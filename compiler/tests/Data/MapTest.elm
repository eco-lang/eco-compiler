module Data.MapTest exposing (suite)

{-| Tests that `Data.Map.mapAccumL` and `Data.Map.getProjected` agree with the
operations they stand in for. Whole-map rewrites of the pre-monomorphization
passes use them in place of a `foldl` that inserts every rewritten entry into an
empty dictionary and looks each key up with `get`, and the compiler's output
must not change when they do: the passes thread id supplies through the fold,
so the order the entries are visited in matters as well as the result.

The keys are pairs of `Int`s, filed under the projection `project`, which
renders a pair as text; so the projected order is not the order of the pairs.
Each fuzzed list of entries is turned into a dictionary with `fromList`, so
entries whose keys collide keep the later one.

What the tests establish, for a fuzzed list of entries:

  - `mapAccumL` gives the same `toList` and the same final state as the
    reference `foldl`-and-`insert`, where the function's state is the list of
    projected keys visited, so the visiting order is the same too.
  - The projected key `mapAccumL` hands the function equals `project` of the
    entry's key.
  - `getProjected (project k)` equals `get project k` for every key of the
    list and for a key absent from it.

Among what is not tested: that the two dictionaries have the same internal
tree shape, which no function of `Data.Map` shows.

-}

import Data.Map as Map
import Expect
import Fuzz exposing (Fuzzer)
import Test exposing (Test)


{-| The three properties the module docstring lists.
-}
suite : Test
suite =
    Test.describe "Data.Map"
        [ Test.fuzz entries "mapAccumL agrees with foldl and insert" <|
            \list ->
                let
                    dict =
                        Map.fromList project list

                    step k v visited =
                        ( v * 2 + List.length visited, project k :: visited )

                    ( viaAccum, visitedAccum ) =
                        Map.mapAccumL (\_ k v visited -> step k v visited) [] dict

                    ( viaFold, visitedFold ) =
                        Map.foldl
                            (\k v ( acc, visited ) ->
                                let
                                    ( newV, newVisited ) =
                                        step k v visited
                                in
                                ( Map.insert project k newV acc, newVisited )
                            )
                            ( Map.empty, [] )
                            dict
                in
                Expect.equal ( Map.toList viaFold, visitedFold ) ( Map.toList viaAccum, visitedAccum )
        , Test.fuzz entries "mapAccumL hands over the projected key" <|
            \list ->
                Map.mapAccumL (\c k _ ok -> ( (), ok && c == project k )) True (Map.fromList project list)
                    |> Tuple.second
                    |> Expect.equal True
        , Test.fuzz entries "getProjected agrees with get" <|
            \list ->
                let
                    dict =
                        Map.fromList project list
                in
                List.map (\( k, _ ) -> k) list
                    ++ [ ( -1, -1 ) ]
                    |> List.map (\k -> ( Map.getProjected (project k) dict, Map.get project k dict ))
                    |> List.filter (\( a, b ) -> a /= b)
                    |> Expect.equal []
        ]


{-| Lists of entries with small keys, so that keys repeat.
-}
entries : Fuzzer (List ( ( Int, Int ), Int ))
entries =
    Fuzz.list (Fuzz.pair (Fuzz.pair (Fuzz.intRange 0 30) (Fuzz.intRange 0 3)) Fuzz.int)


{-| The key projection: the pair as text, `a.b`.
-}
project : ( Int, Int ) -> String
project ( a, b ) =
    String.fromInt a ++ "." ++ String.fromInt b
