module Compiler.GenerateMlir.StoreSweepTest exposing (suite)

{-| Tests the decisions of `Compiler.GenerateMlir.StoreSweep`. The sweep on disk
is tested by `test/scripts/check-store-sweep.py`.

What the tests establish:

  - "manifest: round trip" and "manifest: cut short": a manifest's builds come
    back, and no prefix of its bytes gives them.
  - "push": the last three different builds stay, and one that repeats an earlier
    one takes its place.
  - "limit": nothing goes from a store within the limit; otherwise files no
    manifest names go first, then those of earlier builds, the ones used longest
    ago first, until the rest fits; what this build used never goes.

-}

import Bytes
import Bytes.Decode as BD
import Compiler.GenerateMlir.StoreSweep as StoreSweep exposing (Generation, Item, Rank(..))
import Expect
import Test exposing (Test, describe, test)


suite : Test
suite =
    describe "Compiler.GenerateMlir.StoreSweep"
        [ test "manifest: round trip" <|
            \_ ->
                StoreSweep.decodeManifest (StoreSweep.encodeManifest gens)
                    |> Expect.equal (Just gens)
        , test "manifest: cut short" <|
            \_ ->
                List.range 0 (Bytes.width (StoreSweep.encodeManifest gens) - 1)
                    |> List.filterMap
                        (\n ->
                            BD.decode (BD.bytes n) (StoreSweep.encodeManifest gens)
                                |> Maybe.andThen StoreSweep.decodeManifest
                        )
                    |> List.length
                    |> Expect.equal 0
        , test "push" <|
            \_ ->
                List.map (\order -> List.foldl StoreSweep.push [] (List.map gen order))
                    [ [ 1 ], [ 1, 1 ], [ 1, 2, 3, 4 ], [ 1, 2, 3, 1 ] ]
                    |> Expect.equal
                        (List.map (List.map gen) [ [ 1 ], [ 1 ], [ 4, 3, 2 ], [ 1, 3, 2 ] ])
        , test "limit" <|
            \_ ->
                List.map (\limit -> List.sort (List.map .path (StoreSweep.overLimit limit items))) [ 50, 49, 40, 39, 20, 0 ]
                    |> Expect.equal
                        [ [], [ "a" ], [ "a" ], [ "a", "b" ], [ "a", "b", "d" ], [ "a", "b", "c", "d" ] ]
        ]


gens : List Generation
gens =
    [ gen 1, { entries = [], fragments = [] }, gen 2 ]


gen : Int -> Generation
gen n =
    { entries = [ name n, name (n + 1) ], fragments = [ name (n + 2) ] }


name : Int -> String
name n =
    String.padLeft 32 '0' (String.fromInt n)


{-| Five files of ten bytes.
-}
items : List Item
items =
    [ { path = "used", bytes = 10, modified = 1, rank = InUse }
    , { path = "c", bytes = 10, modified = 9, rank = Earlier }
    , { path = "d", bytes = 10, modified = 2, rank = Earlier }
    , { path = "b", bytes = 10, modified = 8, rank = Unnamed }
    , { path = "a", bytes = 10, modified = 7, rank = Unnamed }
    ]
