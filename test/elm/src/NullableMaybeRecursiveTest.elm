module NullableMaybeRecursiveTest exposing (main)

{-| Types that contain themselves through a `Maybe` are built, printed and walked correctly.

Whether `Just x` can be `x` itself depends on what the payload can be, and here the payload leads
back to the type that holds the `Maybe`. The program uses a linked `Chain`, a `Node` that is nothing
but a `Maybe Node`, and a tree with `Maybe` children. Each value is logged and also taken apart by a
recursive function.

The expected output is that of `elm make` and node.

-}

-- CHECK: chain: (Chain "a" (Just (Chain "" (Just (Chain "c" Nothing)))),["a","","c"])
-- CHECK: node: (Node (Just (Node (Just (Node Nothing)))),2)
-- CHECK: tree: (Branch (Just (Branch Nothing "" (Just Leaf))) "m" Nothing,["","m"])

import Html exposing (text)


{-| A non-empty linked list of Strings.
-}
type Chain
    = Chain String (Maybe Chain)


{-| A type whose one constructor has one field, a `Maybe` of the type itself.
-}
type Node
    = Node (Maybe Node)


{-| A binary tree in which a missing child (`Nothing`) differs from a `Leaf`.
-}
type Tree
    = Leaf
    | Branch (Maybe Tree) String (Maybe Tree)


{-| Returns the number of nodes inside the given one.
-}
depth : Node -> Int
depth (Node m) =
    case m of
        Nothing ->
            0

        Just n ->
            1 + depth n


{-| Returns the Strings of the chain in order.
-}
walk : Chain -> List String
walk (Chain s next) =
    s :: (Maybe.map walk next |> Maybe.withDefault [])


{-| Returns the Strings of the tree in order, left to right.
-}
flatten : Tree -> List String
flatten t =
    case t of
        Leaf ->
            []

        Branch l s r ->
            (Maybe.map flatten l |> Maybe.withDefault []) ++ [ s ] ++ (Maybe.map flatten r |> Maybe.withDefault [])


main =
    let
        chain =
            Chain "a" (Just (Chain "" (Just (Chain "c" Nothing))))

        node =
            Node (Just (Node (Just (Node Nothing))))

        tree =
            Branch (Just (Branch Nothing "" (Just Leaf))) "m" Nothing

        _ =
            Debug.log "chain" ( chain, walk chain )

        _ =
            Debug.log "node" ( node, depth node )

        _ =
            Debug.log "tree" ( tree, flatten tree )
    in
    text ""
