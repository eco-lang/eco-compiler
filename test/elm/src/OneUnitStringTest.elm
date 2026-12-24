module OneUnitStringTest exposing (main)

{-| Strings of one unit are right whichever function makes them and whatever String they come from.

They come from `String.fromChar`, `String.left`, `String.right` and `String.slice`, out of ASCII
Strings, a String with a non-ASCII Char and a String built by repeated `++`. The lines check their
units, equality with literals and with each other, comparison, use as `Dict` keys, and
concatenation.


## eco

Native code normally takes a one-unit ASCII String from a table of shared Strings built at start-up
instead of allocating one. A wrong entry would show in `allCodes`, which checks the 128 ASCII codes.
That the Strings are shared is not tested.

-}

import Dict

-- CHECK: allCodes: True
-- CHECK: printable: (95,True,True)
-- CHECK: slices: (True,True,True)
-- CHECK: ends: ("x","z")
-- CHECK: wideEnds: [[233],[233]]
-- CHECK: counts: [("a",5),("b",2),("c",1),("d",1),("r",2)]
-- CHECK: joins: ("h,e,y","abc",True)
-- CHECK: order: (LT,True,["a","b","c"])


{-| Returns the units of `src` as Strings of length 1, made by `String.slice`.
-}
oneUnits : String -> List String
oneUnits src =
    List.map (\i -> String.slice i (i + 1) src) (List.range 0 (String.length src - 1))


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    codes =
                        List.range 0 127

                    printable =
                        List.range 32 126

                    built =
                        List.map (\c -> String.fromChar (Char.fromCode c)) printable

                    text =
                        String.repeat 50 "abcdefghij"

                    wide =
                        "é" ++ text

                    rope =
                        List.foldl (\i acc -> acc ++ String.fromInt i ++ "-") "" (List.range 1 3000)

                    whole src =
                        String.concat (oneUnits src) == src

                    counts =
                        List.foldl (\s acc -> Dict.update s (\m -> Just (Maybe.withDefault 0 m + 1)) acc) Dict.empty (oneUnits "abracadabra")

                    _ =
                        Debug.log "allCodes"
                            (List.map (\c -> String.toList (String.fromChar (Char.fromCode c))) codes
                                == List.map (\c -> [ Char.fromCode c ]) codes
                            )

                    _ =
                        Debug.log "printable"
                            ( List.length built
                            , String.concat built == String.fromList (List.map Char.fromCode printable)
                            , List.all (\s -> String.length s == 1) built
                            )

                    _ =
                        Debug.log "slices" ( whole text, whole wide, whole rope )

                    _ =
                        Debug.log "ends" ( String.left 1 "xyz", String.right 1 "xyz" )

                    _ =
                        Debug.log "wideEnds" (List.map (String.toList >> List.map Char.toCode) [ String.left 1 "é!", String.right 1 "!é" ])

                    _ =
                        Debug.log "counts" (Dict.toList counts)

                    _ =
                        Debug.log "joins"
                            ( String.join "," (oneUnits "hey")
                            , String.fromChar 'a' ++ String.fromChar 'b' ++ "c"
                            , oneUnits "abc" == [ "a", "b", "c" ]
                            )

                    _ =
                        Debug.log "order"
                            ( compare (String.left 1 text) (String.slice 1 2 text)
                            , String.fromChar 'q' == String.slice 5 6 "abcdeqg"
                            , List.sort (oneUnits "cab")
                            )
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
