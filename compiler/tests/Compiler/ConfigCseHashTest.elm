module Compiler.ConfigCseHashTest exposing (suite)

{-| `Compiler.Config.hash` has a token for `cse.maxPerDef` in every mode in
which the pass reads it.

The pass that merges common subexpressions runs in two modes: the general one
under `cse.enabled`, and the hash-only one under `cse.hashMerge`, which is on by
default. Both stop at `cse.maxPerDef` merged groups in one body, so the limit
changes the output in both, and a build under one value must not take what a
build under another kept (`Compiler.Pipeline.KeptOutput.settingsHash`, the unit
cache and the stored facts all go by this hash).

What is tested:

  - With the defaults, another `maxPerDef` gives another hash, with the token
    `cseMax=`.
  - The same with `enabled` on, and with `enabled` on and `hashMerge` off.
  - With both modes off the pass does not run, and the limit has no token.
  - `maxPerDef` at its default has no token, so the hash of the defaults has
    none.
  - `minCost`, which only the general mode reads, has its token under `enabled`
    alone.

-}

import Compiler.Config as Config
import Expect
import Test exposing (Test)


has : String -> Config.EcoConfig -> Bool
has prefix cfg =
    List.any (String.startsWith prefix) (String.split "|" (Config.hash cfg))


with : (Config.CseConfig -> Config.CseConfig) -> Config.EcoConfig
with change =
    let
        d : Config.EcoConfig
        d =
            Config.default
    in
    { d | cse = change d.cse }


{-| The tests of the tokens of the two limits of the pass.
-}
suite : Test
suite =
    Test.describe "Config.hash and the limits of common subexpression elimination"
        [ Test.test "the defaults have no token for the limit" <|
            \_ ->
                has "cseMax=" Config.default
                    |> Expect.equal False
        , Test.test "the hash-only mode, on by default: another limit is another hash" <|
            \_ ->
                let
                    other : Config.EcoConfig
                    other =
                        with (\cse -> { cse | maxPerDef = 0 })
                in
                ( Config.default.cse.hashMerge, has "cseMax=0" other, Config.hash other == Config.hash Config.default )
                    |> Expect.equal ( True, True, False )
        , Test.test "the general mode: another limit is another hash" <|
            \_ ->
                Config.hash (with (\cse -> { cse | enabled = True, maxPerDef = 3 }))
                    |> Expect.notEqual (Config.hash (with (\cse -> { cse | enabled = True })))
        , Test.test "the general mode without the hash-only one has the token too" <|
            \_ ->
                has "cseMax=3" (with (\cse -> { cse | enabled = True, hashMerge = False, maxPerDef = 3 }))
                    |> Expect.equal True
        , Test.test "with both modes off the limit has no token" <|
            \_ ->
                Config.hash (with (\cse -> { cse | hashMerge = False, maxPerDef = 3 }))
                    |> Expect.equal (Config.hash (with (\cse -> { cse | hashMerge = False })))
        , Test.test "the cost limit is read by the general mode alone" <|
            \_ ->
                ( has "cseMin=" (with (\cse -> { cse | minCost = 9 }))
                , has "cseMin=9" (with (\cse -> { cse | enabled = True, minCost = 9 }))
                )
                    |> Expect.equal ( False, True )
        ]
