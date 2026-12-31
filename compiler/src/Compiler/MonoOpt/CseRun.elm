module Compiler.MonoOpt.CseRun exposing (run)

{-| Runs the merging of equal calls (`Compiler.MonoOpt.Cse`) on a whole program.

@docs run

-}

import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.MonoOpt.Cse as Cse
import Compiler.MonoOpt.CsePurityRun as CsePurityRun
import Compiler.MonoOpt.EachNode as EachNode


{-| Returns the graph with each node rewritten by `Cse.rewriteNode`, and the counters.
-}
run : Cse.Config -> Mono.MonoGraph -> ( Mono.MonoGraph, Cse.Stats )
run cfg graph =
    let
        mergeable : Reads.SpecSet
        mergeable =
            case cfg.mode of
                Cse.General ->
                    (CsePurityRun.analyze (Reads.loadedOf graph) graph).mergeableSpecs

                Cse.HashOnly ->
                    -- That mode never asks. Nothing says that no call may be merged.
                    Reads.setNoneLoaded "mergeable"
    in
    EachNode.mapAccum
        (\node stats -> Reads.everythingLoaded (Cse.rewriteNode mergeable cfg node stats))
        Cse.emptyStats
        graph
