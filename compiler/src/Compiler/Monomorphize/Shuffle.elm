module Compiler.Monomorphize.Shuffle exposing (shuffleGraph, permuteList, permutation)

{-| The compiler's output must not depend on the order in which it happens to
discover work, and this module shuffles that order so that a test can tell. The
seed is a test setting, `shuffle` in `Compiler.Config.TestConfig`.

SpecIds and closure numbers are handed out in discovery order, so an edit in
one place can renumber specializations and closures it did not touch. A pass
that decides something by those numbers, such as taking the smallest SpecId or
stopping early in a fold over the node array, can then make the output depend
on unrelated parts of the program. `shuffleGraph` renumbers both kinds with
permutations drawn from a seed. With the setting `names.stable` on, a program
built under two seeds should give the same output, and a difference can point to
such a decision. With it off, emitted names contain these numbers.

A SpecId occurs in many places of a `MonoGraph`, and most of this module is the
renumbering of each: the node array and the registry's arrays, whose entries
move to their new indices; the registry's `mapping`; `MonoVarGlobal`; a call's
`fastEvaluatorSpec` and `callbackStamp`; `main` and `flagsDecoder`; `callEdges`,
both indices and contents; the two spec bit sets; and `listCallbacks`. A closure
number is the `Int` of an `AnonymousLambda`. It is renumbered in
`ClosureInfo.lambdaId`, a call's `fastEvaluator` and a `CallbackLambda`.
Lambda-set member ids keep their values.

`permuteList` puts any other list of work in an order drawn from a seed.

@docs shuffleGraph, permuteList, permutation

-}

import Array exposing (Array)
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Traverse as Traverse
import Data.BitSet as BitSet exposing (BitSet)
import Dict exposing (Dict)


{-| Returns a permutation of `0 .. n-1` drawn from `seed`, as an array: index `i`
holds the new number of `i`.

It is a Fisher-Yates shuffle over the Park-Miller generator, whose products stay
below 2^53, so its steps are exact also where an `Int` is a double.

-}
permutation : Int -> Int -> Array Int
permutation seed n =
    let
        step : Int -> Int
        step x =
            modBy 2147483647 (x * 48271)

        go : Int -> Int -> Array Int -> Array Int
        go i rnd arr =
            if i <= 0 then
                arr

            else
                let
                    rnd1 =
                        step rnd

                    j =
                        modBy (i + 1) rnd1

                    ai =
                        Array.get i arr |> Maybe.withDefault i

                    aj =
                        Array.get j arr |> Maybe.withDefault j
                in
                go (i - 1) rnd1 (Array.set i aj (Array.set j ai arr))

        start =
            modBy 2147483646 (abs seed * 7919 + 1) + 1
    in
    go (n - 1) start (Array.initialize n identity)


{-| Returns `xs` in an order drawn from `seed` and the list's length, or `xs`
unchanged when `seed` is 0.
-}
permuteList : Int -> List a -> List a
permuteList seed xs =
    if seed == 0 then
        xs

    else
        let
            perm =
                permutation seed (List.length xs)
        in
        xs
            |> List.indexedMap (\i x -> ( Array.get i perm |> Maybe.withDefault i, x ))
            |> List.sortBy Tuple.first
            |> List.map Tuple.second


