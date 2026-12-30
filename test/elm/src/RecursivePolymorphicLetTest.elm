module RecursivePolymorphicLetTest exposing (main)

{-| A recursive function with a type variable, and a `let` or a `case` in it whose type has that
variable.

The compiler makes a version of such a function for each type it is used at, and in each version the
variable must have one type everywhere, inside the `let` too. If it does not, the parts of a function
can store a `Maybe` in different forms, and `power` cannot be compiled at `Float`.

`even` and `odd` call each other, and `size` is a function of a recursive type.

The expected values are recorded from Elm on node.

-}

-- CHECK: loop: [Nothing,Just "1",Just "2",Just "3",Just "4"]
-- CHECK: loop Just: ["x","1","2","3","4"]
-- CHECK: loop Int: [Nothing,Just 1,Just 2,Just 3,Just 4]
-- CHECK: update: [Just "x",Just "1",Just "2",Just "3",Just "4"]
-- CHECK: even: ([Just "s",Nothing,Just "s",Nothing],[Just 1.5,Nothing,Just 1.5],[Just 'c',Nothing])
-- CHECK: power: (3.375,81)
-- CHECK: toList: ([1,2],["a","b"],[0.5])

import Html exposing (text)


loop : Int -> ( a, Int ) -> Maybe a -> Maybe a
loop n p b =
    if n <= 0 then
        b

    else
        let
            c =
                case p of
                    ( x, _ ) ->
                        if n > 100 then
                            Nothing

                        else
                            Just x
        in
        loop (n - 1) p c


type alias Rec a =
    { b : Maybe a, n : Int }


update : ( a, Int ) -> Rec a -> Rec a
update p r =
    if r.n <= 0 then
        r

    else
        let
            c =
                case p of
                    ( x, _ ) ->
                        if r.n > 100 then
                            Nothing

                        else
                            Just x
        in
        update p { r | b = c, n = r.n - 1 }


even : Int -> a -> List (Maybe a)
even n x =
    let
        here =
            Just x
    in
    if n <= 0 then
        [ here ]

    else
        here :: odd (n - 1) x


odd : Int -> a -> List (Maybe a)
odd n x =
    let
        here =
            Nothing
    in
    if n <= 0 then
        [ here ]

    else
        here :: even (n - 1) x


power : number -> Int -> number
power b n =
    let
        v =
            if n <= 0 then
                1

            else
                b * power b (n - 1)
    in
    v


type Tree a
    = Leaf
    | Node (Tree a) a (Tree a)


toList : Tree a -> List a
toList t =
    case t of
        Leaf ->
            []

        Node l x r ->
            let
                left =
                    toList l

                right =
                    ( x, toList r )
            in
            left ++ (Tuple.first right :: Tuple.second right)


main =
    let
        r =
            List.range 0 4

        _ =
            Debug.log "loop" (List.map (\n -> loop n ( String.fromInt n, n ) Nothing) r)

        _ =
            Debug.log "loop Just" (List.map (\n -> Maybe.withDefault "none" (loop n ( String.fromInt n, n ) (Just "x"))) r)

        _ =
            Debug.log "loop Int" (List.map (\n -> loop n ( n, n ) Nothing) r)

        _ =
            Debug.log "update" (List.map (\n -> (update ( String.fromInt n, n ) { b = Just "x", n = n }).b) r)

        _ =
            Debug.log "even" ( even 3 "s", even 2 1.5, even 1 'c' )

        _ =
            Debug.log "power" ( power 1.5 3, power 3 4 )

        _ =
            Debug.log "toList" ( toList (Node (Node Leaf 1 Leaf) 2 Leaf), toList (Node Leaf "a" (Node Leaf "b" Leaf)), toList (Node Leaf 0.5 Leaf) )
    in
    text "done"
