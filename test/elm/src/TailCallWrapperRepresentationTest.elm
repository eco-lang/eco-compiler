module TailCallWrapperRepresentationTest exposing (main)

{-| A value of a type with one constructor, `Box a`, that is passed in a tail call, or put in a record
with `{ r | x = .. }`, arrives unchanged.

Eco can store a `Box a` as the bare `a`. All code that sees one value must agree on that. A `Box` of
the recursive type `T` cannot be stored in this way, while a `Box String` can, and both go through the
same functions here.

The expected values are recorded from Elm on node.

-}

-- CHECK: boxLoop: [2,2,4,6,8]
-- CHECK: boxLoop String: ["x","1","2","3","4"]
-- CHECK: boxUpdate: [2,2,4,6,8]
-- CHECK: boxUpdate String: [{ b = Box "x", n = 0 },{ b = Box "1", n = 0 },{ b = Box "2", n = 0 },{ b = Box "3", n = 0 },{ b = Box "4", n = 0 }]
-- CHECK: boxResult: [0,2,4,6,8]

import Html exposing (text)


type Box a
    = Box a


type T
    = T (List (Box T))


unbox : Box a -> a
unbox (Box a) =
    a


boxLoop : Int -> ( a, Int ) -> Box a -> Box a
boxLoop n p b =
    if n <= 0 then
        b

    else
        let
            c =
                case p of
                    ( x, _ ) ->
                        Box x
        in
        boxLoop (n - 1) p c


type alias BoxRec a =
    { b : Box a, n : Int }


boxUpdate : ( a, Int ) -> BoxRec a -> BoxRec a
boxUpdate p r =
    if r.n <= 0 then
        r

    else
        let
            c =
                case p of
                    ( x, _ ) ->
                        Box x
        in
        boxUpdate p { r | b = c, n = r.n - 1 }


boxResult : Int -> ( a, Int ) -> Box a
boxResult n p =
    if n > 0 then
        boxResult (n - 1) p

    else
        let
            c =
                case p of
                    ( x, _ ) ->
                        Box x
        in
        c


tree : Int -> T
tree n =
    if n <= 0 then
        T []

    else
        T [ Box (tree (n - 1)), Box (T []) ]


size : T -> Int
size (T bs) =
    List.sum (List.map (\(Box y) -> 1 + size y) bs)


main =
    let
        r =
            List.range 0 4

        _ =
            Debug.log "boxLoop" (List.map (\n -> size (unbox (boxLoop n ( tree n, n ) (Box (tree 1))))) r)

        _ =
            Debug.log "boxLoop String" (List.map (\n -> unbox (boxLoop n ( String.fromInt n, n ) (Box "x"))) r)

        _ =
            Debug.log "boxUpdate" (List.map (\n -> size (unbox (boxUpdate ( tree n, n ) { b = Box (tree 1), n = n }).b)) r)

        _ =
            Debug.log "boxUpdate String" (List.map (\n -> boxUpdate ( String.fromInt n, n ) { b = Box "x", n = n }) r)

        _ =
            Debug.log "boxResult" (List.map (\n -> size (unbox (boxResult n ( tree n, n )))) r)
    in
    text "done"
