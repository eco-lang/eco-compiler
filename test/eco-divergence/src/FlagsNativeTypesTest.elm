module FlagsNativeTypesTest exposing (main)

{-| A program's flags may hold the types only native ports carry: a `Char`, a
`Dict`, a `Set` and a custom type.

Native flags are a value of the flags type built by the host
(plans/native-port-values.md, "Flags"). The `FLAGS` directive's JSON is turned
into that value by the test harness's JSON driver, by the conventions of decision
10: a Char a one-character string, a Dict an array of `[key, value]` pairs, a Set
an array, a custom value `{"$": "Ctor", "a": [arguments]}`.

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


type Shape
    = Circle Float
    | Empty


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
