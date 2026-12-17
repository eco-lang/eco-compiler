module InternedTest exposing (main)

{-| `Interned` (plans/kv-stores-and-interning.md E.2): `intern` gives equal values one id and distinct
values distinct ids, numbered 0 upward in interning order; `value` and `byId` give the value back; `size`
counts distinct values. Interning is hash-consing bottom-up: a tree interned node by node, each node keyed
by its children's ids, gives a shared subtree one id however often it occurs. Equal values built
separately (different objects) share an id, and values that differ in one field do not (the negative
control: an interner that keyed by object, or that ignored a field, fails one of the two). `hashed` gives
the interned copy itself: (1 + 2) + (1 + 2) built from `Hashed` children interns 4 nodes, and its two
sides are the same `Hashed` value.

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


type Tree
    = Leaf Int
    | Node Tree Tree


{-| A tree node with its children as interned ids. -}
type Row
    = RLeaf Int
    | RNode Int Int


{-| An expression node with its children as the interned `Hashed` copies. -}
type Expr
    = Num Int
    | Add (Hashed Expr) (Hashed Expr)


num : Int -> Interner Expr -> ( Interned Expr, Interner Expr )
num n =
    Interned.intern (Num n)


add : Interned Expr -> Interned Expr -> Interner Expr -> ( Interned Expr, Interner Expr )
add a b =
    Interned.intern (Add (Interned.hashed a) (Interned.hashed b))


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report ()))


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


{-| A complete tree of depth `d` whose leaves are all `Leaf 0`: 2^d leaves, but only d + 1 distinct
subtrees.
-}
full : Int -> Tree
full d =
    if d == 0 then
        Leaf 0

    else
        Node (full (d - 1)) (full (d - 1))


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
