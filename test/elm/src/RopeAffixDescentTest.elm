module RopeAffixDescentTest exposing (main)

{-| `String.startsWith` and `String.endsWith` on ropes built by repeated `++`, left-leaning (`acc ++ chunk`) and
right-leaning (`chunk ++ acc`), against the same tests on a flat copy: affixes inside one leaf, across several
leaves, and the whole string, matching and (one unit changed) not. The rope walk descends straight to the
affix's first leaf (plans/native-perf-gaps-from-jvm-study.md P8.1 A). Each line is the number of tests whose
rope answer equals the flat one, out of all, and how many of them matched.

-}

-- CHECK: leftDeep: (52,52,26)
-- CHECK: rightDeep: (52,52,26)


chunk : Int -> String
chunk i =
    String.padLeft 97 '.' (String.fromInt i) ++ "|\n"


lengths : List Int
lengths =
    [ 1, 2, 50, 98, 99, 100, 101, 198, 199, 250, 1000, 5000, 29999 ]


changeLast : String -> String
changeLast s =
    String.dropRight 1 s ++ "#"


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
