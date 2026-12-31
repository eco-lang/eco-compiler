module BytesFusionDecoderLocalsWithOneNameTest exposing (main)

{-| Bytes fusion looks through a local variable to the decoder, or the length or count of one, that a `let` bound it to. Two
variables of one function can have one name, and each must keep its own meaning.

Every case binds a name twice: by `let`s side by side, by a `let` and the parameter of an `andThen` callback, by
callbacks inside one another, by a caller and a function that is inlined into it, and by destructuring. "length by pair" and "value by pair" read what a destructuring
inside the argument of `D.decode` binds.

-}

-- CHECK: sibling let: (13,Just [3,2,66,67,14])
-- CHECK: two lengths: Just ("AB","CDE")
-- CHECK: argument under lambda: Just 85043
-- CHECK: nested callbacks: Just "AB42"
-- CHECK: length by pair: (Just 5,Just 2)
-- CHECK: value by pair: (Just 10,Just 2)
-- CHECK: branches: (Just (105,3),Just (1283,2))
-- CHECK: loops: Just ([5,3],[66,67])
-- CHECK: values: Just (25,33)

import Bytes exposing (Bytes)
import Bytes.Decode as D
import Bytes.Encode as E
import Html


{-| `n` is a `let` in `first`, and the parameter that holds the count of the loop.
-}
siblingLet : Int -> Bytes -> ( Int, Maybe (List Int) )
siblingLet i bytes =
    let
        first =
            let
                n =
                    3
            in
            if i > 100 then
                n

            else
                n * i + modBy n i
    in
    ( first
    , D.decode
        (D.andThen
            (\n ->
                D.loop ( n, [] )
                    (\( k, xs ) ->
                        if k <= 0 then
                            D.succeed (D.Done (List.reverse xs))

                        else
                            D.map (\x -> D.Loop ( k - 1, x :: xs )) D.unsignedInt8
                    )
            )
            D.unsignedInt8
        )
        bytes
    )


countLoop : Int -> D.Decoder (List Int)
countLoop count =
    D.loop ( count, [] )
        (\( k, xs ) ->
            if k <= 0 then
                D.succeed (D.Done (List.reverse xs))

            else
                D.map (\x -> D.Loop ( k - 1, x :: xs )) D.unsignedInt8
        )


twoLengths : Int -> D.Decoder ( String, String )
twoLengths k =
    D.map2 Tuple.pair
        (let
            n =
                k + 1
         in
         D.string n
        )
        (let
            n =
                k + 2
         in
         D.string n
        )


addTo : Int -> D.Decoder Int -> D.Decoder Int
addTo v decoder =
    D.map (\x -> x + v) decoder


{-| The argument `x * 2` is used under a lambda whose parameter is `x`.
-}
argumentUnderLambda : Int -> D.Decoder Int
argumentUnderLambda x =
    D.map2 (\a b -> a * 1000 + b) (addTo (x * 2) D.unsignedInt8) (D.map (\y -> y + x) D.unsignedInt8)


appendNumber : Int -> D.Decoder String -> D.Decoder String
appendNumber v decoder =
    D.andThen (\n -> D.map (\s -> s ++ String.fromInt (n * 10 + v)) decoder) D.unsignedInt8


{-| Both callbacks have the parameter `n`, and the decoder made under the outer one runs under the inner one.
-}
nestedCallbacks : D.Decoder String
nestedCallbacks =
    D.andThen (\n -> appendNumber n (D.string n)) D.unsignedInt8


lengthByPair : Int -> Bytes -> Maybe Int
lengthByPair n bytes =
    D.decode
        (let
            ( k, _ ) =
                ( if n > 4 then
                    n

                  else
                    n + 1
                , n * 2
                )
         in
         D.map Bytes.width (D.bytes k)
        )
        bytes


valueByPair : Int -> Bytes -> Maybe Int
valueByPair n bytes =
    D.decode
        (let
            ( k, x ) =
                ( n * 2
                , if n > 4 then
                    n

                  else
                    n + 1
                )
         in
         D.map
            (\y ->
                if y > 4 then
                    k

                else
                    x
            )
            D.unsignedInt8
        )
        bytes


branches : Maybe Int -> D.Decoder ( Int, Int )
branches maybe =
    D.map2 Tuple.pair
        (case maybe of
            Just n ->
                D.map (\x -> x + n) D.unsignedInt8

            Nothing ->
                let
                    n =
                        D.unsignedInt16 Bytes.BE
                in
                n
        )
        (let
            n =
                D.signedInt8
         in
         n
        )


loops : D.Decoder ( List Int, List Int )
loops =
    D.map2 Tuple.pair
        (let
            n =
                2
         in
         countLoop n
        )
        (D.andThen (\n -> countLoop n) D.unsignedInt8)


values : Int -> D.Decoder ( Int, Int )
values k =
    D.map2 Tuple.pair
        (let
            n =
                k * 2
         in
         D.map (\x -> x + n) D.unsignedInt8
        )
        (let
            n =
                k * 3
         in
         D.andThen (\x -> D.succeed (x + n)) D.unsignedInt8
        )


main =
    let
        bytes =
            E.encode (E.sequence (List.map E.unsignedInt8 [ 5, 3, 2, 66, 67, 14, 15, 16, 17 ]))

        letters =
            E.encode (E.sequence (List.map E.unsignedInt8 [ 2, 4, 65, 66, 67, 68, 69 ]))

        _ =
            Debug.log "sibling let" (siblingLet 4 bytes)

        _ =
            Debug.log "two lengths" (D.decode (twoLengths 1) (E.encode (E.string "ABCDEF")))

        _ =
            Debug.log "argument under lambda" (D.decode (argumentUnderLambda 40) bytes)

        _ =
            Debug.log "nested callbacks" (D.decode nestedCallbacks letters)

        _ =
            Debug.log "length by pair" ( lengthByPair 5 bytes, lengthByPair 1 bytes )

        _ =
            Debug.log "value by pair" ( valueByPair 5 bytes, valueByPair 1 bytes )

        _ =
            Debug.log "branches" ( D.decode (branches (Just 100)) bytes, D.decode (branches Nothing) bytes )

        _ =
            Debug.log "loops" (D.decode loops bytes)

        _ =
            Debug.log "values" (D.decode (values 10) bytes)
    in
    Html.text "done"
