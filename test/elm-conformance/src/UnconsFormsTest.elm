module UnconsFormsTest exposing (main)

{-| eco compiles `case String.uncons s of` to inline code that reads the first code point and shares
the rest of the String, with a separate reading for each flat form a String can have. This program
takes apart an ASCII literal, 40 ASCII characters decoded from `Bytes` (meant to be a view of the
bytes), short UTF-16 text, an ASCII and a UTF-16 String large enough for the native runtime to
allocate them as large objects, a slice of a slice, one-unit Strings (whose rest is empty), an
astral code point first and last, and a lone low surrogate.

`walks` gives, for each String, the count of its Chars and the sum of their codes. `rests` gives the
length of the first step's rest and whether it equals what `String.dropLeft` gives. The expected
output is what Elm gives on node.

Among what is not tested natively: a rope, a String kept as a tree of its pieces, which is read
through runtime calls instead. The last String, 6,000 digits appended one at a time, was meant to be
one. It is long enough for that on the JVM but not in the native runtime. `UnconsFusionTest` walks a
rope.

-}

-- CHECK: walks: [(5,532),(40,4440),(4,704),(10000,975000),(5000,1165000),(197,28151),(1,97),(1,233),(1,128512),(5,257318),(1,56832),(6000,315000)]
-- CHECK: rests: [(4,True),(39,True),(3,True),(9999,True),(4999,True),(196,True),(0,True),(0,True),(0,True),(5,True),(0,True),(5999,True)]

import Bytes.Decode
import Bytes.Encode


{-| Takes `s` apart to its end, adding to the count of Chars and the sum of their codes.
-}
walk : String -> ( Int, Int ) -> ( Int, Int )
walk s ( n, sum ) =
    case String.uncons s of
        Just ( c, rest ) ->
            walk rest ( n + 1, sum + Char.toCode c )

        Nothing ->
            ( n, sum )


{-| Returns the length of the rest after the first Char and whether it is the right text. The
empty String gives `( -1, False )`.
-}
firstRest : String -> ( Int, Bool )
firstRest s =
    case String.uncons s of
        Just ( c, rest ) ->
            ( String.length rest, rest == String.dropLeft (String.length (String.fromChar c)) s )

        Nothing ->
            ( -1, False )


{-| Returns `s` encoded as UTF-8 and decoded again, or `""` if the decoding fails.
-}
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
