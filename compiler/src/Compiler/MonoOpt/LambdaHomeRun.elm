module Compiler.MonoOpt.LambdaHomeRun exposing (settle, standardSymbol, check, keysOf)

{-| A lambda is written in one definition, but the inliner copies it, with the body it
is in, into other specializations. Every copy keeps the lambda's member, so a call that
can only reach that member has several functions to choose from. Which copies there are
depends on the whole program, and a choice between them would let an edit anywhere change
the code of the call.

The _home_ of a lambda is the one specialization whose copy such calls name. Any copy can
stand for any other, as they all capture the same values in the same order (invariant
LSS\_047). This module gives each lambda a home, or none, by what its member's key and the
declared type of its definition say, and never by what else is in the program:

  - _Proven_: the specialization whose own source holds the lambda, when the key shows that
    there can be no other. Specializations of one definition that differ only in lambda sets
    share the members of its lambdas. So each set in the specialization's type must be one
    that the key has too. It has the sets of the values the lambda captures. In

        map f xs =
            foldr (\x acc -> f x :: acc) [] xs

    the lambda captures `f`, and there can be no two versions of `map` for the same `f`: the
    declared type `(a -> b) -> List a -> List b` says that every set in the type of `xs` is one
    in that of `f` as well.

  - _Standard_: a specialization made here for the lambda alone, when there can be other
    homes but the key says all that the lambda's code depends on
    (`Compiler.Monomorphize.LambdaFacts.markComplete`). In

        twice g n =
            loop (\x -> x + n) (g n)

    there is a version of `twice` for each `g`, but the lambda is the same in all. The new
    specialization takes the captured values and returns the closure. It is named from the
    key, so every program that needs it makes the same one, and it belongs to the module that
    the key says (`LambdaFacts.unitModules`). The prune after inlining drops
    it again if no call names it (`Compiler.MonoOpt.AbiCloning.calledHomes`).

  - _Without_ a home: anything else. A call of such a lambda stays an ordinary closure call.
    So does one of a lambda of which a specialization's own source gives two closures. A local
    function has a copy for each type it is used at, and the copies past a number of them share
    the members of their lambdas (`Compiler.Monomorphize.Solver.Engine.localInstanceTagFor`).
    Such closures differ, and nothing says which of them a call means.

That a lambda has two closures does not depend on the rest of the program either. Its member's
key has the type of the specialization without the lambda sets, and the mark of the copy, and
the copies of a local function are one for each type without its sets. So all specializations
with the member have the same copies.

What a node says of its lambdas is found for each node alone (`Compiler.MonoOpt.LambdaHome`). What is done here is
to put that together, since a lambda gets one home for the program, and to number the new specializations.

@docs settle, standardSymbol, check, keysOf

-}

import Array exposing (Array)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Facts.GivenRows as GivenRows
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Loaded as Loaded
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.MonoOpt.AbiCloningRun as AbiCloningRun
import Compiler.MonoOpt.EachNode as EachNode
import Compiler.MonoOpt.Instances as Instances
import Compiler.MonoOpt.LambdaHome as LambdaHome
import Compiler.Monomorphize.LambdaFacts as LambdaFacts
import Dict exposing (Dict)
import Set
import System.Crash exposing (crash)



-- ====== LAMBDAS ======


{-| A lambda with a member: the specializations that hold it, the last
first, the verdict for all of them, and its closure in the first of them. `held` is `Nothing` when the node of that first one is not
loaded, which can only be in a build that has a part of the program beside rows of the others.
-}
type alias Lambda =
    { held : Maybe LambdaHome.Held
    , verdict : LambdaHome.Verdict
    , holders : List Mono.SpecId
    }


{-| Returns the tables of what the keys of the members and the types of the specializations say. `loaded` is what is loaded of what the
monomorphizer says of the whole program (`Reads.tablesOf`).
-}
keysOf : Reads.Loaded -> Mono.MonoGraph -> LambdaHome.Keys
keysOf loaded (Mono.MonoGraph graph) =
    let
        facts : Mono.LambdaFacts
        facts =
            graph.lambdaFacts
    in
    { homeTypes = Reads.fromSome loaded "home type" (\specId -> Dict.get specId facts.homeTypes)
    , signatures = Reads.membersFromAll loaded "signatures" facts.signatures
    , complete = Reads.membersFromAll loaded "complete" (Dict.fromList (List.map (\member -> ( member, () )) (Set.toList facts.complete)))
    }


