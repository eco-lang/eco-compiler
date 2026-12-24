module InternedTest exposing (main)

{-| Checks `Interned`, which gives each distinct value a small number, its id. An interner that
keyed values by object would give equal values several ids, and one that ignored a field would give
different values the same id.

  - `ids`: equal values get one id and distinct values distinct ids, numbered from 0 in the order
    they were added, and `size` counts distinct values.
  - `lookup`: `byId` finds a value and its id again, and gives `Nothing` for an id not yet used.
  - `tree`: a tree interned from the bottom up, each node keyed by its children's ids, gives a
    shared subtree one id however often it occurs. The tree has 4,096 leaves and 13 distinct
    subtrees.
  - `control`: equal records built separately, so that they are different objects, share an id, and
    a record that differs in one field does not.
  - `hashed`: `hashed` gives the interned copy, for use as a child of another node.
    `(1 + 2) + (1 + 2)` built this way interns 4 nodes, and its two sides have the same id.

-}

-- CHECK: ids: [True,True,True,True]
-- CHECK: lookup: [True,True,True,True]
-- CHECK: tree: [True,True,True]
-- CHECK: control: [True,True]
-- CHECK: hashed: [True,True,True,True]

import Hash exposing (Hashed)
import Interned exposing (Interned, Interner)
import System
import Task


{-| A plain tree, the input of `internTree`.
-}
type Tree
    = Leaf Int
    | Node Tree Tree


{-| A tree node with its children as interned ids.
-}
type Row
    = RLeaf Int
    | RNode Int Int


{-| An expression node with its children as the interned `Hashed` copies.
-}
type Expr
    = Num Int
    | Add (Hashed Expr) (Hashed Expr)


{-| Interns the number `n`.
-}
num : Int -> Interner Expr -> ( Interned Expr, Interner Expr )
num n =
    Interned.intern (Num n)


{-| Interns the sum of two interned expressions.
-}
add : Interned Expr -> Interned Expr -> Interner Expr -> ( Interned Expr, Interner Expr )
add a b =
    Interned.intern (Add (Interned.hashed a) (Interned.hashed b))


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report ()))


{-| Interns each value in order, and returns their ids in that order with the last interner.
-}
internAll : List comparable -> Interner comparable -> ( List Int, Interner comparable )
internAll xs interner =
    List.foldl
        (\x ( acc, i ) ->
            let
                ( n, i1 ) =
                    Interned.intern x i
            in
            ( acc ++ [ Interned.id n ], i1 )
        )
        ( [], interner )
        xs


{-| Interns `t` from the bottom up, and returns the id of its root.
-}
internTree : Tree -> Interner Row -> ( Int, Interner Row )
internTree t interner =
    case t of
        Leaf n ->
            Tuple.mapFirst Interned.id (Interned.intern (RLeaf n) interner)

        Node a b ->
            let
                ( ia, i1 ) =
                    internTree a interner

                ( ib, i2 ) =
                    internTree b i1
            in
            Tuple.mapFirst Interned.id (Interned.intern (RNode ia ib) i2)


{-| Builds a complete tree of depth `d` whose leaves are all `Leaf 0`: `2 ^ d` leaves, but only
`d + 1` distinct subtrees.
-}
full : Int -> Tree
full d =
    if d == 0 then
        Leaf 0

    else
        Node (full (d - 1)) (full (d - 1))


{-| Runs the checks and logs one line for each group.
-}
report : () -> ()
report () =
    let
        ( ids, interner ) =
            internAll [ "a", "b", "a", "c", "b", "a" ] Interned.empty

        _ =
            Debug.log "ids"
                [ ids == [ 0, 1, 0, 2, 1, 0 ]
                , Interned.size interner == 3
                , Interned.size (Tuple.second (internAll [ "a" ] interner)) == 3
                , Interned.size (Tuple.second (internAll [ "d" ] interner)) == 4
                ]

        _ =
            Debug.log "lookup"
                [ Maybe.map Interned.value (Interned.byId 0 interner) == Just "a"
                , Maybe.map Interned.value (Interned.byId 2 interner) == Just "c"
                , Interned.byId 3 interner == Nothing
                , Maybe.map Interned.id (Interned.byId 1 interner) == Just 1
                ]

        ( rootId, treeInterner ) =
            internTree (full 12) Interned.empty

        ( rootAgain, treeAgain ) =
            internTree (full 12) treeInterner

        _ =
            Debug.log "tree"
                [ Interned.size treeInterner == 13
                , rootAgain == rootId
                , Interned.size treeAgain == 13
                ]

        -- Equal records built separately are different objects; a record that differs in one field is a
        -- different value.
        ( first, ci ) =
            Interned.intern { name = String.fromList [ 'x', 'y' ], arity = 2 } Interned.empty

        ( second, ci2 ) =
            Interned.intern { name = String.fromList [ 'x', 'y' ], arity = 2 } ci

        ( third, _ ) =
            Interned.intern { name = String.fromList [ 'x', 'y' ], arity = 3 } ci2

        _ =
            Debug.log "control"
                [ Interned.id second == Interned.id first
                , Interned.id third /= Interned.id first
                ]

        -- (1 + 2) + (1 + 2): the second `add one two` finds the first, so both sides are one node.
        ( one, e1 ) =
            num 1 Interned.empty

        ( two, e2 ) =
            num 2 e1

        ( left, e3 ) =
            add one two e2

        ( right, e4 ) =
            add one two e3

        ( root, e5 ) =
            add left right e4

        _ =
            Debug.log "hashed"
                [ Interned.id right == Interned.id left
                , Interned.size e5 == 4
                , Hash.value (Interned.hashed one) == Num 1
                , Interned.value root == Add (Interned.hashed left) (Interned.hashed right)
                ]
    in
    ()
