module StringCallbackTemplatesTest exposing (main)

{-| eco compiles `String.foldl`, `foldr`, `any`, `all`, `map` and `filter` to loops in the calling
code. Such a loop has to read a surrogate pair as one `Char`, in either direction. This program runs
the six over a text of ASCII, `é` and U+1F600, and `any`, `all` and `map` over the empty String.

The results of the folds depend on the order of their calls, `foldl` first to last and `foldr` last
to first. The order in which the other functions call theirs is not something eco keeps: its loop
walks forward even where elm/core's kernel walks back, as for `any` and `all`. Their callbacks
therefore do not log.

The callbacks are lambdas, one of them with a capture, top-level functions and, for `map` and
`filter`, functions taken from a list, so that the call does not name them. Only ASCII is printed.
The expected output is what Elm gives on node.

-}

-- CHECK: foldl: [104,233,128512,120]
-- CHECK: foldl: 128989
-- CHECK: foldr: [120,128512,233,104]
-- CHECK: foldr: [120,128512,233,104]
-- CHECK: any: True
-- CHECK: any empty: False
-- CHECK: all: False
-- CHECK: all empty: True
-- CHECK: map: [105,234,128512,121]
-- CHECK: map unknown: [[72,201,128512,88],[105,234,128512,121]]
-- CHECK: filter: [233,128512]
-- CHECK: filter unknown: [[104,120],[233,128512]]
-- CHECK: map empty: 0


{-| An ASCII letter, `é`, U+1F600 and another ASCII letter: four `Char`s in five units.
-}
text : String
text =
    "h\u{00E9}\u{1F600}x"


{-| Returns the code points of `s`.
-}
codes : String -> List Int
codes s =
    List.map Char.toCode (String.toList s)


{-| Returns the next `Char`, or `c` itself for one above the basic plane.
-}
bump : Char -> Char
bump c =
    if Char.toCode c < 0xFFFF then
        Char.fromCode (Char.toCode c + 1)

    else
        c


{-| Returns whether `c` is outside ASCII.
-}
nonAscii : Char -> Bool
nonAscii c =
    Char.toCode c > 127


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    k =
                        String.length text

                    _ =
                        Debug.log "foldl" (String.foldl (\c acc -> acc ++ [ Char.toCode c ]) [] text)

                    _ =
                        Debug.log "foldl" (String.foldl (\c acc -> acc + Char.toCode c + k) 0 text)

                    _ =
                        Debug.log "foldr" (String.foldr (\c acc -> acc ++ [ Char.toCode c ]) [] text)

                    _ =
                        Debug.log "foldr" (codes (String.foldr (\c acc -> acc ++ String.fromChar c) "" text))

                    _ =
                        Debug.log "any" (String.any nonAscii text)

                    _ =
                        Debug.log "any empty" (String.any nonAscii "")

                    _ =
                        Debug.log "all" (String.all (\c -> not (nonAscii c)) text)

                    _ =
                        Debug.log "all empty" (String.all nonAscii "")

                    _ =
                        Debug.log "map" (codes (String.map bump text))

                    fs =
                        [ Char.toUpper, bump ]

                    _ =
                        Debug.log "map unknown" (List.map (\f -> codes (String.map f text)) fs)

                    _ =
                        Debug.log "filter" (codes (String.filter nonAscii text))

                    ps =
                        [ \c -> Char.toCode c < 128, nonAscii ]

                    _ =
                        Debug.log "filter unknown" (List.map (\p -> codes (String.filter p text)) ps)

                    _ =
                        Debug.log "map empty" (String.length (String.map bump ""))
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
