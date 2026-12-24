module HashedSpineTest exposing (main)

{-| Checks `Hash.hashed` of an `if`, `case` or `let`. Natively the compiler moves the `Hash.hashed`
onto each result of such an expression, so that a result which builds a constructor with fields can
keep the hash in its own object. The kernel hashes any other result. A mistake there would give a
wrong value or a hash that differs from the plain value's.

Ten results of the functions below are compared with the value expected:

  - `spineValues`: the value read back is the expected one;
  - `spineHashes`: the stored hash is the hash of the plain value;
  - `spineEquality`: the result equals the `Hashed` that `wrapped` makes, and differs from another.

`intSpine` checks the value, and one equality, for an `if` of type Int, where the `Hash.hashed`
stays outside. The `CHECK-MLIR` lines look for an object with room for its hash and for a `Hashed`
that refers to one.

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


{-| A custom type with a raw field, a nested `Hashed` and a constant.
-}
type T
    = A Int
    | B String (Hashed T)
    | C


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report (List.range -2 2)))


{-| Makes a `Hashed` where the constructor call is out of sight, so that the kernel is meant to
make it and the results can be compared with the kernel's.
-}
wrapped : T -> Hashed T
wrapped t =
    hashed t


{-| Hashes an `if` whose branches build different constructors.
-}
viaIf : Int -> Hashed T
viaIf n =
    hashed
        (if n > 0 then
            A n

         else
            B "neg" (hashed C)
        )


{-| Hashes a `case` on a pair, with two branches that build a constructor and one that is a
constant.
-}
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


{-| Hashes a `let` whose body builds a constructor from the bound value.
-}
viaLet : Int -> Hashed T
viaLet n =
    hashed
        (let
            k =
                n * 2
         in
         B (String.fromInt k) (hashed (A k))
        )


{-| Hashes an `if` with a branch that is a variable.
-}
viaVariable : T -> Int -> Hashed T
viaVariable t n =
    hashed
        (if n > 0 then
            t

         else
            A n
        )


{-| Hashes a `let` whose bound value is an `if` of the same type as the body. The bound value is
not a result of the `let`, so the `Hash.hashed` must not be moved into it.
-}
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


{-| Hashes an `if` of type Int, which is not a custom type.
-}
intIf : Int -> Hashed Int
intIf n =
    hashed
        (if n > 0 then
            n * 10

         else
            n - 1
        )


{-| Logs what the `CHECK` lines compare. The numbers come from the sum of `ns`, which is 0, so that
they are not constants in the source.
-}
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
