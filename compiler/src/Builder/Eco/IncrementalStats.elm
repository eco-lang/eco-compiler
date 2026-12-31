module Builder.Eco.IncrementalStats exposing (EndedAt(..), Stats, line)

{-| The line that `--stats` prints about what a build of MLIR reused of the build before
it. Scripts read it, among them `test/scripts/check-small-edits.py` and
`test/scripts/check-end-early.py`:

    INCREMENTAL-STATS endedAt=check1 fallback=none modulesCompiled=1 ...

It has a word for each fact, always the same ones, in no fixed order. Only a build that
succeeds prints it.

@docs EndedAt, Stats, line

-}

import Compiler.GenerateMlir.Backend as MLIR
import Compiler.Monomorphize.Solver.SpecState as SpecState


{-| Where a build stopped because nothing had changed (`Compiler.Pipeline.KeptOutput`),
if it did.
-}
type EndedAt
    = NotEarly
    | Check1
    | Check2


{-| The facts of the line.

`fallback` is one word for why a build that could have ended early or taken stored
state did not, and `Nothing` when it had the choice. A build that goes on because its
program is another one has no such reason.

`modulesCompiled` counts the project's modules that were compiled in this build, and
`modulesDecoded` those whose typed graph was loaded. `unitsReplayed` and `unitsBuilt` are
the output units taken from the fragment cache and those generated although it was on.
`descriptorPool` is what came of looking all type descriptors up under one key. `work` is what
the monomorphizer did for single specializations after its work loop.

-}
type alias Stats =
    { endedAt : EndedAt
    , fallback : Maybe String
    , modulesCompiled : Int
    , modulesDecoded : Int
    , unitsReplayed : Int
    , unitsBuilt : Int
    , descriptorPool : MLIR.PoolLookup
    , work : SpecState.Work
    }


{-| Returns the line, without a line break.
-}
line : Stats -> String
line stats =
    "INCREMENTAL-STATS "
        ++ String.join " "
            [ "endedAt="
                ++ (case stats.endedAt of
                        NotEarly ->
                            "none"

                        Check1 ->
                            "check1"

                        Check2 ->
                            "check2"
                   )
            , "fallback=" ++ Maybe.withDefault "none" stats.fallback
            , "modulesCompiled=" ++ String.fromInt stats.modulesCompiled
            , "modulesDecoded=" ++ String.fromInt stats.modulesDecoded
            , "rowsSettled=" ++ String.fromInt stats.work.rowsSettled
            , "namesMade=" ++ String.fromInt stats.work.namesMade
            , "nodesClosed=" ++ String.fromInt stats.work.nodesClosed
            , "unitsReplayed=" ++ String.fromInt stats.unitsReplayed
            , "unitsBuilt=" ++ String.fromInt stats.unitsBuilt
            , "descriptorPool="
                ++ (case stats.descriptorPool of
                        MLIR.PoolNotAsked ->
                            "none"

                        MLIR.PoolHit ->
                            "hit"

                        MLIR.PoolMiss ->
                            "miss"
                   )
            ]
