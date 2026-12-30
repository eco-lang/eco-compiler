module CharCaseGcLeafTest exposing (main)

{-| `Char.toUpper` and `Char.toLower` map ASCII, Latin-1 and Greek letters, and a letter outside the
Basic Multilingual Plane, to their simple case mappings.

The final sigma `ς` becomes `Σ` in upper case, and lower-casing that gives `σ`, not `ς`.


## eco

An ASCII Char is mapped inline, and the kernel is called for any other. That kernel function looks
the Char up in a static table and does not allocate, so no garbage collection can happen during the
call. The CHECK-MLIR lines assert that both kernel declarations say so with `eco.gc_leaf`, which
spares the call the bookkeeping that a possible collection needs.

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
