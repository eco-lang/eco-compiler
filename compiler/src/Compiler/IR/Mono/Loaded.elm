module Compiler.IR.Mono.Loaded exposing
    ( Loaded, everything, only, isLoaded, loadedSpecs
    , nodesOnly, tablesWhole, with
    , Missed(..), missed, withMissed
    )

{-| Says which specializations of a program a graph (`Compiler.IR.Mono.MonoGraph`) has nodes for. A graph without a node for a
specialization does not say by itself whether the program has none or the build has not loaded it. Only who puts a graph
together knows, so it is said there, once, and stays with the graph. The passes hand it on.

`everything` may only be used where a graph is made. `test/scripts/check-whole-program-reads.py` has the list of
the modules.

A graph with the nodes of a part of a program can still have all that the monomorphizer said of the whole program: the registry,
the constructors, the members of the lambda sets. `nodesOnly` says so, and `tablesWhole` asks. Such a graph also keeps what a pass asked
for and did not get (`Missed`), so that who runs the passes can load it and run them again.

@docs Loaded, everything, only, isLoaded, loadedSpecs
@docs nodesOnly, tablesWhole, with
@docs Missed, missed, withMissed

-}

import Data.BitSet as BitSet exposing (BitSet)


{-| Which specializations are loaded.
-}
type Loaded
    = Everything
    | Only BitSet
    | Nodes BitSet (List Missed)


{-| Something that a pass asked a table for and that was not loaded: the name of the table, and the specialization, the member of a lambda
set, the global or the closure that it asked for.
-}
type Missed
    = MissedSpec String Int
    | MissedMember String Int
    | MissedGlobal String ( String, String )
    | MissedLambda String Int


{-| The graph has the node of every specialization of the program.
-}
everything : Loaded
everything =
    Everything


{-| The graph has the nodes of these specializations, and the program may have more.
-}
only : BitSet -> Loaded
only =
    Only


{-| The graph has the nodes of these specializations only, and the program may have more. What the monomorphizer said of the whole program is all
there.
-}
nodesOnly : BitSet -> Loaded
nodesOnly specs =
    Nodes specs []


{-| Tells whether a specialization is loaded.
-}
isLoaded : Int -> Loaded -> Bool
isLoaded specId loaded =
    case loaded of
        Everything ->
            True

        Only specs ->
            BitSet.member specId specs

        Nodes specs _ ->
            BitSet.member specId specs


{-| Returns the specializations that are loaded, or `Nothing` for all.
-}
loadedSpecs : Loaded -> Maybe BitSet
loadedSpecs loaded =
    case loaded of
        Everything ->
            Nothing

        Only specs ->
            Just specs

        Nodes specs _ ->
            Just specs


{-| Tells whether the graph has all that the monomorphizer said of the whole program, whatever it has of the nodes.
-}
tablesWhole : Loaded -> Bool
tablesWhole loaded =
    case loaded of
        Everything ->
            True

        Only _ ->
            False

        Nodes _ _ ->
            True


{-| Adds a specialization that a pass has made a node for.
-}
with : Int -> Loaded -> Loaded
with specId loaded =
    case loaded of
        Everything ->
            Everything

        Only specs ->
            Only (BitSet.insertGrowing specId specs)

        Nodes specs asked ->
            Nodes (BitSet.insertGrowing specId specs) asked


{-| Returns what the passes asked for and did not get, the last first.
-}
missed : Loaded -> List Missed
missed loaded =
    case loaded of
        Nodes _ asked ->
            asked

        Everything ->
            []

        Only _ ->
            []


{-| Writes down more that a pass asked for and did not get. Only a graph made with `nodesOnly` keeps it.
-}
withMissed : List Missed -> Loaded -> Loaded
withMissed more loaded =
    case loaded of
        Nodes specs asked ->
            Nodes specs (more ++ asked)

        Everything ->
            Everything

        Only _ ->
            loaded
