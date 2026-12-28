module Compiler.MonoOpt.LambdaHome exposing (settle, check)

{-| A lambda is written in one definition, but the inliner copies it, with the body it
is in, into other specializations. Every copy keeps the lambda's member, so a call that
can only reach that member has several functions to choose from. Which copies there are
depends on the whole program, and a choice between them would let an edit anywhere change
the code of the call.

The _home_ of a lambda is the one specialization whose copy such calls name. Any copy can
stand for any other, as they all capture the same values in the same order (invariant
LSS_047). This module gives each lambda a home, or none, by what its member's key and the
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

@docs settle, check

-}

import Array exposing (Array)
import Compiler.Core.Name exposing (Name)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.MonoOpt.AbiCloning as AbiCloning
import Compiler.Monomorphize.LambdaFacts as LambdaFacts
import Dict exposing (Dict)
import Set exposing (Set)
import System.Crash exposing (crash)



-- ====== VERDICTS ======


{-| How a lambda gets its home, as the module docstring describes.
-}
type Verdict
    = Proven
    | Standard
    | Without


{-| A lambda with a member: how it gets its home, the specializations that hold it, the last
first, and its closure in the first of them.
-}
type alias Lambda =
    { verdict : Verdict
    , holders : List Mono.SpecId
    , info : Mono.ClosureInfo
    , body : Mono.MonoExpr
    , tipe : Mono.MonoType
    }


{-| Returns the lambdas of a graph in which nothing has been inlined yet, by member.

Closures of one member in several specializations get one verdict from the member's key, but for
what the names of the parameters can hide. Where two differ, the more cautious one holds for both. A
member with two closures in one specialization is without a home.

-}
lambdas : Mono.MonoGraph -> Dict Int Lambda
lambdas (Mono.MonoGraph graph) =
    let
        ofNode : Maybe Mono.MonoNode -> ( Mono.SpecId, Dict Int Lambda ) -> ( Mono.SpecId, Dict Int Lambda )
        ofNode maybeNode ( specId, acc ) =
            ( specId + 1
            , case Maybe.andThen LambdaFacts.bodyOf maybeNode of
                Just ( params, expr ) ->
                    Traverse.foldExprAccFirst (addClosure graph.lambdaFacts specId (isProven graph.lambdaFacts specId params)) acc expr

                Nothing ->
                    acc
            )
    in
    Array.foldl ofNode ( 0, Dict.empty ) graph.nodes
        |> Tuple.second


{-| Adds the expression to the lambdas when it is a closure with a member. `proven` tells of a
member whether the specialization is proven to be its only holder.
-}
addClosure : Mono.LambdaFacts -> Mono.SpecId -> (Int -> Bool) -> Dict Int Lambda -> Mono.MonoExpr -> Dict Int Lambda
addClosure facts specId proven acc expr =
    case expr of
        Mono.MonoClosure info body tipe ->
            case info.lssMember of
                Just member ->
                    let
                        verdict : Verdict
                        verdict =
                            if proven member then
                                Proven

                            else if Set.member member facts.complete then
                                Standard

                            else
                                Without
                    in
                    Dict.insert member
                        (case Dict.get member acc of
                            Just found ->
                                -- The nodes come in order, so a holder that was added before is the first.
                                if List.head found.holders == Just specId then
                                    { found | verdict = Without }

                                else
                                    { found | verdict = moreCautious verdict found.verdict, holders = specId :: found.holders }

                            Nothing ->
                                { verdict = verdict, holders = [ specId ], info = info, body = body, tipe = tipe }
                        )
                        acc

                Nothing ->
                    acc

        _ ->
            acc


moreCautious : Verdict -> Verdict -> Verdict
moreCautious a b =
    case ( a, b ) of
        ( Proven, _ ) ->
            b

        ( _, Proven ) ->
            a

        ( Standard, _ ) ->
            b

        ( Without, _ ) ->
            Without


