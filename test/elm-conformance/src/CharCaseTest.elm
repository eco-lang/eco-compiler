module CharCaseTest exposing (main)

{-| `Char.toUpper` and `Char.toLower`, which compiled native code does inline for ASCII and leaves
to the kernel for any other character.

The 128 ASCII code points are mapped both ways, and the number that change and the sum of the
results are printed: a mapping that also changed a neighbour of the letters, or missed one, would
show there. `nonAscii` maps letters whose simple and full case mappings agree, and `mapped` uses
both functions through `String.map`.

The expected values are recorded from Elm on node.

-}

-- CHECK: upperChanged: 26
-- CHECK: lowerChanged: 26
-- CHECK: upperSum: 7296
-- CHECK: lowerSum: 8960
-- CHECK: nonAscii: [201,931,1046,233,963,1078,937,969]
-- CHECK: mapped: ("HELLO, WORLD! 123","hello, world! 123")


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    codes =
                        List.range 0 127

                    chars =
                        List.map Char.fromCode codes

                    upper =
                        List.map (Char.toUpper >> Char.toCode) chars

                    lower =
                        List.map (Char.toLower >> Char.toCode) chars

                    changed xs =
                        List.length (List.filter identity (List.map2 (/=) xs codes))

                    _ =
                        Debug.log "upperChanged" (changed upper)

                    _ =
                        Debug.log "lowerChanged" (changed lower)

                    _ =
                        Debug.log "upperSum" (List.sum upper)

                    _ =
                        Debug.log "lowerSum" (List.sum lower)

                    _ =
                        Debug.log "nonAscii"
                            (List.map Char.toCode
                                (List.map Char.toUpper [ 'é', 'σ', 'ж' ]
                                    ++ List.map Char.toLower [ 'É', 'Σ', 'Ж' ]
                                    ++ [ Char.toUpper 'ω', Char.toLower 'Ω' ]
                                )
                            )

                    _ =
                        Debug.log "mapped" ( String.map Char.toUpper "Hello, World! 123", String.map Char.toLower "Hello, World! 123" )
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
