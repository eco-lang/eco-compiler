module StringCallbackTemplatesTest exposing (main)

{-| `String.foldl`, `foldr`, `any`, `all`, `map` and `filter` (eco: span templates,
plans/eco-span-04 P4) over ASCII, non-ASCII and astral text (a surrogate pair is one Char) and the
empty String. The folds' results pin the order of their calls (`foldl` first to last, `foldr` last
to first). The order of the other kernels' calls is not part of what eco keeps (SPAN_014: a template
walks forward even where elm/core's kernel walks back, as for `any` and `all`), so their callbacks do
not log. The callbacks are a lambda with captures, a top-level function and, for `map` and `filter`,
a function taken from a list (unknown at the call). Only ASCII is printed. Recorded from Elm on node.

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


text : String
text =
    "h\u{00E9}\u{1F600}x"


codes : String -> List Int
codes s =
    List.map Char.toCode (String.toList s)


bump : Char -> Char
bump c =
    if Char.toCode c < 0xFFFF then
        Char.fromCode (Char.toCode c + 1)

    else
        c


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