{-| Returns the lambdas of a graph in which nothing has been inlined yet, by member, and the graph, in which is written down what was not loaded
of a part of a program.

Closures of one member in several specializations get one verdict from the member's key, but for
what the names of the parameters can hide. Where two differ, the more cautious one holds for both.

With rows beside a part of the program, a specialization that is not the build's own holds what its row says, also when its node is loaded.

-}
lambdas : Maybe GivenRows.Rows -> Mono.MonoGraph -> ( Dict Int Lambda, Mono.MonoGraph )
lambdas maybeRows ((Mono.MonoGraph graph) as given) =
    let
        keys : LambdaHome.Keys
        keys =
            keysOf (Reads.tablesOf given) given

        mixed : Bool
        mixed =
            GivenRows.isMixed maybeRows

        verdictsOf : Mono.SpecId -> List ( Int, LambdaHome.Verdict )
        verdictsOf specId =
            Maybe.withDefault [] (Maybe.andThen (\rows -> Maybe.andThen identity (Array.get specId rows.verdicts)) maybeRows)

        settledBy : Mono.SpecId -> List LambdaHome.Held -> List LambdaHome.Held
        settledBy specId held =
            if maybeRows /= Nothing && not (mixed && GivenRows.isOwn maybeRows specId) then
                withVerdicts (verdictsOf specId) held

            else
                held

        ofNode : Mono.SpecId -> Mono.MonoNode -> Dict Int Lambda -> Reads.Noted ( Mono.MonoNode, Dict Int Lambda )
        ofNode specId node acc =
            LambdaHome.heldBy keys specId node
                |> Reads.map (\held -> ( node, List.foldl (\lambda -> addHolder specId lambda.member lambda.verdict (Just lambda)) acc (settledBy specId held) ))

        ( after, ofLoaded ) =
            EachNode.foldNoted ofNode Dict.empty given

        -- The holders that have no node here, from their rows. They come in between the others, so the lists are put in order again.
        ofOthers : Dict Int Lambda
        ofOthers =
            Array.foldl
                (\maybeNode ( specId, acc ) ->
                    ( specId + 1
                    , if maybeNode == Nothing && not (GivenRows.isOwn maybeRows specId) then
                        List.foldl (\( member, verdict ) -> addHolder specId member verdict Nothing) acc (verdictsOf specId)

                      else
                        acc
                    )
                )
                ( 0, ofLoaded )
                graph.nodes
                |> Tuple.second
                |> Dict.map (\_ lambda -> inOrder graph.nodes lambda)
    in
    if mixed then
        ( ofOthers, after )

    else
        ( ofLoaded, after )


{-| Puts the holders of a lambda in order, the last first, and keeps its closure only if it is that of the first holder: the node of that one is loaded.
-}
inOrder : Array (Maybe Mono.MonoNode) -> Lambda -> Lambda
inOrder nodes lambda =
    let
        holders : List Mono.SpecId
        holders =
            List.sortBy negate lambda.holders
    in
    { lambda
        | holders = holders
        , held =
            case List.reverse holders of
                first :: _ ->
                    if (Array.get first nodes |> Maybe.andThen identity) /= Nothing then
                        lambda.held

                    else
                        Nothing

                [] ->
                    Nothing
    }


{-| Returns the lambdas that have a verdict, with this one.
-}
withVerdicts : List ( Int, LambdaHome.Verdict ) -> List LambdaHome.Held -> List LambdaHome.Held
withVerdicts verdicts held =
    let
        byMember : Dict Int LambdaHome.Verdict
        byMember =
            Dict.fromList verdicts
    in
    List.filterMap (\lambda -> Maybe.map (\verdict -> { lambda | verdict = verdict }) (Dict.get lambda.member byMember)) held


{-| Adds a specialization, which comes after those added before, to the holders of a lambda. `held` is the closure in it, if its node is loaded.
-}
addHolder : Mono.SpecId -> Int -> LambdaHome.Verdict -> Maybe LambdaHome.Held -> Dict Int Lambda -> Dict Int Lambda
addHolder specId member verdict held acc =
    Dict.insert member
        (case Dict.get member acc of
            Just found ->
                { found | verdict = LambdaHome.moreCautious verdict found.verdict, holders = specId :: found.holders }

            Nothing ->
                { held = held, verdict = verdict, holders = [ specId ] }
        )
        acc



-- ====== HOMES ======


