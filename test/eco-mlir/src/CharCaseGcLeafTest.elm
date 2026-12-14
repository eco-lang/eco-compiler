module CharCaseGcLeafTest exposing (main)

{-| `Char.toUpper` and `Char.toLower` on a Char that is not a literal compile to an inline ASCII case and a call of
the kernel for other code points. That kernel maps one scalar to another through a static table and never
allocates, so its declaration is a gc-leaf (`eco.gc_leaf`), and the wrapper around the call needs no statepoint
(plans/native-perf-gaps-from-jvm-study.md P2.1). Before, the call was registered without reading the kernel facts
table, so the declaration was never a gc-leaf.

The results check the case mappings themselves, on ASCII, Latin-1, Greek and an astral code point.

-}

-- CHECK: upper: "HÉLLO ΣΑΣ 𐐀"
-- CHECK: lower: "héllo σασ 𐐨"
-- CHECK: chars: ['É','Σ','a']
-- CHECK-MODE: optimized
-- CHECK-MLIR: func.func private @Elm_Kernel_Char_toUpper(%arg0: i32) -> i32 attributes {eco.gc_leaf,
-- CHECK-MLIR: func.func private @Elm_Kernel_Char_toLower(%arg0: i32) -> i32 attributes {eco.gc_leaf,


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    s =
                        "héllo σας 𐐨"

                    _ =
                        Debug.log "upper" (String.map Char.toUpper s)

                    _ =
                        Debug.log "lower" (String.map Char.toLower (String.map Char.toUpper s))

                    _ =
                        Debug.log "chars" (List.map Char.toUpper [ 'é', 'σ' ] ++ List.map Char.toLower [ 'A' ])
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
