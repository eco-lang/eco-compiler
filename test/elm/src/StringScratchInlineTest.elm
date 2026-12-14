module StringScratchInlineTest exposing (main)

{-| `String.map` and `String.filter` build their result on the String unit scratch, pushed to inline
(plans/native-perf-gaps-from-jvm-study.md P4.2): one unit per push on the fast path, a surrogate pair or a full
buffer through the call. Covered: ASCII, non-ASCII and astral input; a callback that widens an ASCII String
mid-way (to a non-ASCII code point and to an astral one); a callback that runs a nested `String.map`, which pushes
to the same scratch; and a result longer than the first buffer.

-}

-- CHECK: ascii: "HELLO, WORLD"
-- CHECK: latin: "ÉCOLE ÜBER"
-- CHECK: astral: "a𐐀b𐐁c"
-- CHECK: widen: ("abcé","ab𝔸d")
-- CHECK: filter: ("hllo","éè","𐐨𐐩")
-- CHECK: nested: "X1X2X3"
-- CHECK: long: (12000,"ZZZ","ZZZ")


widenAt : Char -> Char
widenAt c =
    if c == 'd' then
        'é'

    else
        c


astralAt : Char -> Char
astralAt c =
    if c == 'c' then
        '𝔸'

    else
        c


nestedMap : Char -> Char
nestedMap c =
    if String.map Char.toUpper (String.fromChar c) == "X" then
        'X'

    else
        c


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    long =
                        String.map (\_ -> 'Z') (String.repeat 4000 "abc")

                    _ =
                        Debug.log "ascii" (String.map Char.toUpper "hello, world")

                    _ =
                        Debug.log "latin" (String.map Char.toUpper "école über")

                    _ =
                        Debug.log "astral" (String.map (\c -> if c == '𐐨' then '𐐀' else if c == '𐐩' then '𐐁' else c) "a𐐨b𐐩c")

                    _ =
                        Debug.log "widen" ( String.map widenAt "abcd", String.map astralAt "abcd" )

                    _ =
                        Debug.log "filter" ( String.filter (\c -> c /= 'e') "hello", String.filter (\c -> c /= 'a') "éaè", String.filter (\c -> c /= 'x') "𐐨x𐐩" )

                    _ =
                        Debug.log "nested" (String.map nestedMap "x1x2x3")

                    _ =
                        Debug.log "long" ( String.length long, String.left 3 long, String.right 3 long )
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
