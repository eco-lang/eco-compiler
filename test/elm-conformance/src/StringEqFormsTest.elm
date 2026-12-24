module StringEqFormsTest exposing (main)

{-| eco keeps a String in one of several forms, and `==` on two Strings has an operation of its own
instead of the polymorphic equality. Two equal Strings in different forms must still be equal. This
program compares literals, Strings built from a list, short slices (copies) and long ones (which
share their source), UTF-16 Strings, ropes (a rope is a String kept as a tree of its pieces),
Strings decoded from `Bytes`, and the empty String made in several ways.

`eq` and `ne` are `==` and `/=` on equal `pairs`, and `unequal` and `notequal` the same on
`unequalPairs`, some of which differ in length. `uses` has the comparisons inside the callbacks of
`List.filter` and `List.sortWith`. The expected output is what Elm gives on node.

In the native runtime the String named `rope` is flat, though it was meant to be a rope. The ropes
there are the Strings it is compared with that come from `String.repeat 4000` and
`String.repeat 3999`.

-}

-- CHECK: eq: [True,True,True,True,True,True,True,True,True,True,True,True]
-- CHECK: ne: [False,False,False,False,False,False,False,False,False,False,False,False]
-- CHECK: unequal: [False,False,False,False,False,False,False,False,False,False]
-- CHECK: notequal: [True,True,True,True,True,True,True,True,True,True]
-- CHECK: uses: (["b","b"],2,["a","b","c"])

import Bytes.Decode
import Bytes.Encode


{-| Returns `s` encoded as UTF-8 and decoded again, or `"?"` if the decoding fails.
-}
decoded : String -> String
decoded s =
    Bytes.Decode.decode (Bytes.Decode.string (Bytes.Encode.getStringWidth s)) (Bytes.Encode.encode (Bytes.Encode.string s))
        |> Maybe.withDefault "?"


{-| An ASCII String of 16,000 units, flat in the native runtime.
-}
long : String
long =
    String.repeat 2000 "abcdefgh"


{-| A UTF-16 String of 16,000 units, flat in the native runtime.
-}
longWide : String
longWide =
    String.repeat 2000 "abcdéfgh"


{-| `long` twice. The native runtime keeps it flat: its `++` makes a rope when one side has at least
16,384 units or the result has more than 131,072. On the JVM, where 1,025 units are enough, it is a
rope.
-}
rope : String
rope =
    long ++ long


{-| Pairs of equal Strings, made in different ways.
-}
pairs : List ( String, String )
pairs =
    [ ( "hello", String.fromList [ 'h', 'e', 'l', 'l', 'o' ] )
    , ( "hello", String.slice 6 11 "world hello" )
    , ( String.left 300 long, String.slice 8 308 long )
    , ( "héllo", String.fromList [ 'h', 'é', 'l', 'l', 'o' ] )
    , ( String.slice 0 400 longWide, String.repeat 50 "abcdéfgh" )
    , ( rope, String.repeat 4000 "abcdefgh" )
    , ( rope, long ++ String.repeat 2000 "abcdefgh" )
    , ( decoded "plain ascii text", "plain ascii text" )
    , ( "", String.left 0 "abc" )
    , ( "", String.dropLeft 3 "abc" )
    , ( String.slice 2 2 "abc", String.fromList [] )
    , ( "😀x", String.fromList [ '😀', 'x' ] )
    ]


{-| Pairs of different Strings. Some differ only in the last character, and some only in length.
-}
unequalPairs : List ( String, String )
unequalPairs =
    [ ( "hello", "hellp" )
    , ( "hello", "hell" )
    , ( "", "a" )
    , ( "a", "" )
    , ( "héllo", "hello" )
    , ( String.left 300 long, String.slice 1 301 long )
    , ( rope, String.repeat 3999 "abcdefgh" ++ "abcdefgX" )
    , ( rope, long )
    , ( decoded "plain ascii text", "plain ascii texT" )
    , ( "😀x", "😀y" )
    ]


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    _ =
                        Debug.log "eq" (List.map (\( a, b ) -> a == b) pairs)

                    _ =
                        Debug.log "ne" (List.map (\( a, b ) -> a /= b) pairs)

                    _ =
                        Debug.log "unequal" (List.map (\( a, b ) -> a == b) unequalPairs)

                    _ =
                        Debug.log "notequal" (List.map (\( a, b ) -> a /= b) unequalPairs)

                    _ =
                        Debug.log "uses"
                            ( List.filter (\s -> s == "b") [ "a", "b", "c", String.fromList [ 'b' ] ]
                            , List.length (List.filter (\s -> s /= String.left 1 "abc") [ "a", "b", "c" ])
                            , List.sortWith
                                (\a b ->
                                    if a == b then
                                        EQ

                                    else
                                        compare a b
                                )
                                [ "c", "a", "b" ]
                            )
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
