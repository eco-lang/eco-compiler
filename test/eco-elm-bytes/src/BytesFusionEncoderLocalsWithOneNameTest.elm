module BytesFusionEncoderLocalsWithOneNameTest exposing (main)

{-| Bytes fusion looks through a local variable to the encoder that a `let` bound it to. Two variables of one function can
have one name, and each must keep its own meaning.

Every case binds a name twice, in the ways that Elm allows: in two `let`s side by side, in a `let` and in the
function mapped over a list, in a `let` and in another named function, in the branches of a `case`, and by
destructuring. In "nested" an `E.encode` stands inside the encoder of another one, so that one fused loop is made while
another is.

-}

-- CHECK: sibling let: (5,"7 1 2")
-- CHECK: named function: "100 1 2 100"
-- CHECK: named function with let: "20 1 1 0 2 2 0 0 20 20 0 20 0 20 0"
-- CHECK: argument under lambda: "100 100 1 100 2 100 3 51 1 51 2 51 3"
-- CHECK: nested: "7 1 2 3 4 2 3 4"
-- CHECK: branches: ("5 5 1 2","2 1 9 1 2")
-- CHECK: destructured: "3 4 4 3 12 56 3 4"
-- CHECK: lists: "40 41 1 2 3 40 41"
-- CHECK: local functions: "4 5 6 3 6 9"

import Bytes exposing (Bytes)
import Bytes.Decode as D
import Bytes.Encode as E
import Html


show : Bytes -> String
show bytes =
    D.decode (D.loop ( Bytes.width bytes, [] ) byteStep) bytes
        |> Maybe.withDefault []
        |> String.join " "


byteStep : ( Int, List String ) -> D.Decoder (D.Step ( Int, List String ) (List String))
byteStep ( left, acc ) =
    if left <= 0 then
        D.succeed (D.Done (List.reverse acc))

    else
        D.map (\byte -> D.Loop ( left - 1, String.fromInt byte :: acc )) D.unsignedInt8


{-| `x` is a `let` in the first encoder, and the parameter of the mapped lambda in the second.
-}
siblingLet : Int -> List E.Encoder -> ( Int, String )
siblingLet n items =
    let
        width =
            let
                x =
                    E.unsignedInt8 (n * 5)
            in
            E.getStringWidth "ab" + Bytes.width (E.encode (E.sequence [ x, x, x ]))
    in
    ( width, show (E.encode (E.sequence [ E.unsignedInt8 7, E.sequence (List.map (\x -> x) items) ])) )


wrap : E.Encoder -> E.Encoder
wrap x =
    x


{-| `x` is a `let` here and the parameter of `wrap`.
-}
namedFunction : Int -> List E.Encoder -> Bytes
namedFunction n items =
    let
        x =
            E.unsignedInt8 (n * 5)
    in
    E.encode (E.sequence [ x, E.sequence (List.map wrap items), x ])


twice : E.Encoder -> E.Encoder
twice item =
    let
        x =
            E.sequence [ item, item ]
    in
    E.sequence [ x, E.unsignedInt8 0 ]


{-| `x` and `item` are `let`s here, and a `let` and the parameter of `twice`.
-}
namedFunctionWithLet : Int -> List E.Encoder -> Bytes
namedFunctionWithLet n items =
    let
        x =
            E.unsignedInt8 n

        item =
            E.unsignedInt16 Bytes.BE n
    in
    E.encode (E.sequence [ x, E.sequence (List.map twice items), item, x, twice item ])


prefixed : E.Encoder -> List Int -> E.Encoder
prefixed encoder items =
    E.sequence (List.map (\x -> E.sequence [ encoder, E.unsignedInt8 x ]) items)


{-| The argument reads the caller's `x`, and is used under the lambda's.
-}
argumentUnderLambda : Int -> List Int -> Bytes
argumentUnderLambda x items =
    let
        encoder =
            E.unsignedInt8 (x * 2)
    in
    E.encode (E.sequence [ encoder, prefixed encoder items, prefixed (E.unsignedInt8 (x + 1)) items ])


nested : List Int -> List Int -> Bytes
nested xs ys =
    E.encode
        (E.sequence
            [ E.unsignedInt8 7
            , E.sequence (List.map (\a -> E.unsignedInt8 a) xs)
            , E.unsignedInt8 (Bytes.width (E.encode (E.sequence (List.map (\a -> E.unsignedInt16 Bytes.BE a) ys))))
            , E.sequence (List.map (\a -> E.unsignedInt8 (a + 1)) xs)
            ]
        )


branches : Maybe Int -> List Int -> Bytes
branches maybe items =
    E.encode
        (E.sequence
            [ case maybe of
                Just n ->
                    let
                        x =
                            E.unsignedInt8 n
                    in
                    E.sequence [ x, x ]

                Nothing ->
                    let
                        x =
                            E.unsignedInt16 Bytes.LE 258
                    in
                    E.sequence [ x, E.unsignedInt8 9 ]
            , E.sequence (List.map (\x -> E.unsignedInt8 x) items)
            ]
        )


destructured : ( Int, Int ) -> List ( Int, Int ) -> Bytes
destructured pair items =
    let
        first =
            let
                ( a, b ) =
                    pair
            in
            E.sequence [ E.unsignedInt8 a, E.unsignedInt8 b ]

        second =
            let
                ( b, a ) =
                    pair
            in
            E.sequence [ E.unsignedInt8 a, E.unsignedInt8 b ]
    in
    E.encode (E.sequence [ first, second, E.sequence (List.map (\( a, b ) -> E.unsignedInt8 (a * 10 + b)) items), first ])


{-| Lists of encoders that are bound to one name.
-}
lists : Int -> List Int -> Bytes
lists n items =
    let
        first =
            let
                xs =
                    [ E.unsignedInt8 n, E.unsignedInt8 (n + 1) ]
            in
            E.sequence xs

        second =
            let
                xs =
                    List.map E.unsignedInt8 items
            in
            E.sequence xs
    in
    E.encode (E.sequence [ first, second, first ])


localFunctions : Int -> List Int -> Bytes
localFunctions n items =
    let
        first =
            let
                put x =
                    E.unsignedInt8 (x + n)
            in
            E.sequence (List.map put items)

        second =
            let
                put x =
                    E.unsignedInt8 (x * n)
            in
            E.sequence (List.map put items)
    in
    E.encode (E.sequence [ first, second ])


main =
    let
        items =
            [ E.unsignedInt8 1, E.unsignedInt8 2 ]

        _ =
            Debug.log "sibling let" (siblingLet 20 items)

        _ =
            Debug.log "named function" (show (namedFunction 20 items))

        _ =
            Debug.log "named function with let" (show (namedFunctionWithLet 20 items))

        _ =
            Debug.log "argument under lambda" (show (argumentUnderLambda 50 [ 1, 2, 3 ]))

        _ =
            Debug.log "nested" (show (nested [ 1, 2, 3 ] [ 9, 8 ]))

        _ =
            Debug.log "branches" ( show (branches (Just 5) [ 1, 2 ]), show (branches Nothing [ 1, 2 ]) )

        _ =
            Debug.log "destructured" (show (destructured ( 3, 4 ) [ ( 1, 2 ), ( 5, 6 ) ]))

        _ =
            Debug.log "lists" (show (lists 40 [ 1, 2, 3 ]))

        _ =
            Debug.log "local functions" (show (localFunctions 3 [ 1, 2, 3 ]))
    in
    Html.text "done"
