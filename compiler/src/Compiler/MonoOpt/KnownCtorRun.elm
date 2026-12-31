module Compiler.MonoOpt.KnownCtorRun exposing (constructorsOf, run)

{-| Runs `Compiler.MonoOpt.KnownCtorCase`, which folds a `case` on a value built just above it, over a
whole program: makes the table of the constructors from all nodes, and rewrites each node with it.

@docs constructorsOf, run

-}

import Array
import Compiler.Facts.GivenRows as GivenRows
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.MonoOpt.EachNode as EachNode
import Compiler.MonoOpt.KnownCtorCase as KnownCtorCase


{-| Returns which constructor each specialization is, for those that are one. `loaded` is what is loaded of the graph.
-}
constructorsOf : Reads.Loaded -> Mono.MonoGraph -> Reads.SpecTable KnownCtorCase.KnownCtor
constructorsOf loaded (Mono.MonoGraph { nodes }) =
    Reads.fromAll loaded "known constructor" (Array.map (Maybe.andThen KnownCtorCase.knownCtorOf) nodes)


{-| Counts the sites in the graph, and with `fold` folds those it can. Without `fold` the graph
is returned unchanged. With it, `callEdges` are computed again from the new nodes. The nodes are
kept even when nothing was folded: the walk can have rewritten one in another way, and whether some
other definition had a site must not decide about that.

The constructors are taken from the rows, if there are any. The bodies of ports are not looked at. The counts with and without `fold` can differ, because a site
inside a branch that a fold discards is not met.

-}
run : Maybe GivenRows.Rows -> { fold : Bool } -> Mono.MonoGraph -> ( Mono.MonoGraph, KnownCtorCase.Stats )
run rows opts ((Mono.MonoGraph g) as graph) =
    let
        env0 =
            { ctors = GivenRows.tableOf (Reads.loadedOf graph) "known constructor" (\() -> Array.map (Maybe.andThen KnownCtorCase.knownCtorOf) g.nodes) .constructors rows, fold = opts.fold }

        ( Mono.MonoGraph g1, stats ) =
            EachNode.foldNoted (\_ node st -> KnownCtorCase.rewriteNode env0 node st) KnownCtorCase.emptyStats graph
    in
    if opts.fold then
        ( Mono.MonoGraph { g1 | callEdges = Traverse.collectSpecEdges g1.nodes }, stats )

    else
        ( Mono.MonoGraph { g1 | nodes = g.nodes }, stats )
