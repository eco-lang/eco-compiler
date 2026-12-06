module AppendFormsTest exposing (main)

{-| `++` on two Strings (plans/native-vs-js-gaps-2.md M3: two UTF-8 forms of at most 31 bytes together are
joined into a leaf allocated inline): totals of 1 to 33 bytes around the cut, a short slice and a long one (a
view) as operands, UTF-16 and empty operands, Strings decoded from Bytes, the results compared, measured and
appended again, and 200,000 appends in a loop so that collections fall between them. Recorded from Elm on
node.

-}

-- CHECK: lengths: [1,2,15,16,30,31,32,33,64]
-- CHECK: joined: ["a","ab","abcdefghijklmno","abcdefghijklmnop","abcdefghijklmnopqrstuvwxyz0123","abcdefghijklmnopqrstuvwxyz01234","abcdefghijklmnopqrstuvwxyz012345","abcdefghijklmnopqrstuvwxyz0123456"]
-- CHECK: forms: ["item-12","ab|cd","xyzxyz","[abc]","ascii+decoded",""]
-- CHECK: codes: [[104,233,108],[233,120],[128512,97]]
-- CHECK: equal: [True,True,True,False]
-- CHECK: loop: (200000,2355994)

import Bytes.Decode
import Bytes.Encode


alphabet : String
alphabet =
    "abcdefghijklmnopqrstuvwxyz0123456789"


decoded : String -> String
decoded s =
    Bytes.Decode.decode (Bytes.Decode.string (Bytes.Encode.getStringWidth s)) (Bytes.Encode.encode (Bytes.Encode.string s))
        |> Maybe.withDefault "?"


{-| `alphabet`'s first `n` units split after `k`, joined again.
-}
splitJoin : Int -> Int -> String
splitJoin n k =
    String.left k alphabet ++ String.slice k n alphabet


long : String
long =
    String.repeat 40 "abcdefgh"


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
