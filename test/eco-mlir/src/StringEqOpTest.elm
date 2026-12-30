module StringEqOpTest exposing (main)

{-| `==` and `/=` on two Strings should compile to `eco.string.eq`, and not to the general equality
of two values, which gives the same answers. The CHECK-MLIR line checks that the op is there.
`strings` checks both operators on equal and unequal Strings, and `lists` checks `==` on lists of
Strings, which keeps the general equality. Other forms of String are compared in
test/elm-conformance/src/StringEqFormsTest.elm.
-}

-- CHECK-MLIR: eco.string.eq
-- CHECK: strings: [True,False,True,False]
-- CHECK: lists: [True,False]


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    a =
                        String.fromList [ 'a', 'b' ]

                    _ =
                        Debug.log "strings" [ a == "ab", a == "abc", a /= "abc", a /= "ab" ]

                    _ =
                        Debug.log "lists" [ [ a ] == [ "ab" ], [ a ] == [ "x" ] ]
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
