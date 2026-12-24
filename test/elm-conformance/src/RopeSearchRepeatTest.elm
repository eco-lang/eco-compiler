module RopeSearchRepeatTest exposing (main)

{-| A rope is a String that eco keeps as a tree of the pieces it was joined from. The native runtime
searches a rope in place the first time, and one of at least 4,096 units that is searched again
through a flat copy that it caches. The two ways must find the same matches, and a cached copy must
not be taken for that of another rope.

The program searches three ropes with `String.indexes`, `String.split` and `String.contains`:
`ascii`, whose flat copy is UTF-8, `wide`, whose copy is UTF-16, and `mixed`, which joins the two.
It goes round them four times in turn. The needles lie inside a half, span the join of two halves,
or are absent. Each line checks that the four rounds agree and what the first one found. The
expected output is what Elm gives on node.

-}

-- CHECK: ascii: (True,([3400,1,1700,0,1699],([16998],(3401,[(9,909),(9,909),(9,990),(0,0)]),(True,False))))
-- CHECK: wide: (True,([3400,1,1700,1700,1699],([16998],(3401,[(9,1041),(9,1041),(9,1125),(0,0)]),(True,False))))
-- CHECK: mixed: (True,([6800,2,3400,1700,3398],([16998,50998],(6801,[(9,909),(9,909),(9,1125),(0,0)]),(True,False))))


{-| A rope of two ASCII halves of 17,000 units. Each half is long enough for `++` not to copy it.
-}
ascii : String
ascii =
    String.repeat 1700 "abcdefghi|" ++ String.repeat 1700 "jklmnopqr|"


{-| A rope of the same shape as `ascii`, with an `é` in each part of one half and an `ö` in the
other.
-}
wide : String
wide =
    String.repeat 1700 "abcdéfghi|" ++ String.repeat 1700 "jklmnöpqr|"


{-| A rope of the two ropes `ascii` and `wide`.
-}
mixed : String
mixed =
    ascii ++ wide


{-| Returns the length of a part and the sum of its code points, so that the output stays ASCII.
-}
digest : String -> ( Int, Int )
digest p =
    ( String.length p, String.foldl (\c a -> a + Char.toCode c) 0 p )


{-| Returns the number of matches of five needles, the indexes of the one that spans the join, the
number of parts between bars with digests of the first and last two, and two `contains` results.
-}
probe : String -> ( List Int, ( List Int, ( Int, List ( Int, Int ) ), ( Bool, Bool ) ) )
probe s =
    let
        parts =
            String.split "|" s
    in
    ( List.map (\nd -> List.length (String.indexes nd s)) [ "|", "i|j", "q", "é", "ghi|abcd" ]
    , ( String.indexes "i|j" s
      , ( List.length parts, List.map digest (List.take 2 parts ++ List.drop (List.length parts - 2) parts) )
      , ( String.contains "i|j" s, String.contains "zz" s )
      )
    )


{-| Returns whether all of one rope's results are equal, and the first of them.
-}
rounds : List ( List Int, ( List Int, ( Int, List ( Int, Int ) ), ( Bool, Bool ) ) ) -> ( Bool, ( List Int, ( List Int, ( Int, List ( Int, Int ) ), ( Bool, Bool ) ) ) )
rounds rs =
    case rs of
        first :: _ ->
            ( List.all ((==) first) rs, first )

        [] ->
            ( False, ( [], ( [], ( 0, [] ), ( False, False ) ) ) )


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    all =
                        List.map (\_ -> [ probe ascii, probe wide, probe mixed ]) (List.range 1 4)

                    pick i =
                        List.filterMap (List.head << List.drop i) all

                    _ =
                        Debug.log "ascii" (rounds (pick 0))

                    _ =
                        Debug.log "wide" (rounds (pick 1))

                    _ =
                        Debug.log "mixed" (rounds (pick 2))
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