{-| Returns the graph with the standard specializations added, and the home of each lambda that has
one, by member. The graph must be one in which nothing has been inlined yet.

The new specializations come after those of the graph, in the order of their members. The graph's own
nodes are not changed. With rows, how a lambda gets its home is taken from them.

With rows beside a part of the program, a standard specialization that the earlier build had keeps the number that the rows name it by
(`GivenRows.idOf`). It is made when the first holder of its lambda is loaded. When that is not loaded, the home is still known if the specialization is not
the build's own, and else the graph says that the holder is missing (`Reads.missedOf`).

-}
settle : Maybe GivenRows.Rows -> Mono.MonoGraph -> ( Mono.MonoGraph, Dict Int Mono.SpecId )
settle rows given0 =
    let
        ( found, (Mono.MonoGraph graph) as given ) =
            lambdas rows given0

        registry : Mono.SpecializationRegistry
        registry =
            graph.registry

        result : Added
        result =
            Dict.foldl (addHome rows graph.lambdaFacts graph.lssMemberHashes registry)
                { nodes = graph.nodes
                , reverseMapping = registry.reverseMapping
                , symbols = registry.symbols
                , unitModules = registry.unitModules
                , nextLambdaIndex = graph.nextLambdaIndex
                , homes = Dict.empty
                , loaded = graph.loaded
                }
                found

        nextId : Int
        nextId =
            Array.length result.nodes
    in
    ( Mono.MonoGraph
        { graph
            | nodes = result.nodes
            , loaded = result.loaded
            , nextLambdaIndex = result.nextLambdaIndex
            , registry = { registry | nextId = nextId, reverseMapping = result.reverseMapping, symbols = result.symbols, unitModules = result.unitModules }
            , callEdges = Array.append graph.callEdges (Array.repeat (nextId - Array.length graph.callEdges) Nothing)
        }
    , result.homes
    )


{-| What `settle` has made so far.
-}
type alias Added =
    { nodes : Array (Maybe Mono.MonoNode)
    , reverseMapping : Array (Maybe ( Mono.Global, Mono.MonoType ))
    , symbols : Array String
    , unitModules : Dict Mono.SpecId ModuleName.Canonical
    , nextLambdaIndex : Int
    , homes : Dict Int Mono.SpecId
    , loaded : Loaded.Loaded
    }


{-| Gives a lambda its home, if it has one, and makes its standard specialization, if it needs one.
-}
addHome : Maybe GivenRows.Rows -> Mono.LambdaFacts -> Dict Int Int -> Mono.SpecializationRegistry -> Int -> Lambda -> Added -> Added
addHome rows facts hashes registry member lambda acc =
    case ( lambda.verdict, lambda.holders ) of
        ( LambdaHome.Proven, [ home ] ) ->
            { acc | homes = Dict.insert member home acc.homes }

        ( LambdaHome.Standard, holder :: _ ) ->
            case Registry.globalAt holder registry of
                Just (Mono.Global home name) ->
                    let
                        global : Mono.Global
                        global =
                            standardGlobal home name

                        -- A standard specialization has a symbol only with stable names, and only then are there hashes of members (`addStandard`).
                        kept : Maybe Mono.SpecId
                        kept =
                            case rows of
                                Nothing ->
                                    Nothing

                                Just _ ->
                                    if Array.isEmpty acc.symbols then
                                        Nothing

                                    else
                                        GivenRows.idOf rows (StableNames.specSymbol global (hashOf hashes member))
                    in
                    case ( lambda.held, kept ) of
                        ( Just held, _ ) ->
                            addStandard hashes (Dict.get member facts.unitModules) member global held kept acc

                        ( Nothing, Just specId ) ->
                            if GivenRows.isOwn rows specId then
                                { acc | loaded = Loaded.withMissed (missing lambda) acc.loaded }

                            else
                                { acc | homes = Dict.insert member specId acc.homes }

                        ( Nothing, Nothing ) ->
                            { acc | loaded = Loaded.withMissed (missing lambda) acc.loaded }

                _ ->
                    acc

        _ ->
            -- Two holders of a proven lambda are a fault that `check` reports. Without a home the
            -- program is still right.
            acc


{-| Says that the first holder of a lambda is to be loaded.
-}
missing : Lambda -> List Loaded.Missed
missing lambda =
    case List.reverse lambda.holders of
        first :: _ ->
            [ Loaded.MissedSpec "lambda holder" first ]

        [] ->
            []


standardGlobal : ModuleName.Canonical -> String -> Mono.Global
standardGlobal home name =
    Mono.Global home (name ++ "_std")


