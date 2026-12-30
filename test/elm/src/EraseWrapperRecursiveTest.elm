module EraseWrapperRecursiveTest exposing (main)

{-| Recursive wrapper types still work when the compiler holds other wrappers as their bare field.
Erasing a wrapper that contains itself through wrappers would make its type infinite, so such a
wrapper has to be left alone.

`Tree` contains itself, and `A` and `B` contain each other, so none of them is erased. `Expr` is
different: it refers back to itself through `ExprNode`, which has two constructors and so is not a
wrapper, and it can be erased. The checks are on computed and printed values; none looks at how a
type is held.

-}

-- CHECK: size: 4
-- CHECK: depth: 3
-- CHECK: tree: Tree [Tree [],Tree [Tree []]]
-- CHECK: ab: 2
-- CHECK: expr: 7
-- CHECK: exprShow: Expr (Add (Expr (Lit 3)) (Expr (Lit 4)))

import Html exposing (text)


{-| A wrapper that contains itself through a list.
-}
type Tree
    = Tree (List Tree)


{-| Returns the number of nodes in a tree.
-}
size : Tree -> Int
size (Tree kids) =
    1 + List.sum (List.map size kids)


{-| Returns the number of nodes on the longest path from the root.
-}
depth : Tree -> Int
depth (Tree kids) =
    1 + (List.maximum (List.map depth kids) |> Maybe.withDefault 0)


{-| One of two wrappers that contain each other.
-}
type A
    = A (List B)


{-| The other of the two wrappers that contain each other.
-}
type B
    = B (Maybe A)


{-| Returns how many `A` values there are in `A bs`, itself included.
-}
countA : A -> Int
countA (A bs) =
    1 + List.sum (List.map countB bs)


{-| Returns how many `A` values there are in a `B`.
-}
countB : B -> Int
countB (B ma) =
    case ma of
        Just a ->
            countA a

        Nothing ->
            0


{-| A wrapper whose field is a type of several constructors that refers back to it.
-}
type Expr
    = Expr ExprNode


{-| The two forms of an expression.
-}
type ExprNode
    = Lit Int
    | Add Expr Expr


{-| Returns the value of an expression.
-}
eval : Expr -> Int
eval (Expr node) =
    case node of
        Lit n ->
            n

        Add a b ->
            eval a + eval b


main =
    let
        t =
            Tree [ Tree [], Tree [ Tree [] ] ]

        _ =
            Debug.log "size" (size t)

        _ =
            Debug.log "depth" (depth t)

        _ =
            Debug.log "tree" t

        _ =
            Debug.log "ab" (countA (A [ B (Just (A [])), B Nothing ]))

        e =
            Expr (Add (Expr (Lit 3)) (Expr (Lit 4)))

        _ =
            Debug.log "expr" (eval e)

        _ =
            Debug.log "exprShow" e
    in
    text "done"
