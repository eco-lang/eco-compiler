module AppendFormsTest exposing (main)

{-| `++` on two Strings, over the forms a String can take in memory.

Two ASCII Strings held one byte to a character, of 1 to 31 bytes together, are joined inline by
compiled native code, and any other pair goes to the runtime. A wrong cut between the two, or a form
read as another, would give a String with wrong or missing characters. The rows are:

  - `lengths` and `joined`: totals of 1 to 33 bytes, on both sides of that cut, and one long String
    with an empty one;
  - `forms`: operands that are short slices, one of them cut from a longer slice, Strings decoded
    from Bytes, and empty Strings, some of the results appended to again;
  - `codes`: operands that are not ASCII, printed as code points;
  - `equal`: results compared with the same text made another way, and one unequal pair;
  - `loop`: 200,000 rounds of appends, so that collections fall between them.

The expected values are recorded from Elm on node.

-}

-- CHECK: lengths: [1,2,15,16,30,31,32,33,64]
-- CHECK: joined: ["a","ab","abcdefghijklmno","abcdefghijklmnop","abcdefghijklmnopqrstuvwxyz0123","abcdefghijklmnopqrstuvwxyz01234","abcdefghijklmnopqrstuvwxyz012345","abcdefghijklmnopqrstuvwxyz0123456"]
-- CHECK: forms: ["item-12","ab|cd","xyzxyz","[abc]","ascii+decoded",""]
-- CHECK: codes: [[104,233,108],[233,120],[128512,97]]
-- CHECK: equal: [True,True,True,False]
-- CHECK: loop: (200000,2355994)

import Bytes.Decode
import Bytes.Encode


{-| The 36 ASCII characters that `splitJoin` cuts its operands from.
-}
alphabet : String
alphabet =
    "abcdefghijklmnopqrstuvwxyz0123456789"


{-| Returns `s` after encoding it to Bytes and decoding it again, or `"?"` if that fails.
-}
decoded : String -> String
decoded s =
    Bytes.Decode.decode (Bytes.Decode.string (Bytes.Encode.getStringWidth s)) (Bytes.Encode.encode (Bytes.Encode.string s))
        |> Maybe.withDefault "?"


{-| Returns the first `n` characters of `alphabet`, cut after `k` and joined again with `++`.
-}
splitJoin : Int -> Int -> String
splitJoin n k =
    String.left k alphabet ++ String.slice k n alphabet


{-| A String of 320 ASCII characters, too long for the inline join.
-}
long : String
long =
    String.repeat 40 "abcdefgh"


{-| Returns the number of rounds from `i` up to 200,000, added to `count`, and a checksum of the
lengths of the Strings each round appends, added to `sum`.
-}
loop : Int -> Int -> Int -> ( Int, Int )
loop i count sum =
    if i >= 200000 then
        ( count, sum )

    else
        let
            s =
                "n" ++ String.fromInt (modBy 1000 i)
        in
        loop (i + 1) (count + 1) (sum + String.length (s ++ s ++ "!") + modBy 7 i)


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    _ =
                        Debug.log "lengths" (List.map String.length [ "a", "a" ++ "b", splitJoin 15 7, splitJoin 16 8, splitJoin 30 1, splitJoin 31 30, splitJoin 32 16, splitJoin 33 3, long ++ String.left 0 "x" |> String.left 64 ])

                    _ =
                        Debug.log "joined" [ "" ++ "a", "a" ++ "b", splitJoin 15 7, splitJoin 16 8, splitJoin 30 1, splitJoin 31 30, splitJoin 32 16, splitJoin 33 3 ]

                    _ =
                        Debug.log "forms"
                            [ "item-" ++ String.fromInt 12
                            , String.slice 0 2 long ++ "|" ++ String.slice 10 12 long |> String.replace "ab|" "ab|" |> (\x -> String.left 3 x ++ "cd")
                            , String.slice 5 8 (String.slice 100 300 (String.repeat 50 "xyzxyz")) ++ "xyz"
                            , "[" ++ String.slice 0 3 long ++ "]"
                            , decoded "ascii" ++ "+" ++ decoded "decoded"
                            , "" ++ ""
                            ]

                    _ =
                        Debug.log "codes"
                            (List.map (String.toList >> List.map Char.toCode)
                                [ "h" ++ "él", "é" ++ "x", "😀" ++ "a" ]
                            )

                    _ =
                        Debug.log "equal"
                            [ ("ab" ++ "cd") == "abcd"
                            , (String.left 10 alphabet ++ String.dropLeft 10 (String.left 31 alphabet)) == String.left 31 alphabet
                            , ("x" ++ String.repeat 31 "y") == ("xy" ++ String.repeat 30 "y")
                            , ("ab" ++ "c") == "abd"
                            ]

                    _ =
                        Debug.log "loop" (loop 0 0 0)
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
