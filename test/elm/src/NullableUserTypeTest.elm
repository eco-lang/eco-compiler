module NullableUserTypeTest exposing (main)

{-| User types with the shape of `Maybe`, one constructor without fields and one with one field, are
built, matched, compared and printed correctly.

`Compiler.MonoOpt.NullableMaybe` can represent the constructor with the field as the field itself,
and the other as a constant word. The program covers the constructor without fields declared first
(`Opt`) and second (`Opt2`), both with a record payload, and a payload that has constructors without
fields of its own (`OptDir`), whose words `NoDir` must differ from. `Opt` is also compared with
`==`, and `Opt2` printed.

-}

-- CHECK: first: [5,-1]
-- CHECK: second: [6,-1]
-- CHECK: enumPayload: ["Some Up","None"]
-- CHECK: show: [Present { x = 6 },Absent]
-- CHECK: eq: [True,False]

import Html exposing (text)


{-| A type of the shape of `Maybe` with the constructor without fields first.
-}
type Opt
    = None
    | Some { x : Int }


{-| The same with the constructor without fields second.
-}
type Opt2
    = Present { x : Int }
    | Absent


{-| An enum, whose values are constant words.
-}
type Dir
    = Up
    | Down


{-| A type of the shape of `Maybe` whose payload is an enum.
-}
type OptDir
    = NoDir
    | SomeDir Dir


{-| Returns the payload's number, or -1 for `None`.
-}
optX : Opt -> Int
optX o =
    case o of
        Some r ->
            r.x

        None ->
            -1


{-| Returns the payload's number, or -1 for `Absent`.
-}
opt2X : Opt2 -> Int
opt2X o =
    case o of
        Present r ->
            r.x

        Absent ->
            -1


{-| Returns a different String for each of the three values.
-}
showDir : OptDir -> String
showDir o =
    case o of
        SomeDir Up ->
            "Some Up"

        SomeDir Down ->
            "Some Down"

        NoDir ->
            "None"


main =
    let
        _ =
            Debug.log "first" (List.map optX [ Some { x = 5 }, None ])

        _ =
            Debug.log "second" (List.map opt2X [ Present { x = 6 }, Absent ])

        _ =
            Debug.log "enumPayload" (List.map showDir [ SomeDir Up, NoDir ])

        _ =
            Debug.log "show" [ Present { x = 6 }, Absent ]

        _ =
            Debug.log "eq" [ Some { x = 1 } == Some { x = 1 }, Some { x = 1 } == None ]
    in
    text "done"