{-| Tells whether a specialization, whose parameters have the names `params`, is the only one that
can hold the lambda of `member` in its source.

It is when each part of its type has no lambda set in it, or is the type of a parameter that the
member's key describes, or has only type variables for which such a parameter gives the types. That a
parameter is captured is not enough: a captured local function can be missing in the key.

-}
isProven : Mono.LambdaFacts -> Mono.SpecId -> List Name -> Int -> Bool
isProven facts specId params member =
    case Dict.get specId facts.homeTypes of
        Nothing ->
            True

        Just Mono.Unfixed ->
            False

        Just (Mono.Parts parts) ->
            let
                described : List Name
                described =
                    namesInKey facts member

                -- The result, and what comes after the parameters by name, has no name.
                paired : List ( Bool, Mono.TypePart )
                paired =
                    List.map2 Tuple.pair
                        (List.map (\name -> List.member name described) params ++ List.repeat (List.length parts) False)
                        parts

                known : Set Int
                known =
                    List.foldl
                        (\( isDescribed, part ) acc ->
                            if isDescribed then
                                Set.union part.vars acc

                            else
                                acc
                        )
                        Set.empty
                        paired
            in
            List.all
                (\( isDescribed, part ) ->
                    not part.arrow || isDescribed || (not part.declaredArrow && Set.isEmpty (Set.diff part.vars known))
                )
                paired


{-| Returns the captured values whose lambda sets a member's key has.
-}
namesInKey : Mono.LambdaFacts -> Int -> List Name
namesInKey facts member =
    Maybe.withDefault [] (Dict.get member facts.signatures)



-- ====== HOMES ======


