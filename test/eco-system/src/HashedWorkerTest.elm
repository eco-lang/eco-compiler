module HashedWorkerTest exposing (main)

{-| `Hash.hashed (f args)` with `f` a function that builds its result (plans/hashed-result-workers.md,
step 4): natively `f` gets a `$hashed` worker that builds its result with a hash slot and returns the
view, and `Hash.hashed (f args)` calls the worker. Checks a recursive tree builder (one call away),
two mutually recursive builders (the worker of one calls the other's), a tail-recursive builder, a
builder that is also called plainly, and a builder of a tuple, which gets no worker:

  - the value is the plain value built without `Hash.hashed`, and the stored hash is the walker's;
  - `==` with the same value hashed by the kernel (`wrapped`), and `/=` with a different value;
  - a plain call of a builder with a worker still gives a plain value.

The Bools are the same on both backends.

-}

-- CHECK: workerValues: [True,True,True,True,True]
-- CHECK: workerHashes: [True,True,True,True,True]
-- CHECK: workerEquality: [True,True,True,True,True]
-- CHECK: plainCalls: [True,True,True]
-- CHECK: tupleBuilder: [True,True]
-- CHECK-MLIR: func.func private @HashedWorkerTest_build_$_{{[0-9]+}}$hashed(
-- CHECK-MLIR: func.func private @HashedWorkerTest_evens_$_{{[0-9]+}}$hashed(
-- CHECK-MLIR: func.func private @HashedWorkerTest_odds_$_{{[0-9]+}}$hashed(
-- CHECK-MLIR: func.func private @HashedWorkerTest_chain_$_{{[0-9]+}}$hashed(
-- CHECK-MLIR-NOT: pairBuild_$_{{[0-9]+}}$hashed

import Hash exposing (Hashed, hashed, value)
import System
import Task
import TestHash


type Tree
    = Leaf Int
    | Node (Hashed Tree) (Hashed Tree)


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report (List.range 0 3)))


{-| Built where the call cannot see the constructor: the kernel wraps it.
-}
wrapped : Tree -> Hashed Tree
wrapped t =
    hashed t


{-| A balanced tree of `2 ^ depth` leaves numbered from `first`, its children hashed through this
function's worker.
-}
build : Int -> Int -> Tree
build depth first =
    if depth <= 0 then
        Leaf first

    else
        Node (hashed (build (depth - 1) first)) (hashed (build (depth - 1) (first + 2 ^ (depth - 1))))


{-| The same tree built with the kernel wrapping every child, the reference.
-}
reference : Int -> Int -> Tree
reference depth first =
    if depth <= 0 then
        Leaf first

    else
        Node (wrapped (reference (depth - 1) first)) (wrapped (reference (depth - 1) (first + 2 ^ (depth - 1))))


evens : Int -> Tree
evens n =
    if n <= 0 then
        Node (hashed (Leaf 0)) (hashed (Leaf n))

    else
        odds (n - 1)


odds : Int -> Tree
odds n =
    if n <= 0 then
        Leaf 1

    else
        evens (n - 1)


{-| A tail-recursive builder: its loop's exit builds the result.
-}
chain : Int -> Tree -> Tree
chain n acc =
    if n <= 0 then
        Node (hashed acc) (hashed (Leaf 0))

    else
        chain (n - 1) (Node (hashed acc) (hashed (Leaf n)))


chainReference : Int -> Tree -> Tree
chainReference n acc =
    if n <= 0 then
        Node (wrapped acc) (wrapped (Leaf 0))

    else
        chainReference (n - 1) (Node (wrapped acc) (wrapped (Leaf n)))


pairBuild : Int -> ( Tree, Int )
pairBuild n =
    if n <= 0 then
        ( Leaf n, 0 )

    else
        ( Node (hashed (Leaf n)) (hashed (Leaf 0)), n )


report : List Int -> ()
report ns =
    let
        d =
            List.length ns

        cases : List ( Hashed Tree, Tree )
        cases =
            [ ( hashed (build d 0), reference d 0 )
            , ( hashed (build 0 7), Leaf 7 )
            , ( hashed (evens d), Node (wrapped (Leaf 0)) (wrapped (Leaf 0)) )
            , ( hashed (odds d), Leaf 1 )
            , ( hashed (chain d (Leaf 9)), chainReference d (Leaf 9) )
            ]

        _ =
            Debug.log "workerValues" (List.map (\( h, t ) -> value h == t) cases)

        _ =
            Debug.log "workerHashes" (List.map (\( h, _ ) -> TestHash.hash h == TestHash.hash (value h)) cases)

        _ =
            Debug.log "workerEquality"
                (List.map (\( h, t ) -> h == wrapped t && h /= wrapped (Leaf -1)) cases)

        _ =
            Debug.log "plainCalls"
                [ build d 0 == reference d 0
                , hashed (build d 0) == wrapped (build d 0)
                , Debug.toString (chain 1 (Leaf 2)) == Debug.toString (chainReference 1 (Leaf 2))
                ]

        _ =
            Debug.log "tupleBuilder"
                [ value (hashed (pairBuild d)) == pairBuild d
                , hashed (pairBuild d) == hashed ( Node (wrapped (Leaf d)) (wrapped (Leaf 0)), d )
                ]
    in
    ()
