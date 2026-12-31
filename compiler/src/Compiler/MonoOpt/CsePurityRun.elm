module Compiler.MonoOpt.CsePurityRun exposing (Oracle, analyze)

{-| Finds the specializations of a whole program equal calls of which may be merged, from what
`Compiler.MonoOpt.CsePurity.factsOf` says of each.

A spec with a body starts as safe if the body
mentions no `Debug` kernel, and the global specs the body mentions, called or
not, are its callees. `analyze` then repeatedly marks unsafe any spec with an
unsafe callee, until nothing changes. Unsafety travels from callee to caller,
and a spec only ever moves from safe to unsafe, so this terminates.

`analyze` does not read the graph's `callEdges`, `specHasEffects` or `specValueUsed`.

@docs Oracle, analyze

-}

import Array
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.MonoOpt.CsePurity as CsePurity
import Data.BitSet as BitSet exposing (BitSet)
import Dict exposing (Dict)


{-| The answers `analyze` computes for one graph: two sets of spec ids, for two
different questions.

A spec in `safeSpecs` is one in which no `Debug` kernel was found, directly or
through the global specs it mentions. Constructor and enumeration specs are in
the set. It is not proof that a call reaches no `Debug` kernel: the captured
expressions of a closure are not looked at, and neither is a function the spec
gets as an argument or reads out of a value.

`mergeableSpecs` holds the specs two structurally equal calls of which may
become one value. It is computed in the same way but leaves out constructor
and enumeration specs, and so also the specs found to mention one, directly or
through other specs. For constructors the reason is that one value can be told
from two: a value that holds a `NaN` can compare equal to itself, and two built
separately need not. Values built by a tuple, record or list expression are not left out.

A spec id absent from a set is unsafe for that question. The id of a `MonoExtern`
or `MonoManagerLeaf` spec is in neither, nor is that of a spec found to mention
one. `safeSpecCount` is the number of specs in `safeSpecs`.

-}
type alias Oracle =
    { safeSpecs : Reads.SpecSet
    , safeSpecCount : Int
    , mergeableSpecs : Reads.SpecSet
    }


{-| What the walk over the nodes has found so far: the specs that start in `safeSpecs` and those that start in
`mergeableSpecs`, and the specs that each body mentions.
-}
type alias Seeds =
    { safe : BitSet
    , mergeable : BitSet
    , callees : Dict Mono.SpecId (List Mono.SpecId)
    }


{-| Builds the `Oracle` for a graph, of which `loaded` is loaded. Whether a specialization is in one of the sets depends on all
that it leads to, so of a part of a program nothing is known.

A spec with a body starts in both sets when its body mentions no `Debug`
kernel, not counting the expressions its closures capture. A constructor or
enumeration spec starts in `safeSpecs` only. Any other spec, and an empty slot in
the graph, starts in neither. Each set is then reduced separately: a spec with a
body is removed when a spec its body mentions, again not counting captures, is
absent, until a full pass removes nothing.

-}
analyze : Reads.Loaded -> Mono.MonoGraph -> Oracle
analyze loaded (Mono.MonoGraph g) =
    let
        noSpecs : BitSet
        noSpecs =
            BitSet.fromSize (Array.length g.nodes)

        addNode : Maybe Mono.MonoNode -> ( Mono.SpecId, Seeds ) -> ( Mono.SpecId, Seeds )
        addNode maybeNode ( sid, seeds ) =
            ( sid + 1
            , case Maybe.map CsePurity.factsOf maybeNode of
                Just (CsePurity.Computes direct callees) ->
                    { safe = insertIf direct sid seeds.safe
                    , mergeable = insertIf direct sid seeds.mergeable
                    , callees = Dict.insert sid callees seeds.callees
                    }

                Just CsePurity.Constructs ->
                    { seeds | safe = BitSet.insert sid seeds.safe }

                Just CsePurity.Unknown ->
                    seeds

                Nothing ->
                    seeds
            )

        ( _, found ) =
            Array.foldl addNode ( 0, { safe = noSpecs, mergeable = noSpecs, callees = Dict.empty } ) g.nodes

        safe : BitSet
        safe =
            settle found.callees found.safe
    in
    { safeSpecs = Reads.setFromAll (Reads.wholeOnly loaded) "free of Debug" safe
    , safeSpecCount = BitSet.count safe
    , mergeableSpecs = Reads.setFromAll (Reads.wholeOnly loaded) "mergeable" (settle found.callees found.mergeable)
    }


{-| Returns `safe` without the specs that mention one outside it, directly or through others.
-}
settle : Dict Mono.SpecId (List Mono.SpecId) -> BitSet -> BitSet
settle calleesOf safe =
    let
        ( next, changed ) =
            Dict.foldl
                (\sid callees ( acc, dirty ) ->
                    if BitSet.member sid acc && List.any (\c -> not (BitSet.member c acc)) callees then
                        ( BitSet.remove sid acc, True )

                    else
                        ( acc, dirty )
                )
                ( safe, False )
                calleesOf
    in
    if changed then
        settle calleesOf next

    else
        next


{-| Returns `set` with `sid` added when `cond` is `True`, and `set` unchanged
otherwise.
-}
insertIf : Bool -> Mono.SpecId -> BitSet -> BitSet
insertIf cond sid set =
    if cond then
        BitSet.insert sid set

    else
        set
