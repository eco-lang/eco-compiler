module StringCaseTest exposing (main)

{-| `String.toUpper` and `String.toLower`, inline for non-empty ASCII Strings (UTF-8 forms) since
plans/eco-span-06-eta-expand.md E4: mixed case, digits and punctuation, `""`, a single letter, a long ASCII
String, a non-ASCII (UTF-16) String and a rope, which call the kernel. Recorded from Elm on node.

-}

-- CHECK: upper: ["CONTENT-TYPE: TEXT/HTML; 1","","A","X-REQUEST-ID"]
-- CHECK: lower: ["content-type: text/html; 1","","a","x-request-id"]
-- CHECK: utf16: ([201,84,201,32,65,66,67],[233,116,233,32,97,98,99])
-- CHECK: long: (400,"ABCDEFGH","abcdefgh")
-- CHECK: rope: (409,"-MIDDLE-","-middle-")


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    words =
                        [ "Content-Type: text/HTML; 1", "", "a", "x-Request-Id" ]

                    utf16 =
                        "été ABC"

                    long =
                        String.repeat 50 "aBcDeFgH"

                    rope =
                        long ++ "-Middle-" ++ "é"

                    _ =
                        Debug.log "upper" (List.map String.toUpper words)

                    _ =
                        Debug.log "lower" (List.map String.toLower words)

                    _ =
                        Debug.log "utf16" ( List.map Char.toCode (String.toList (String.toUpper utf16)), List.map Char.toCode (String.toList (String.toLower utf16)) )

                    _ =
                        Debug.log "long" ( String.length (String.toUpper long), String.left 8 (String.toUpper long), String.right 8 (String.toLower long) )

                    _ =
                        Debug.log "rope" ( String.length (String.toLower rope), String.slice 400 408 (String.toUpper rope), String.slice 400 408 (String.toLower rope) )
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