{-| Returns the graph with the standard specializations added, and the home of each lambda that has
one, by member. The graph must be one in which nothing has been inlined yet.

The new specializations come after those of the graph, in the order of their members. The graph's own
nodes are not changed.

-}
settle : Mono.MonoGraph -> ( Mono.MonoGraph, Dict Int Mono.SpecId )
settle ((Mono.MonoGraph graph) as given) =
    let
        registry : Mono.SpecializationRegistry
        registry =
            graph.registry

        result : Added
        result =
            Dict.foldl (addHome graph.lambdaFacts graph.lssMemberHashes registry)
                { nodes = graph.nodes
                , reverseMapping = registry.reverseMapping
                , symbols = registry.symbols
                , unitModules = registry.unitModules
                , nextLambdaIndex = graph.nextLambdaIndex
                , homes = Dict.empty
                }
                (lambdas given)

        nextId : Int
        nextId =
            Array.length result.nodes
    in
    ( Mono.MonoGraph
        { graph
            | nodes = result.nodes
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
    }


{-| Gives a lambda its home, if it has one, and makes its standard specialization, if it needs one.
-}
addHome : Mono.LambdaFacts -> Dict Int Int -> Mono.SpecializationRegistry -> Int -> Lambda -> Added -> Added
addHome facts hashes registry member lambda acc =
    case ( lambda.verdict, lambda.holders ) of
        ( Proven, [ home ] ) ->
            { acc | homes = Dict.insert member home acc.homes }

        ( Standard, holder :: _ ) ->
            case Array.get holder registry.reverseMapping of
                Just (Just ( Mono.Global home name, _ )) ->
                    addStandard hashes (Dict.get member facts.unitModules) member (Mono.Global home (name ++ "_std")) lambda acc

                _ ->
                    acc

        _ ->
            -- Two holders of a proven lambda are a fault that `check` reports. Without a home the
            -- program is still right.
            acc


{-| Adds the standard specialization of a lambda, with the name `global`: a function from the captured
values to the closure, or the closure itself when it captures nothing. `unitModule` is the module it
belongs to, if that is not the one of `global`.
-}
addStandard : Dict Int Int -> Maybe ModuleName.Canonical -> Int -> Mono.Global -> Lambda -> Added -> Added
addStandard hashes unitModule member global { info, body, tipe } acc =
    let
        specId : Mono.SpecId
        specId =
            Array.length acc.nodes

        params : List ( Name, Mono.MonoType )
        params =
            List.map (\( name, value, _ ) -> ( name, Mono.typeOf value )) info.captures

        ofParams : Mono.ClosureInfo
        ofParams =
            { info | captures = List.map (\( name, value, unboxed ) -> ( name, Mono.MonoVarLocal name (Mono.typeOf value), unboxed )) info.captures }

        ( closure, next ) =
            Traverse.traverseExpr renumber acc.nextLambdaIndex (Mono.MonoClosure ofParams body tipe)

        ( expr, exprType, nextLambdaIndex ) =
            if List.isEmpty params then
                ( closure, tipe, next )

            else
                let
                    makerType : Mono.MonoType
                    makerType =
                        Mono.mFunction Mono.topWiden (List.map Tuple.second params) tipe

                    (Mono.AnonymousLambda lambdaHome _) =
                        info.lambdaId

                    maker : Mono.ClosureInfo
                    maker =
                        { lambdaId = Mono.AnonymousLambda lambdaHome next
                        , srcLambda = Nothing
                        , lssMember = Nothing
                        , captures = []
                        , params = params
                        , closureKind = Nothing
                        , captureAbi = Nothing
                        }
                in
                ( Mono.MonoClosure maker closure makerType, makerType, next + 1 )
    in
    { nodes = Array.push (Just (Mono.MonoDefine expr exprType)) acc.nodes
    , reverseMapping = Array.push (Just ( global, exprType )) acc.reverseMapping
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
    }


{-| Gives a closure the next lambda id.
-}
renumber : Int -> Mono.MonoExpr -> ( Maybe Mono.MonoExpr, Int )
renumber next expr =
    case expr of
        Mono.MonoClosure info body tipe ->
            let
                (Mono.AnonymousLambda home _) =
                    info.lambdaId
            in
            ( Just (Mono.MonoClosure { info | lambdaId = Mono.AnonymousLambda home next } body tipe), next + 1 )

        _ ->
            ( Nothing, next )


{-| Returns the hash of a member's key, from which a standard specialization has its name. The
member's number would do for one program, but it is another in the next.
-}
hashOf : Dict Int Int -> Int -> Int
hashOf hashes member =
    case Dict.get member hashes of
        Just hash ->
            hash

        Nothing ->
            crash ("Compiler.MonoOpt.LambdaHome.hashOf: member " ++ String.fromInt member ++ " has no hash")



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

        names : AbiCloning.PrintNames
        names =
            AbiCloning.stableNames given

        heldBy : Lambda -> String
        heldBy lambda =
            String.join " and " (List.map names.spec (List.reverse lambda.holders))

        -- The lambda in one of its holders, as text and types without the numbers of this build.
        prints : Int -> Mono.SpecId -> List AbiCloning.Fingerprint
        prints member holder =
            case Array.get holder graph.nodes |> Maybe.andThen identity of
                Just node ->
                    AbiCloning.rowsOfNode names holder node
                        |> List.filter (\row -> row.member == member && not row.adopted)
                        |> List.map (\row -> row.instance.print ())

                Nothing ->
                    []

        fault : ( Int, Lambda ) -> Maybe String
        fault ( member, lambda ) =
            case ( lambda.verdict, lambda.holders ) of
                ( Proven, _ :: _ :: _ ) ->
                    Just ("lambda " ++ names.member member ++ " is proven to have one home, but is in " ++ heldBy lambda)

                ( Without, _ ) ->
                    Nothing

                _ ->
                    if allEqual (List.concatMap (prints member) lambda.holders) then
                        Nothing

                    else
                        Just ("lambda " ++ names.member member ++ " must be the same everywhere, but differs in " ++ heldBy lambda)
    in
    List.filterMap fault (Dict.toList (lambdas given))


allEqual : List a -> Bool
allEqual items =
    case items of
        first :: rest ->
            List.all ((==) first) rest

        [] ->
            True
