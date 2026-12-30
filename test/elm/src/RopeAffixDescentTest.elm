module RopeAffixDescentTest exposing (main)

{-| `String.startsWith` and `String.endsWith` give the same answer for a String built by repeated
`++` as for a flat copy of it.


## eco

`++` can build a _rope_, a tree whose leaves are flat Strings. To compare an affix, the runtime goes
straight down the tree to the leaf where the affix starts, and on through the leaves it covers. The
program builds a rope that leans left (`acc ++ chunk`) and one that leans right (`chunk ++ acc`).
The affixes lie within one chunk, end near a chunk's end, cover several chunks, or are the whole
String, and each is also tried with one unit changed, which must not match.

A second search in a row of the same long rope makes a flat copy, which later searches of that rope
use. So in native code most of these tests read the copy, and few walk the tree.

Each line gives the number of tests in which rope and flat copy agree, the number of tests, and the
number in which the rope matched.

-}

-- CHECK: leftDeep: (52,52,26)
-- CHECK: rightDeep: (52,52,26)


{-| Returns the `i`th chunk: 99 units, that is `i` padded with dots, a bar and a newline.
-}
chunk : Int -> String
chunk i =
    String.padLeft 97 '.' (String.fromInt i) ++ "|\n"


{-| The affix lengths to try, some of them at or next to a multiple of the chunk length. The last is
longer than the whole String and is left out by `affixTests`.
-}
lengths : List Int
lengths =
    [ 1, 2, 50, 98, 99, 100, 101, 198, 199, 250, 1000, 5000, 29999 ]


{-| Returns `s` with its last unit replaced by `#`, which no chunk contains.
-}
changeLast : String -> String
changeLast s =
    String.dropRight 1 s ++ "#"


{-| Returns how many tests gave the same answer for `rope` as for `flat`, how many there were, and
how many matched on `rope`. The affixes are cut from `flat`, at each of `lengths` that fits and at
the full length.
-}
affixTests : String -> String -> ( Int, Int, Int )
affixTests rope flat =
    let
        n =
            String.length flat

        ks =
            List.filter (\k -> k <= n) (lengths ++ [ n ])

        one k =
            let
                p =
                    String.left k flat

                s =
                    String.right k flat
            in
            [ ( String.startsWith p rope, String.startsWith p flat )
            , ( String.startsWith (changeLast p) rope, String.startsWith (changeLast p) flat )
            , ( String.endsWith s rope, String.endsWith s flat )
            , ( String.endsWith ("#" ++ String.dropLeft 1 s) rope, String.endsWith ("#" ++ String.dropLeft 1 s) flat )
            ]

        results =
            List.concatMap one ks
    in
    ( List.length (List.filter (\( a, b ) -> a == b) results)
    , List.length results
    , List.length (List.filter Tuple.first results)
    )


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    leftRope =
                        List.foldl (\i acc -> acc ++ chunk i) "" (List.range 1 300)

                    rightRope =
                        List.foldl (\i acc -> chunk i ++ acc) "" (List.range 1 300)

                    flatOf r =
                        String.fromList (String.toList r)

                    _ =
                        Debug.log "leftDeep" (affixTests leftRope (flatOf leftRope))

                    _ =
                        Debug.log "rightDeep" (affixTests rightRope (flatOf rightRope))
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
