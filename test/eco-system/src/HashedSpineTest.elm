module HashedSpineTest exposing (main)

{-| `Hash.hashed` of an `if`, `case` or `let` (plans/hashed-result-workers.md, step 2): natively the
`Hash.hashed` is pushed onto each branch, so a branch that builds a constructor with fields gets a hash
slot and a view (HEAP_090, HEAP_091), and any other branch is hashed by the kernel as before. Checks,
for an `if`, a `case` with branches its decision tree shares, a `let`, a branch that is a variable or a
nullary constructor, a `let` whose bound value is itself an `if` of the same type (it must not be
pushed into), and an `Int` `if` (no spine: it keeps the kernel call):

  - the value is the plain value, and the stored hash is the walker's
    (`TestHash.hash h == TestHash.hash (value h)`);
  - `==` with the same value hashed by the kernel (`wrapped`), and `/=` with a different value.

The Bools are the same on both backends.

-}

-- CHECK: spineValues: [True,True,True,True,True,True,True,True,True,True]
-- CHECK: spineHashes: [True,True,True,True,True,True,True,True,True,True]
-- CHECK: spineEquality: [True,True,True,True,True,True,True,True,True,True]
-- CHECK: intSpine: [True,True,True]
-- CHECK-MODE: optimized
-- CHECK-MLIR: hash_slot
-- CHECK-MLIR: eco.hashed.view

import Hash exposing (Hashed, hashed, value)
import System
import Task
import TestHash


type T
    = A Int
    | B String (Hashed T)
    | C


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report (List.range -2 2)))


{-| Built where the call cannot see the constructor: the kernel wraps it.
-}
wrapped : T -> Hashed T
wrapped t =
    hashed t


viaIf : Int -> Hashed T
viaIf n =
    hashed
        (if n > 0 then
            A n

         else
            B "neg" (hashed C)
        )


viaCase : Maybe Int -> Maybe Int -> Hashed T
viaCase ma mb =
    hashed
        (case ( ma, mb ) of
            ( Just x, _ ) ->
                A x

            ( _, Just y ) ->
                A (y + 100)

            _ ->
                C
        )


viaLet : Int -> Hashed T
viaLet n =
    hashed
        (let
            k =
                n * 2
         in
         B (String.fromInt k) (hashed (A k))
        )


viaVariable : T -> Int -> Hashed T
viaVariable t n =
    hashed
        (if n > 0 then
            t

         else
            A n
        )


letOfIf : Int -> Hashed T
letOfIf n =
    hashed
        (let
            inner =
                if n > 0 then
                    A n

                else
                    C
         in
         B "outer" (hashed inner)
        )


intIf : Int -> Hashed Int
intIf n =
    hashed
        (if n > 0 then
            n * 10

         else
            n - 1
        )


report : List Int -> ()
report ns =
    let
        n =
            List.foldl (+) 0 ns + 1

        cases : List ( Hashed T, T )
        cases =
            [ ( viaIf n, A 1 )
            , ( viaIf (n - 2), B "neg" (wrapped C) )
            , ( viaCase (Just n) Nothing, A 1 )
            , ( viaCase Nothing (Just n), A 101 )
            , ( viaCase Nothing Nothing, C )
            , ( viaLet n, B "2" (wrapped (A 2)) )
            , ( viaVariable (B "v" (wrapped C)) n, B "v" (wrapped C) )
            , ( viaVariable C (n - 1), A 0 )
            , ( letOfIf n, B "outer" (wrapped (A 1)) )
            , ( letOfIf (n - 1), B "outer" (wrapped C) )
            ]

        _ =
            Debug.log "spineValues" (List.map (\( h, t ) -> value h == t) cases)

        _ =
            Debug.log "spineHashes" (List.map (\( h, _ ) -> TestHash.hash h == TestHash.hash (value h)) cases)

        _ =
            Debug.log "spineEquality"
                (List.map (\( h, t ) -> h == wrapped t && h /= wrapped (B "other" (wrapped C))) cases)

        _ =
            Debug.log "intSpine"
                [ value (intIf n) == 10
                , value (intIf (n - 1)) == -1
                , intIf n == hashed 10
                ]
    in
    ()
