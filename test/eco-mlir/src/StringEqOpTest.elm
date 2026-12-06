module StringEqOpTest exposing (main)

{-| `==` and `/=` on two Strings become `eco.string.eq` (plans/native-vs-js-gaps-2.md M4), the gc-leaf
`eco_string_eq`, not `eco.value.eq` and the polymorphic `Elm_Kernel_Utils_equal`; `==` on two lists of
Strings stays polymorphic. elm-conformance's StringEqFormsTest checks the results across String forms.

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
