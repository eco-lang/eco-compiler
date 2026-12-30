module FlagsNativeTypesTest exposing (main)

{-| A native program's flags may hold types that Elm's flags and ports reject: a `Char`, a `Dict`, a
`Set` and a custom type. The host builds native flags as a value of the flags type.

The test harness builds that value from the JSON of the `FLAGS` line. There a `Char` is a string of
one character, a `Dict` an array of `[key, value]` pairs, a `Set` an array, and a custom value
`{"$": "Ctor", "a": [arguments]}`. The `Dict` keys are given out of order and the `Set` has a
duplicate, so the printed values also show that both were built properly.

-}

-- DIVERGENCE: Elm 0.19.1 rejects these flags types with BAD FLAGS
-- SKIP-AOT: needs `-- FLAGS:` JSON, which only the JIT harness can inject
-- FLAGS: {"c":"é","d":[["b",2],["a",1]],"s":[3,1,3],"shape":{"$":"Circle","a":[1.5]},"none":{"$":"Empty"}}
-- CHECK: FlagsNativeTypesTest c: 'é'
-- CHECK: FlagsNativeTypesTest d: Dict.fromList [("a",1),("b",2)]
-- CHECK: FlagsNativeTypesTest s: Set.fromList [1,3]
-- CHECK: FlagsNativeTypesTest shape: Circle 1.5
-- CHECK: FlagsNativeTypesTest none: Empty

import Dict exposing (Dict)
import Platform
import Set exposing (Set)


{-| A custom type with one constructor that has an argument and one that has none.
-}
type Shape
    = Circle Float
    | Empty


{-| The program's flags. `shape` and `none` hold one constructor of `Shape` each.
-}
type alias Flags =
    { c : Char
    , d : Dict String Int
    , s : Set Int
    , shape : Shape
    , none : Shape
    }


main : Program Flags () ()
main =
    Platform.worker
        { init =
            \flags ->
                let
                    _ =
                        Debug.log "FlagsNativeTypesTest c" flags.c

                    _ =
                        Debug.log "FlagsNativeTypesTest d" flags.d

                    _ =
                        Debug.log "FlagsNativeTypesTest s" flags.s

                    _ =
                        Debug.log "FlagsNativeTypesTest shape" flags.shape

                    _ =
                        Debug.log "FlagsNativeTypesTest none" flags.none
                in
                ( (), Cmd.none )
        , update = \_ model -> ( model, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
