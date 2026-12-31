module Compiler.MonoOpt.Representation exposing (run, runNullable)

{-| Applies two changes to how custom types are represented, erasure and nullable
types, so that they share one walk over the expressions of a node instead of
taking one each.

_Erasure_ (`Compiler.MonoOpt.EraseWrappers`) replaces a type that only wraps
another by the type inside. A _nullable_ type
(`Compiler.MonoOpt.NullableMaybe`) stores the field of one constructor in place
of an object, and stands for the other constructor with a constant word. Those
two modules decide which types change and supply the rewrite of an expression;
the decisions are made before `run` and passed to it.

@docs run, runNullable

-}

import Compiler.IR.Mono as Mono
import Compiler.MonoOpt.EachNode as EachNode
import Compiler.MonoOpt.EraseWrappers as EraseWrappers
import Compiler.MonoOpt.EraseWrappersRun as EraseWrappersRun
import Compiler.MonoOpt.KernelVisible as KernelVisible
import Compiler.MonoOpt.NullableMaybe as NullableMaybe


{-| Applies the erasure `plan` and, if there is one, the nullable `choice` to
`graph`. Returns the new graph with the statistics of the erasure and, when there
was a choice, those of the choice.

The choice must have been made on the constructors as they are after the
erasure (`plan.ctorShapes`). The chosen types are recorded in the graph's
representation information, where code generation finds them.

-}
run : EraseWrappers.Plan -> Maybe NullableMaybe.Choice -> Mono.MonoGraph -> ( Mono.MonoGraph, EraseWrappers.EraseStats, Maybe NullableMaybe.NullStats )
run plan choice graph =
    let
        nullable =
            Maybe.map .nullable choice |> Maybe.withDefault Mono.layoutMapEmpty

        ( erased, eraseStats, testsRewritten ) =
            if EraseWrappers.erasableIsEmpty plan.erasable && Mono.layoutMapIsEmpty nullable then
                ( graph, EraseWrappers.choiceStats plan.choice, 0 )

            else
                let
                    rewritten : EraseWrappersRun.Rewritten Int
                    rewritten =
                        EraseWrappersRun.rewriteNodes plan
                            (NullableMaybe.touchesNode nullable)
                            (NullableMaybe.rewriteStep (EraseWrappers.eraseType plan.erasable) nullable)
                            0
                            graph

                    ( graph1, stats1 ) =
                        EraseWrappersRun.finish plan rewritten graph
                in
                ( graph1, stats1, rewritten.end.extra )
    in
    case choice of
        Just c ->
            let
                stats =
                    c.stats
            in
            ( recordNullable c erased, eraseStats, Just { stats | testsRewritten = testsRewritten } )

        Nothing ->
            ( erased, eraseStats, Nothing )


{-| Chooses the nullable types of a graph, as `NullableMaybe.choose` does, records them in it,
and rewrites its decision trees, as `NullableMaybe.rewriteStep` does. Nothing is erased.

The expressions that build a value or read its payload are left as they are. They
take the nullable form in code generation, from the graph's `repr.nullable`. The
types in `kv` must be written as this graph has them.

-}
runNullable : { userTypes : Bool } -> KernelVisible.KvSet -> Mono.MonoGraph -> ( Mono.MonoGraph, NullableMaybe.NullStats )
runNullable opts kv ((Mono.MonoGraph g) as graph) =
    let
        choice : NullableMaybe.Choice
        choice =
            NullableMaybe.choose opts kv g.ctorShapes

        stats : NullableMaybe.NullStats
        stats =
            choice.stats

        ( graph1, testsRewritten ) =
            if Mono.layoutMapIsEmpty choice.nullable then
                ( graph, 0 )

            else
                EachNode.mapAccum (NullableMaybe.rewriteNode choice.nullable) 0 graph
    in
    ( recordNullable choice graph1, { stats | testsRewritten = testsRewritten } )


{-| Records the chosen nullable types in the graph's `repr.nullable`, which code
generation reads, in place of what was there.
-}
recordNullable : NullableMaybe.Choice -> Mono.MonoGraph -> Mono.MonoGraph
recordNullable choice (Mono.MonoGraph g) =
    let
        repr : Mono.ReprInfo
        repr =
            g.repr
    in
    Mono.MonoGraph { g | repr = { repr | nullable = NullableMaybe.chosenInfos choice } }
