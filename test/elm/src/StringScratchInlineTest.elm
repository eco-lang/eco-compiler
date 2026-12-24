module StringScratchInlineTest exposing (main)

{-| `String.map` and `String.filter` build the right String from ASCII Chars, from other Chars of
one unit, and from Chars of two.


## eco

Native code collects the units of the result in a per-thread buffer, the String unit scratch, and
makes the String from it at the end. A push is inline when the Char is one unit and the buffer has
room. A surrogate pair or a full buffer goes through a call. The buffer's address is read again at
each push, since a callback may push to the same buffer and make it grow.

The lines cover ASCII, other one-unit Chars and Chars that need a surrogate pair; a callback that
turns one Char of an ASCII String into a non-ASCII one, of one unit and of two; a callback that runs
a `String.map` of its own; and a result of 12,000 units, longer than the 4,096 the buffer starts
with.

-}

-- CHECK: ascii: "HELLO, WORLD"
-- CHECK: latin: "ÉCOLE ÜBER"
-- CHECK: astral: "a𐐀b𐐁c"
-- CHECK: widen: ("abcé","ab𝔸d")
-- CHECK: filter: ("hllo","éè","𐐨𐐩")
-- CHECK: nested: "X1X2X3"
-- CHECK: long: (12000,"ZZZ","ZZZ")


{-| Returns `c`, but a non-ASCII Char of one unit for `'d'`.
-}
widenAt : Char -> Char
widenAt c =
    if c == 'd' then
        'é'

    else
        c


{-| Returns `c`, but a Char of two units for `'c'`.
-}
astralAt : Char -> Char
astralAt c =
    if c == 'c' then
        '𝔸'

    else
        c


{-| Returns `c` in upper case if it is an `x`, which it finds out with a nested `String.map`.
-}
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
