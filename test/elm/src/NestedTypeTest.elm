module NestedTypeTest exposing (main)

{-| A nested type holds itself at a larger type: a `Nested Int` holds a `Nested (List Int)`, and that a `Nested (List (List Int))`.

The functions here stay at one type or go a fixed number of steps, so the program needs few types and compiles. The larger type
is a field alone, in a record, in a tuple, behind an alias, in a list, and in a type whose only constructor has one field.

-}

-- CHECK: size: [1,2,13,23,30]
-- CHECK: value: Nest (Nest (Flat [['c'],[]]))
-- CHECK: equal: (True,False,False)
-- CHECK: record: Rec { inner = Rec { inner = Plain [[1]], n = 2 }, n = 5 }
-- CHECK: record equal: (True,False)
-- CHECK: tuple: Pair (Pair (One ((1,2),(3,4)),6),5)
-- CHECK: tuple equal: (True,False)
-- CHECK: alias: Behind { inner = Front [Just 1] }
-- CHECK: alias equal: (True,False)
-- CHECK: only: Only (Just (Only (Just (Only Nothing))))
-- CHECK: only equal: (True,False)
-- CHECK: tree: Node 1 [Node (1,2) [Node ((1,2),(3,4)) []],Leaf]
-- CHECK: tree equal: (True,False)

import Html exposing (text)


type Nested a
    = Flat a
    | Nest (Nested (List a))


size : Nested a -> Int
size x =
    case x of
        Flat _ ->
            1

        Nest (Flat []) ->
            2

        Nest (Flat l) ->
            10 + List.length l

        Nest (Nest (Flat l)) ->
            20 + List.length l

        Nest (Nest (Nest _)) ->
            30


flip : Int -> Nested a -> Int
flip n x =
    if n <= 0 then
        size x

    else
        flop (n - 1) x


flop : Int -> Nested a -> Int
flop n x =
    flip n x


type InRecord a
    = Plain a
    | Rec { inner : InRecord (List a), n : Int }


type InTuple a
    = One a
    | Pair ( InTuple ( a, a ), Int )


type alias Inner b =
    { inner : ThroughAlias (List b) }


type ThroughAlias a
    = Front a
    | Behind (Inner (Maybe a))


type Only a
    = Only (Maybe (Only (List a)))


type Tree a
    = Leaf
    | Node a (List (Tree ( a, a )))


main =
    let
        _ =
            Debug.log "size"
                [ flip 3 (Flat 'c')
                , flip 2 (Nest (Flat []))
                , flip 1 (Nest (Flat [ 1, 2, 3 ]))
                , flip 1 (Nest (Nest (Flat [ [ "a" ], [ "b" ], [] ])))
                , flip 1 (Nest (Nest (Nest (Flat [ [ [ 1.5 ] ] ]))))
                ]

        _ =
            Debug.log "value" (Nest (Nest (Flat [ [ 'c' ], [] ])))

        _ =
            Debug.log "equal"
                ( Nest (Flat [ 1, 2 ]) == Nest (Flat [ 1, 2 ])
                , Nest (Flat [ 1, 2 ]) == Nest (Flat [ 1, 3 ])
                , Nest (Nest (Flat [ [ 1 ] ])) == Nest (Nest (Nest (Flat [ [ [ 1 ] ] ])))
                )

        _ =
            Debug.log "record" (Rec { inner = Rec { inner = Plain [ [ 1 ] ], n = 2 }, n = 5 })

        _ =
            Debug.log "record equal"
                ( Rec { inner = Plain [ 'c' ], n = 5 } == Rec { inner = Plain [ 'c' ], n = 5 }
                , Rec { inner = Plain [ 'c' ], n = 5 } == Rec { inner = Plain [ 'd' ], n = 5 }
                )

        _ =
            Debug.log "tuple" (Pair ( Pair ( One ( ( 1, 2 ), ( 3, 4 ) ), 6 ), 5 ))

        _ =
            Debug.log "tuple equal"
                ( Pair ( One ( 1, 2 ), 5 ) == Pair ( One ( 1, 2 ), 5 )
                , Pair ( One ( 1, 2 ), 5 ) == Pair ( One ( 1, 3 ), 5 )
                )

        _ =
            Debug.log "alias" (Behind { inner = Front [ Just 1 ] })

        _ =
            Debug.log "alias equal"
                ( Behind { inner = Front [ Just "a" ] } == Behind { inner = Front [ Just "a" ] }
                , Behind { inner = Front [ Just "a" ] } == Behind { inner = Front [ Nothing ] }
                )

        _ =
            Debug.log "only" (onlyInt (Only (Just (Only (Just (Only Nothing))))))

        _ =
            Debug.log "only equal"
                ( onlyInt (Only (Just (Only Nothing))) == Only (Just (Only Nothing))
                , onlyInt (Only (Just (Only Nothing))) == Only Nothing
                )

        _ =
            Debug.log "tree" (Node 1 [ Node ( 1, 2 ) [ Node ( ( 1, 2 ), ( 3, 4 ) ) [] ], Leaf ])

        _ =
            Debug.log "tree equal"
                ( Node 1 [ Node ( 1, 2 ) [] ] == Node 1 [ Node ( 1, 2 ) [] ]
                , Node 1 [ Node ( 1, 2 ) [] ] == Node 1 [ Node ( 1, 2 ) [ Leaf ] ]
                )
    in
    text "done"


onlyInt : Only Int -> Only Int
onlyInt x =
    x
