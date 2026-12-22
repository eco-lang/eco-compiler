module Compiler.Monomorphize.Shuffle exposing (shuffleGraph, permuteList, permutation)

{-| The order-shuffle switch (`Config.TestConfig.shuffle`,
plans/incremental-front-end-03-order-free-output.md, step B1). Test only.

SpecIds and closure numbers are handed out in discovery order, so an edit
anywhere renumbers specs and closures that it did not touch. A pass that decides
something by those numbers (the first instance in SpecId order, the smallest
SpecId, a fold over the node array that stops early) then makes output depend
on the rest of the program. `shuffleGraph` renumbers both with a permutation
drawn from a seed, right after monomorphization, so that a build under two
seeds differs exactly where such a decision reaches output.

Every place a `MonoGraph` holds a SpecId is renumbered: the node array and the
registry's arrays (moved to the new indices), `MonoVarGlobal`, the
`fastEvaluatorSpec` and `callbackStamp` of a call, `main`, `flagsDecoder`,
`callEdges` (indices and contents), the two spec bit sets and
`listCallbacks`. Every closure number (`AnonymousLambda`'s `Int`, below
`nextLambdaIndex`) is renumbered in `ClosureInfo.lambdaId`, a call's
`fastEvaluator` and a `CallbackLambda`. Lambda-set member ids are not touched.

`permuteList` gives code generation's lambda queue an order drawn from the
same seed.

The solver's own orders (which work item comes next, and so the member ids,
the `$ka` counter, the μ-tie and which spec of a converged class is kept) are
perturbed inside the solver under the same seed when `test.shuffleSolver` is
also set (`Compiler.Monomorphize.Solver.Monomorphize.monomorphizeShuffled`,
step B4).

@docs shuffleGraph, permuteList, permutation

-}

import Array exposing (Array)
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Traverse as Traverse
import Data.BitSet as BitSet exposing (BitSet)
import Dict exposing (Dict)


{-| A permutation of `0 .. n-1` drawn from `seed`, as an array: index `i` holds
the new number of `i`. Fisher-Yates over the Park-Miller generator, so every
intermediate product stays below 2^53 and the same seed gives the same
permutation on both back ends.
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


{-| `xs` in an order drawn from `seed` and the list's length. The identity when
`seed` is 0.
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


{-| The graph with every SpecId and every closure number renumbered by
permutations drawn from `seed` (see the module comment). The identity when
`seed` is 0.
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

            -- Moves each element of `arr` to its new index; `fill` for an index nothing moves to.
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
        in
        Mono.MonoGraph
            { g
                | nodes = moveArray Nothing (Maybe.map node) g.nodes
                , registry =
                    { reg
                        | mapping = mapping
                        , reverseMapping = moveArray Nothing identity reg.reverseMapping
                        , symbols = moveArray "" identity reg.symbols
                    }
                , main = mainInfo
                , callEdges = moveArray Nothing (Maybe.map (List.map sp)) g.callEdges
                , specHasEffects = moveBits g.specHasEffects
                , specValueUsed = moveBits g.specValueUsed
                , flagsDecoder = Maybe.map sp g.flagsDecoder
                , listCallbacks = listCallbacks
            }
