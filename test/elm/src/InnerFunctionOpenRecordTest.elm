module InnerFunctionOpenRecordTest exposing (main)

{-| A record parameter such as `{ a | payload : Int }` has more fields than its type
shows, and the place of `payload` depends on them. A function in a `let` must know them
too when it takes the record out of a `Maybe`, a list or a tuple. It read the first field
instead, `nullIndex`.
-}

-- CHECK: follow: ([1,2],[1,3,9],[1,4])
-- CHECK: fromMaybe: (2,3,4)
-- CHECK: notAnnotated: (2,3,4)
-- CHECK: fromAlias: (3,4,5)
-- CHECK: fromListInside: (222,333,444)
-- CHECK: fromField: (2,3,4)
-- CHECK: fromUpdate: (7,8,9)
-- CHECK: fromCustom: (33,44,55)
-- CHECK: fromInnerResult: (2,3,4)
-- CHECK: ownNames: ((2,["s","s"],(42,"t")),(3,["s","s"],(43,"t")))

import Dict
import Html exposing (text)


type alias Candidate a =
    { a | payload : Int }


type Tagged a
    = Tagged Int a


follow : List ( Int, { a | payload : Int } ) -> List Int
follow candidates =
    let
        attempt live n =
            let
                byKey =
                    Dict.fromList live

                go key =
                    case Dict.get key byKey of
                        Just c ->
                            key :: go c.payload

                        Nothing ->
                            [ key ]
            in
            if n > 0 then
                go 1

            else
                attempt live (n + 1)
    in
    attempt candidates 0


fromMaybe : { a | payload : Int } -> Int
fromMaybe r =
    let
        m =
            Just r

        go k =
            case m of
                Just c ->
                    c.payload + k

                Nothing ->
                    k
    in
    go 0


notAnnotated r =
    let
        m =
            Just (Just r)

        go k =
            case m of
                Just (Just c) ->
                    c.payload + k

                _ ->
                    k
    in
    go 0


fromAlias : Candidate a -> Int
fromAlias r =
    let
        m =
            ( r, 1 )

        go k =
            case m of
                ( { payload }, n ) ->
                    payload + k + n
    in
    go 0


fromListInside : { a | payload : Int } -> Int
fromListInside r =
    let
        go k =
            let
                list =
                    [ r ]

                ( one, more ) =
                    ( r, [ r ] )
            in
            case ( list, more ) of
                ( c :: _, d :: _ ) ->
                    c.payload + 10 * d.payload + 100 * one.payload + k

                _ ->
                    k
    in
    go 0


fromField : { b | inner : Maybe { a | payload : Int } } -> Int
fromField r =
    let
        m =
            Just r

        go k =
            case m of
                Just c ->
                    case c.inner of
                        Just d ->
                            d.payload + k

                        Nothing ->
                            0

                Nothing ->
                    k
    in
    go 0


fromUpdate : { b | n : Int, inner : Maybe { a | payload : Int } } -> Int
fromUpdate r =
    let
        go k =
            let
                s =
                    { r | n = k }
            in
            case s.inner of
                Just c ->
                    c.payload + s.n

                Nothing ->
                    k
    in
    go 5


fromCustom : Tagged { a | payload : Int } -> Int
fromCustom t =
    let
        param k (Tagged n c) =
            c.payload + k + n

        outer k =
            case t of
                Tagged n c ->
                    c.payload + k + n
    in
    param 0 t + 10 * outer 0


fromInnerResult : { a | payload : Int } -> Int
fromInnerResult r =
    let
        attempt x n =
            let
                things =
                    [ x, x ]

                go k =
                    let
                        get () =
                            List.head things
                    in
                    case get () of
                        Just c ->
                            c.payload + k

                        Nothing ->
                            k
            in
            go n
    in
    attempt r 0


{-| The inner functions use the names `a` and `b` for types of their own.
-}
ownNames : { a | payload : Int } -> ( Int, List String, ( Int, String ) )
ownNames r =
    let
        twice : b -> List b
        twice y =
            [ y, y ]

        rs =
            twice r

        pick : b -> List b -> Int -> b
        pick default list n =
            case list of
                x :: rest ->
                    if n <= 0 then
                        x

                    else
                        pick default rest (n - 1)

                [] ->
                    default

        payloadOf : { c | payload : Int } -> Int -> Int
        payloadOf x n =
            if n > 3 then
                x.payload

            else
                payloadOf x (n + 1)
    in
    ( (pick r rs 1).payload, twice "s", ( payloadOf r 0 + payloadOf { payload = 40, aa = "x" } 0, pick "" (twice "t") 1 ) )


{-| The same function, with records of different forms.
-}
main =
    let
        record =
            { payload = 2, isMaybe = True, nullIndex = 7 }

        other =
            { payload = 3, amount = 1.5, name = "n" }

        onlyPayload =
            { payload = 4 }

        _ =
            Debug.log "follow" ( follow [ ( 1, record ) ], follow [ ( 1, other ), ( 3, { other | payload = 9 } ) ], follow [ ( 1, onlyPayload ) ] )

        _ =
            Debug.log "fromMaybe" ( fromMaybe record, fromMaybe other, fromMaybe onlyPayload )

        _ =
            Debug.log "notAnnotated" ( notAnnotated record, notAnnotated other, notAnnotated onlyPayload )

        _ =
            Debug.log "fromAlias" ( fromAlias record, fromAlias other, fromAlias onlyPayload )

        _ =
            Debug.log "fromListInside" ( fromListInside record, fromListInside other, fromListInside onlyPayload )

        _ =
            Debug.log "fromField" ( fromField { aa = 1, inner = Just record, zz = 3 }, fromField { inner = Just other }, fromField { aa = "a", inner = Just onlyPayload } )

        _ =
            Debug.log "fromUpdate" ( fromUpdate { aa = 1, n = 4, inner = Just record, zz = 3 }, fromUpdate { n = 4, inner = Just other }, fromUpdate { n = 4, b = 'c', inner = Just onlyPayload } )

        _ =
            Debug.log "fromCustom" ( fromCustom (Tagged 1 record), fromCustom (Tagged 1 other), fromCustom (Tagged 1 onlyPayload) )

        _ =
            Debug.log "fromInnerResult" ( fromInnerResult record, fromInnerResult other, fromInnerResult onlyPayload )

        _ =
            Debug.log "ownNames" ( ownNames record, ownNames other )
    in
    text "done"