{-| Returns the symbol of the standard specialization of a lambda, if it has one, given a global that holds the lambda and the hash of its member.
-}
standardSymbol : Mono.Global -> Int -> String
standardSymbol holder hash =
    case holder of
        Mono.Global home name ->
            StableNames.specSymbol (standardGlobal home name) hash

        Mono.Accessor _ ->
            ""


{-| Adds the standard specialization of a lambda (`LambdaHome.standard`), with the name `global`. `unitModule` is the
module it belongs to, if that is not the one of `global`. `kept` is the number that it has already, if it has one.
-}
addStandard : Dict Int Int -> Maybe ModuleName.Canonical -> Int -> Mono.Global -> LambdaHome.Held -> Maybe Mono.SpecId -> Added -> Added
addStandard hashes unitModule member global held kept acc =
    let
        specId : Mono.SpecId
        specId =
            Maybe.withDefault (Array.length acc.nodes) kept

        ( node, tipe, nextLambdaIndex ) =
            LambdaHome.standard held acc.nextLambdaIndex

        put : a -> Array a -> Array a
        put entry entries =
            if specId < Array.length entries then
                Array.set specId entry entries

            else
                Array.push entry entries
    in
    { nodes = put (Just node) acc.nodes
    , reverseMapping = put (Just ( global, tipe )) acc.reverseMapping
    , symbols =
        if Array.isEmpty acc.symbols then
            acc.symbols

        else
            StableNames.setSymbol specId (StableNames.specSymbol global (hashOf hashes member)) acc.symbols
    , unitModules =
        case unitModule of
            Just home ->
                Dict.insert specId home acc.unitModules

            Nothing ->
                acc.unitModules
    , nextLambdaIndex = nextLambdaIndex
    , homes = Dict.insert member specId acc.homes
    , loaded = Loaded.with specId acc.loaded
    }


{-| Returns the hash of a member's key, from which a standard specialization has its name. The
member's number would do for one program, but it is another in the next.
-}
hashOf : Dict Int Int -> Int -> Int
hashOf hashes member =
    case Dict.get member hashes of
        Just hash ->
            hash

        Nothing ->
            crash ("Compiler.MonoOpt.LambdaHomeRun.hashOf: member " ++ String.fromInt member ++ " has no hash")



-- ====== CHECK ======


{-| Returns a message for each lambda whose verdict the graph disproves: one with a proven home that
two specializations hold, and one that gets a home although two of its closures differ, in one
specialization or in two. The graph must be as the monomorphizer returned it.
-}
check : Mono.MonoGraph -> List String
check monoGraph =
    let
        ((Mono.MonoGraph graph) as given) =
            LambdaFacts.markComplete monoGraph

        names : Instances.Names
        names =
            AbiCloningRun.namesOf (Reads.loadedOf given) given

        specText : Mono.SpecId -> String
        specText specId =
            Reads.everythingLoaded (Instances.specText names specId)

        memberText : Int -> String
        memberText member =
            Reads.everythingLoaded (Instances.memberText names member)

        heldBy : Lambda -> String
        heldBy lambda =
            String.join " and " (List.map specText (List.reverse lambda.holders))

        -- The lambda in one of its holders, as text and types without the numbers of this build.
        prints : Int -> Mono.SpecId -> List Instances.Fingerprint
        prints member holder =
            case Array.get holder graph.nodes |> Maybe.andThen identity of
                Just node ->
                    Instances.rowsOfNode names holder node
                        |> List.filter (\row -> row.member == member && not row.adopted)
                        |> List.map (\row -> Reads.everythingLoaded (row.instance.print ()))

                Nothing ->
                    []

        fault : ( Int, Lambda ) -> Maybe String
        fault ( member, lambda ) =
            case ( lambda.verdict, lambda.holders ) of
                ( LambdaHome.Proven, _ :: _ :: _ ) ->
                    Just ("lambda " ++ memberText member ++ " is proven to have one home, but is in " ++ heldBy lambda)

                ( LambdaHome.Without, _ ) ->
                    Nothing

                _ ->
                    if allEqual (List.concatMap (prints member) lambda.holders) then
                        Nothing

                    else
                        Just ("lambda " ++ memberText member ++ " must be the same everywhere, but differs in " ++ heldBy lambda)
    in
    List.filterMap fault (Dict.toList (Tuple.first (lambdas Nothing given)))


allEqual : List a -> Bool
allEqual items =
    case items of
        first :: rest ->
            List.all ((==) first) rest

        [] ->
            True
