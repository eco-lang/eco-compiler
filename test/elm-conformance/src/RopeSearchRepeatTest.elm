module RopeSearchRepeatTest exposing (main)

{-| `String.indexes`, `String.split` and `String.contains` run again and again on long ropes
(plans/native-vs-js-gaps-2.md M1: from its second search on, a rope of at least 4,096 units is searched
through its flat copy): an ASCII rope (a UTF-8 copy), one with `é` and `ö` (a UTF-16 copy) and a rope of
both, each probed four times in turn, with needles inside the halves, across the join of two halves and
absent. Recorded from Elm on node.

-}

-- CHECK: ascii: (True,([3400,1,1700,0,1699],([16998],(3401,[(9,909),(9,909),(9,990),(0,0)]),(True,False))))
-- CHECK: wide: (True,([3400,1,1700,1700,1699],([16998],(3401,[(9,1041),(9,1041),(9,1125),(0,0)]),(True,False))))
-- CHECK: mixed: (True,([6800,2,3400,1700,3398],([16998,50998],(6801,[(9,909),(9,909),(9,1125),(0,0)]),(True,False))))


ascii : String
ascii =
    String.repeat 1700 "abcdefghi|" ++ String.repeat 1700 "jklmnopqr|"


wide : String
wide =
    String.repeat 1700 "abcdéfghi|" ++ String.repeat 1700 "jklmnöpqr|"


mixed : String
mixed =
    ascii ++ wide


{-| A part as its length and the sum of its code points (the output stays ASCII).
-}
digest : String -> ( Int, Int )
digest p =
    ( String.length p, String.foldl (\c a -> a + Char.toCode c) 0 p )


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
