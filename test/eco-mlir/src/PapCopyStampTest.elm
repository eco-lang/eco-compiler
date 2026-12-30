module PapCopyStampTest exposing (main)

{-| A recursive function partially applies itself, binds the result in a `let`, and calls it from
inside a lambda passed to `List.foldr`. `enc tbl` encodes a tree, adding `tbl.seed` to every leaf,
and `total` sums the encoded tree. With seed 3 and leaves 1 to 4 the sum is 4 + 5 + 6 + 7 = 22.

## eco

The value `f = enc tbl` can only be `enc` holding one argument, so the call `f x` can be a fast
dispatch: it reads the bound argument out of the closure and calls the code of `enc` directly.
Because `f` is built in the same function, the code generator knows how the call's arguments divide
into stages, and could compile it as an ordinary saturated call without asking which closure it is.
A call that loses the fast dispatch only gets slower, so the CHECK-MLIR line checks that some call
names `enc` as its `_fast_evaluator`. The sum depends on `tbl.seed`, so it would show a bound
argument read wrongly.

The lambda is written out, instead of `List.map (enc tbl) ts`, so that the shape does not depend on
`List.map` being inlined into `enc`. The recursive use of `total`, a bare global, is not checked.

-}

import Html exposing (text)



-- CHECK: r: 22
-- CHECK-MODE: optimized
-- CHECK-MLIR: _fast_evaluator = @PapCopyStampTest_enc_$_


{-| The bound argument of the partial application. Only `seed` is read.
-}
type alias Tbl =
    { seed : Int, name : String, tag : Maybe Int }


{-| The tree that `enc` encodes.
-}
type T
    = Leaf Int
    | Node (List T)


{-| An encoded tree, of the same shape as the `T` it came from.
-}
type Enc
    = Enc Int
    | Seq (List Enc)


{-| Encodes a tree, adding `tbl.seed` to every leaf.
-}
enc : Tbl -> T -> Enc
enc tbl t =
    case t of
        Leaf n ->
            Enc (tbl.seed + n)

        Node ts ->
            let
                f =
                    enc tbl
            in
            Seq (List.foldr (\x acc -> f x :: acc) [] ts)


{-| Sums the leaves of an encoded tree.
-}
total : Enc -> Int
total e =
    case e of
        Enc n ->
            n

        Seq es ->
            List.sum (List.map total es)


main =
    let
        _ =
            Debug.log "r" (total (enc { seed = 3, name = "x", tag = Nothing } (Node [ Leaf 1, Node [ Leaf 2, Leaf 3 ], Leaf 4 ])))
    in
    text "done"
