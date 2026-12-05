module UnconsFormsTest exposing (main)

{-| `case String.uncons s of` over every flat String form, which plans/native-vs-js-gaps.md N5 reads inline
(the first code point through a span cursor, the rest a slice or UTF-8 view built in compiled code): an ASCII
literal, a UTF-8 view (decoded from Bytes, 40 bytes), a UTF-16 leaf, large Strings past the large-object
threshold (ASCII and UTF-16), a slice of a slice, one-unit Strings (the rest is empty), an astral code point
first and last, and a lone low surrogate; and a rope, which keeps the runtime calls. Each walk gives the count
of Chars and the sum of their codes, and the first step's rest is checked against `String.dropLeft`.
Recorded from Elm on node.

-}

-- CHECK: walks: [(5,532),(40,4440),(4,704),(10000,975000),(5000,1165000),(197,28151),(1,97),(1,233),(1,128512),(5,257318),(1,56832),(6000,315000)]
-- CHECK: rests: [(4,True),(39,True),(3,True),(9999,True),(4999,True),(196,True),(0,True),(0,True),(0,True),(5,True),(0,True),(5999,True)]

import Bytes.Decode
import Bytes.Encode


walk : String -> ( Int, Int ) -> ( Int, Int )
walk s ( n, sum ) =
    case String.uncons s of
        Just ( c, rest ) ->
            walk rest ( n + 1, sum + Char.toCode c )

        Nothing ->
            ( n, sum )


firstRest : String -> ( Int, Bool )
firstRest s =
    case String.uncons s of
        Just ( c, rest ) ->
            ( String.length rest, rest == String.dropLeft (String.length (String.fromChar c)) s )

        Nothing ->
            ( -1, False )


decoded : String -> String
decoded s =
    Bytes.Decode.decode (Bytes.Decode.string (Bytes.Encode.getStringWidth s)) (Bytes.Encode.encode (Bytes.Encode.string s))
        |> Maybe.withDefault ""


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    utf16 =
                        String.repeat 70 "aéb"

                    forms =
                        [ "hello"
                        , decoded (String.repeat 10 "olpq")
                        , "étéz"
                        , String.repeat 5000 "ab"
                        , String.repeat 5000 "é"
                        , String.dropLeft 3 (String.dropLeft 10 utf16)
                        , "a"
                        , "é"
                        , "😀"
                        , "😀abc😀"
                        , String.dropLeft 1 "😀"
                        , List.foldl (\i acc -> acc ++ String.fromInt (modBy 10 i)) "" (List.range 1 6000)
                        ]

                    _ =
                        Debug.log "walks" (List.map (\s -> walk s ( 0, 0 )) forms)

                    _ =
                        Debug.log "rests" (List.map firstRest forms)
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