{-| Returns the graph with its SpecIds and closure numbers renumbered by two
permutations drawn from `seed`, in the places the module docstring lists, or the
graph unchanged when `seed` is 0. A closure number outside `0` to
`nextLambdaIndex - 1` is kept.
-}
shuffleGraph : Int -> Mono.MonoGraph -> Mono.MonoGraph
shuffleGraph seed ((Mono.MonoGraph g) as graph) =
    if seed == 0 then
        graph

    else
        let
            reg =
                g.registry

            nSpecs =
                List.foldl max 0 [ Array.length g.nodes, reg.nextId, Array.length reg.reverseMapping, Array.length g.callEdges ]

            specPerm =
                permutation seed nSpecs

            sp : Int -> Int
            sp i =
                Array.get i specPerm |> Maybe.withDefault i

            lamPerm =
                permutation (seed + 104729) g.nextLambdaIndex

            lam : Mono.LambdaId -> Mono.LambdaId
            lam (Mono.AnonymousLambda home i) =
                Mono.AnonymousLambda home (Array.get i lamPerm |> Maybe.withDefault i)

            stamp : Mono.CallbackStamp -> Mono.CallbackStamp
            stamp s =
                case s of
                    Mono.CallbackLambda l ms tys ->
                        Mono.CallbackLambda (lam l) (Maybe.map sp ms) tys

                    Mono.CallbackSpec s1 ->
                        Mono.CallbackSpec (sp s1)

                    Mono.CallbackPap s1 tys ->
                        Mono.CallbackPap (sp s1) tys

            callInfo : Mono.CallInfo -> Mono.CallInfo
            callInfo ci =
                { ci
                    | fastEvaluator = Maybe.map lam ci.fastEvaluator
                    , fastEvaluatorSpec = Maybe.map sp ci.fastEvaluatorSpec
                    , callbackStamp = Maybe.map stamp ci.callbackStamp
                }

            rewrite : Mono.MonoExpr -> Maybe Mono.MonoExpr
            rewrite e =
                case e of
                    Mono.MonoVarGlobal r s t ->
                        Just (Mono.MonoVarGlobal r (sp s) t)

                    Mono.MonoClosure info body t ->
                        Just (Mono.MonoClosure { info | lambdaId = lam info.lambdaId } body t)

                    Mono.MonoCall r f args t ci ->
                        Just (Mono.MonoCall r f args t (callInfo ci))

                    _ ->
                        Nothing

            ex =
                Traverse.mapExpr rewrite

            node : Mono.MonoNode -> Mono.MonoNode
            node n =
                case n of
                    Mono.MonoDefine e t ->
                        Mono.MonoDefine (ex e) t

                    Mono.MonoTailFunc ps e t ->
                        Mono.MonoTailFunc ps (ex e) t

                    Mono.MonoPortIncoming e t ->
                        Mono.MonoPortIncoming (ex e) t

                    Mono.MonoPortOutgoing e t ->
                        Mono.MonoPortOutgoing (ex e) t

                    _ ->
                        n

            -- An index that nothing moves to holds `fill`. An empty array stays empty.
            moveArray : a -> (a -> a) -> Array a -> Array a
            moveArray fill f arr =
                Array.foldl
                    (\x ( i, acc ) -> ( i + 1, Array.set (sp i) (f x) acc ))
                    ( 0
                    , Array.repeat
                        (if Array.length arr == 0 then
                            0

                         else
                            max (Array.length arr) nSpecs
                        )
                        fill
                    )
                    arr
                    |> Tuple.second

            moveBits : BitSet -> BitSet
            moveBits bits =
                List.foldl
                    (\i acc ->
                        if BitSet.member i bits then
                            BitSet.insertGrowing (sp i) acc

                        else
                            acc
                    )
                    (BitSet.fromSize bits.size)
                    (List.range 0 (bits.size - 1))

            mapping =
                Mono.specKeyMapToList reg.mapping
                    |> List.foldl (\( k, v ) acc -> Mono.specKeyMapInsert k (sp v) acc) Mono.specKeyMapEmpty

            mainInfo =
                case g.main of
                    Mono.StaticMain s ->
                        Mono.StaticMain (sp s)

            listCallbacks : Dict Int Mono.CallbackStamp
            listCallbacks =
                Dict.foldl (\k v acc -> Dict.insert (sp k) (stamp v) acc) Dict.empty g.listCallbacks

            homeTypes : Dict Mono.SpecId Mono.HomeType
            homeTypes =
                Dict.foldl (\k v acc -> Dict.insert (sp k) v acc) Dict.empty g.lambdaFacts.homeTypes
        in
        Mono.MonoGraph
            { g
                | nodes = moveArray Nothing (Maybe.map node) g.nodes
                , registry =
                    { reg
                        | mapping = mapping
                        , reverseMapping = moveArray Nothing identity reg.reverseMapping
                        , symbols = moveArray "" identity reg.symbols
                        , unitModules = Dict.foldl (\specId home acc -> Dict.insert (sp specId) home acc) Dict.empty reg.unitModules
                    }
                , main = mainInfo
                , callEdges = moveArray Nothing (Maybe.map (List.map sp)) g.callEdges
                , specHasEffects = moveBits g.specHasEffects
                , specValueUsed = moveBits g.specValueUsed
                , flagsDecoder = Maybe.map sp g.flagsDecoder
                , listCallbacks = listCallbacks
                , memberHomes = Dict.map (\_ home -> sp home) g.memberHomes
                , lambdaFacts = { signatures = g.lambdaFacts.signatures, homeTypes = homeTypes, complete = g.lambdaFacts.complete, unitModules = g.lambdaFacts.unitModules }
            }
