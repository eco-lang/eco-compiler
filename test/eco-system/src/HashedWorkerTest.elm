module HashedWorkerTest exposing (main)

{-| Checks `Hash.hashed (f args)` where `f` is a function that builds its result. Natively `f` gets
a second entry point, its `$hashed` _worker_, which builds the result with room for its own hash and
returns the `Hashed`, and `Hash.hashed (f args)` calls the worker. A worker that built another value
than `f`, or a plain call that reached the worker, would give a wrong value.

The builders are a recursive one (`build`), two mutually recursive ones, where the worker of one
calls the other's (`evens`, `odds`), and a tail-recursive one (`chain`). `pairBuild` returns a tuple
and gets no worker, which `CHECK-MLIR-NOT` asserts.

  - `workerValues`: the value is the plain value built without a worker.
  - `workerHashes`: the stored hash is the runtime's hash of the plain value.
  - `workerEquality`: the result is `==` to the same value hashed by the kernel (`wrapped`), and
    `/=` to a different one.
  - `plainCalls`: a plain call of `build` or `chain`, which have workers, still gives a plain value.
  - `tupleBuilder`: hashing the tuple gives the right value and equality.

The Bools are the same on every backend.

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


{-| The value the builders build. Its children are `Hashed`, so that hashing nests.
-}
type Tree
    = Leaf Int
    | Node (Hashed Tree) (Hashed Tree)


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report (List.range 0 3)))


{-| Returns the `Hashed` of a tree the caller built. The constructor is meant to be out of sight of
the call, so that the kernel wraps the tree.
-}
wrapped : Tree -> Hashed Tree
wrapped t =
    hashed t


{-| Builds a balanced tree of `2 ^ depth` leaves numbered from `first`. Its children are hashed
through this function's own worker.
-}
build : Int -> Int -> Tree
build depth first =
    if depth <= 0 then
        Leaf first

    else
        Node (hashed (build (depth - 1) first)) (hashed (build (depth - 1) (first + 2 ^ (depth - 1))))


{-| Builds the same tree as `build`, with every child passed through `wrapped`.
-}
reference : Int -> Int -> Tree
reference depth first =
    if depth <= 0 then
        Leaf first

    else
        Node (wrapped (reference (depth - 1) first)) (wrapped (reference (depth - 1) (first + 2 ^ (depth - 1))))


{-| Returns, for `n` of 0 or more, a node of two zero leaves when `n` is even and `Leaf 1` when it
is odd, in turns with `odds`.
-}
evens : Int -> Tree
evens n =
    if n <= 0 then
        Node (hashed (Leaf 0)) (hashed (Leaf n))

    else
        odds (n - 1)


{-| Returns, for `n` of 0 or more, `Leaf 1` when `n` is even and a node of two zero leaves when it
is odd, in turns with `evens`.
-}
odds : Int -> Tree
odds n =
    if n <= 0 then
        Leaf 1

    else
        evens (n - 1)


{-| Wraps `acc` in `n + 1` nodes. It is tail-recursive, so the result is built where its loop ends.
-}
chain : Int -> Tree -> Tree
chain n acc =
    if n <= 0 then
        Node (hashed acc) (hashed (Leaf 0))

    else
        chain (n - 1) (Node (hashed acc) (hashed (Leaf n)))


{-| Builds the same tree as `chain`, with every child passed through `wrapped`.
-}
chainReference : Int -> Tree -> Tree
chainReference n acc =
    if n <= 0 then
        Node (wrapped acc) (wrapped (Leaf 0))

    else
        chainReference (n - 1) (Node (wrapped acc) (wrapped (Leaf n)))


{-| Builds a tuple, the type of result that gets no worker.
-}
pairBuild : Int -> ( Tree, Int )
pairBuild n =
    if n <= 0 then
        ( Leaf n, 0 )

    else
        ( Node (hashed (Leaf n)) (hashed (Leaf 0)), n )


{-| Runs the checks with the length of `ns` as the depth and count, and logs one line for each
group.
-}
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
