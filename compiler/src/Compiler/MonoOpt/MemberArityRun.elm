module Compiler.MonoOpt.MemberArityRun exposing (memberArities, sourcesOf)

{-| Finds the arities of the members of lambda sets (`Compiler.MonoOpt.MemberArity`) in a whole program.

@docs memberArities, sourcesOf

-}

import Array exposing (Array)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Facts.GivenRows as GivenRows
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Mono.Registry as Registry
import Compiler.MonoOpt.MemberArity as MemberArity
import Dict exposing (Dict)
import Set exposing (Set)


{-| Returns what is known of the arity of each member in the graph.

`Mono.clearLssTables` can empty `lssMemberOrigins`, so the graph must be read
before that. What a node says of its closures and its own arity is taken from the rows, if there are any.

-}
memberArities : Maybe GivenRows.Rows -> Mono.MonoGraph -> Reads.MemberTable MemberArity.MemberArity
memberArities rows ((Mono.MonoGraph mono) as graph) =
    let
        ( closures, globals ) =
            byMemberAndGlobal (GivenRows.rowsOf (\() -> factsOf graph) .arities rows) graph

        -- What a node shows of its own arity is known of every specialization, and the closures only of those whose rows were read.
        whole : Reads.Loaded
        whole =
            GivenRows.wholeOf rows graph
    in
    -- Beside rows of a part of the program the calls of few nodes ask, so the answer for a member is found when it is asked for.
    (if GivenRows.isMixed rows then
        MemberArity.aritiesWhenAsked

     else
        MemberArity.arities
    )
        { closures = GivenRows.membersTable rows graph "closures" (\() -> closures)
        , origins = Reads.membersFromAll whole "origins" mono.lssMemberOrigins
        , globals = Reads.globalsFromAll whole "globals" globals
        }


{-| Returns what the arities of members are made from, for a graph of which `loaded` is loaded.
-}
sourcesOf : Reads.Loaded -> Mono.MonoGraph -> MemberArity.Sources
sourcesOf loaded graph =
    sourcesFrom (factsOf graph) loaded graph


factsOf : Mono.MonoGraph -> Array (Maybe MemberArity.Facts)
factsOf (Mono.MonoGraph { nodes }) =
    Array.map (Maybe.map MemberArity.factsOfNode) nodes


sourcesFrom : Array (Maybe MemberArity.Facts) -> Reads.Loaded -> Mono.MonoGraph -> MemberArity.Sources
sourcesFrom rows loaded ((Mono.MonoGraph mono) as graph) =
    let
        ( closures, globals ) =
            byMemberAndGlobal rows graph
    in
    { closures = Reads.membersFromAll loaded "closures" closures
    , origins = Reads.membersFromAll loaded "origins" mono.lssMemberOrigins
    , globals = Reads.globalsFromAll loaded "globals" globals
    }


{-| Returns the numbers of parameters of the closures that carry each member, and the arities that the specializations of each global show, from the facts of the
nodes by SpecId.
-}
byMemberAndGlobal : Array (Maybe MemberArity.Facts) -> Mono.MonoGraph -> ( Dict Int (Set Int), Dict ( String, String ) (List (Result String Int)) )
byMemberAndGlobal rows (Mono.MonoGraph mono) =
    let
        addClosure : ( Int, Int ) -> Dict Int (Set Int) -> Dict Int (Set Int)
        addClosure ( member, params ) =
            Dict.update member (Maybe.withDefault Set.empty >> Set.insert params >> Just)

        ( closures, globals, _ ) =
            Array.foldl
                (\maybeFacts ( byMember, byGlobal, specId ) ->
                    case maybeFacts of
                        Just facts ->
                            ( List.foldl addClosure byMember facts.closures
                            , case Registry.globalAt specId mono.registry of
                                Just (Mono.Global home name) ->
                                    Dict.update ( ModuleName.toComparableCanonical home, name )
                                        (\old -> Just (facts.own :: Maybe.withDefault [] old))
                                        byGlobal

                                _ ->
                                    byGlobal
                            , specId + 1
                            )

                        Nothing ->
                            ( byMember, byGlobal, specId + 1 )
                )
                ( Dict.empty, Dict.empty, 0 )
                rows
    in
    ( closures, globals )
