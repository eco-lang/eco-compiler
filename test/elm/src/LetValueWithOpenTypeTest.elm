module LetValueWithOpenTypeTest exposing (main)

{-| A value bound by a `let` whose own type has a type variable, as `{ a = Nothing, n = 1 }` has,
where only the uses of the value say what the variable is.

The compiler makes a version of the value for each type it is used at. `both` uses one at two types,
and `three` one inside another. `succeed` gives back a function in a constructor, and `narrow` passes
a record to a function that asks for some of its fields only.

A value used at two types can be computed twice, and a `Debug.log` in it then prints twice. This test
only checks that the line is there.

The expected values are recorded from Elm on node.

-}

-- CHECK: one: "none3"
-- CHECK: computed: 3
-- CHECK: both: ("none3",3)
-- CHECK: three: ("none3",3,0)
-- CHECK: succeed Int: ("x",4)
-- CHECK: succeed Float: (1,0.5)
-- CHECK: succeed String: (2.5,"s")
-- CHECK: narrow: (7,8)
-- CHECK: unused: 8

import Html exposing (text)


s : { a : Maybe String, n : Int } -> String
s r =
    Maybe.withDefault "none" r.a ++ String.fromInt r.n


i : { a : Maybe Int, n : Int } -> Int
i r =
    Maybe.withDefault 0 r.a + r.n


one : Int -> String
one k =
    let
        r =
            { a = Nothing, n = k }
    in
    s r


both : Int -> ( String, Int )
both k =
    let
        r =
            { a = Nothing, n = Debug.log "computed" k }
    in
    ( s r, i r )


three : Int -> ( String, Int, Int )
three k =
    let
        inner =
            { a = Nothing, n = k }

        outer =
            ( inner, [] )
    in
    ( s (Tuple.first outer), i (Tuple.first outer), List.length (Tuple.second outer) )


type State s a
    = State (s -> ( a, s ))


run : s -> State s a -> ( a, s )
run x (State f) =
    f x


succeed : a -> State s a
succeed a =
    let
        v =
            State (\x -> ( a, x ))
    in
    v


andThen : (a -> State s b) -> State s a -> State s b
andThen k (State f) =
    let
        v =
            State
                (\x ->
                    let
                        ( a, y ) =
                            f x
                    in
                    run y (k a)
                )
    in
    v


narrow : Int -> ( Int, Int )
narrow k =
    let
        count : { x | n : Int } -> Int
        count r =
            r.n

        r0 =
            { a = Nothing, n = k, z = [] }
    in
    ( count r0, count { r0 | n = k + 1 } )


unused : Int -> Int
unused k =
    let
        r =
            { a = Nothing, b = [], n = k }
    in
    r.n


main =
    let
        _ =
            Debug.log "one" (one 3)

        _ =
            Debug.log "both" (both 3)

        _ =
            Debug.log "three" (three 3)

        _ =
            Debug.log "succeed Int" (run 4 (succeed "x"))

        _ =
            Debug.log "succeed Float" (run 0.5 (succeed 1))

        _ =
            Debug.log "succeed String" (run "s" (andThen (\a -> succeed (a + 1)) (succeed 1.5)))

        _ =
            Debug.log "narrow" (narrow 7)

        _ =
            Debug.log "unused" (unused 8)
    in
    text "done"
