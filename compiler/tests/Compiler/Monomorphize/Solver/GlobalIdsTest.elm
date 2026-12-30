module Compiler.Monomorphize.Solver.GlobalIdsTest exposing (suite)

{-| Tests for `Compiler.Monomorphize.Solver.GlobalIds`, the dense per-run ids
the solver gives globals so that its per-global tables can be `Array`s indexed
by id. If two globals got one id, or a global's id changed when another was
added, a table would give one global the entry of another.

The fixtures are `Mono.Global`s: top-level globals of `author/project` modules
and record accessors, the two kinds of global there are. The solver numbers both
in one sequence.

What the tests establish:

  - `fromSorted` numbers its list from 0 in list order, so the ids are dense:
    `globalAt` of each id gives back the global, `idOf` of each global gives its
    position, and `size` is the list's length. A global listed twice keeps its
    first id.
  - `mint` of a numbered global returns its id and leaves the ids unchanged, and
    `mint` of a new global returns `size` and adds it at that id, leaving every
    other id as it was.
  - For any list of globals and any global (fuzzed), `idOf` after `mint` is the
    minted id, `globalAt` of it is the global, and a second `mint` returns the
    same id and size.

-}

import Array
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.Monomorphize.Solver.GlobalIds as GlobalIds
import Expect
import Fuzz exposing (Fuzzer)
import Test exposing (Test)


{-| The tests of `fromSorted` and `mint`.
-}
suite : Test
suite =
    Test.describe "Solver.GlobalIds"
        [ Test.test "fromSorted numbers the list densely, in order" <|
            \_ ->
                let
                    ids =
                        GlobalIds.fromSorted seed
                in
                Expect.all
                    [ \i -> Expect.equal (List.length seed) (GlobalIds.size i)
                    , \i -> Expect.equal (List.map Just seed) (List.map (\n -> GlobalIds.globalAt n i) (List.range 0 (List.length seed - 1)))
                    , \i -> Expect.equal (List.indexedMap (\n _ -> Just n) seed) (List.map (\g -> GlobalIds.idOf g i) seed)
                    , \i -> Expect.equal Nothing (GlobalIds.globalAt (List.length seed) i)
                    ]
                    ids
        , Test.test "fromSorted keeps the first id of a repeated global" <|
            \_ ->
                let
                    ids =
                        GlobalIds.fromSorted (seed ++ [ global "A" "a" ])
                in
                Expect.equal ( Just 0, List.length seed ) ( GlobalIds.idOf (global "A" "a") ids, GlobalIds.size ids )
        , Test.test "mint of a numbered global is idempotent" <|
            \_ ->
                let
                    ids =
                        GlobalIds.fromSorted seed

                    ( id, ids1 ) =
                        GlobalIds.mint (global "B" "b") ids
                in
                Expect.equal ( 2, GlobalIds.size ids, Array.toList ids.globals ) ( id, GlobalIds.size ids1, Array.toList ids1.globals )
        , Test.test "mint of a new global appends it and keeps the other ids" <|
            \_ ->
                let
                    ids =
                        GlobalIds.fromSorted seed

                    ( id, ids1 ) =
                        GlobalIds.mint (Mono.Accessor "field") ids
                in
                Expect.equal
                    ( List.length seed, List.length seed + 1, List.map (\g -> GlobalIds.idOf g ids) seed )
                    ( id, GlobalIds.size ids1, List.map (\g -> GlobalIds.idOf g ids1) seed )
        , Test.fuzz (Fuzz.pair (Fuzz.list globalFuzzer) globalFuzzer) "idOf after mint is the minted id" <|
            \( listed, g ) ->
                let
                    ids =
                        GlobalIds.fromSorted listed

                    ( id, ids1 ) =
                        GlobalIds.mint g ids

                    ( id2, ids2 ) =
                        GlobalIds.mint g ids1
                in
                Expect.equal
                    ( Just id, Just g, ( id, GlobalIds.size ids1 ) )
                    ( GlobalIds.idOf g ids1, GlobalIds.globalAt id ids1, ( id2, GlobalIds.size ids2 ) )
        ]


{-| Four different globals: three top-level ones, in sorted order as a list for
`fromSorted` is meant to be, and an accessor.
-}
seed : List Mono.Global
seed =
    [ global "A" "a", global "A" "b", global "B" "b", Mono.Accessor "x" ]


{-| The top-level global `name` of module `home` in `author/project`.
-}
global : String -> String -> Mono.Global
global home name =
    Mono.Global (ModuleName.Canonical ( "author", "project" ) home) name


{-| Globals over a few modules and names, so that lists repeat them, and
accessors.
-}
globalFuzzer : Fuzzer Mono.Global
globalFuzzer =
    Fuzz.oneOf
        [ Fuzz.map2 global (Fuzz.oneOfValues [ "A", "B", "C" ]) (Fuzz.oneOfValues [ "a", "b", "c" ])
        , Fuzz.map Mono.Accessor (Fuzz.oneOfValues [ "x", "y" ])
        ]
