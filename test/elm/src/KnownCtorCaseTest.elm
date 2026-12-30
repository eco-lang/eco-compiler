module KnownCtorCaseTest exposing (main)

{-| A `case` on a value that was built just above it in the same function can be decided at compile
time (`Compiler.MonoOpt.KnownCtorCase`). These programs check that the results are right in cases
the pass folds and in cases it has to leave alone. They do not check which were folded.

  - `direct`: a `case` directly after the `let` that builds the value.
  - `helper`: the value is built by a small function, and matched by another, that can be inlined.
  - `enum`: a constructor without fields.
  - `shared`: two patterns with the same result. The branch depends on the field as well as the
    constructor, so the pass leaves it alone.
  - `nested`: a pattern on a field of a field, also left alone.
  - `callArg`: a constructor argument that is a call. The pass leaves such a `case` alone, because
    only a variable, a global, a literal or unit can stand in for a read of the field. The argument
    `x + 4` in `direct` is of this kind too, unless an earlier pass has simplified it.
  - `shadow`: another `let` stands between the value and the `case`. Its name is new, so nothing is
    in fact shadowed.

-}

-- CHECK: direct: 7
-- CHECK: helper: 12
-- CHECK: enum: "green"
-- CHECK: shared: "small"
-- CHECK: nested: 5
-- CHECK: callArg: 9
-- CHECK: shadow: 3

import Html exposing (text)


{-| Constructors with one field, two fields and none.
-}
type Work
    = WorkA Int
    | WorkB Int Int
    | Idle


{-| A type whose constructors have no fields.
-}
type Color
    = Red
    | Green
    | Blue


{-| Returns the field of a `WorkA`, the product of the fields of a `WorkB`, and 0 for `Idle`.
-}
run : Work -> Int
run w =
    case w of
        WorkA n ->
            n

        WorkB a b ->
            a * b

        Idle ->
            0


{-| Returns a `WorkB` holding `n` and 4. It is small, so that it can be inlined.
-}
makeB : Int -> Work
makeB n =
    WorkB n 4


{-| Returns "small" for 1 and 2, by two patterns, and "big" for any other number.
-}
size : Int -> String
size n =
    let
        w =
            WorkA n
    in
    case w of
        WorkA 1 ->
            "small"

        WorkA 2 ->
            "small"

        _ ->
            "big"


main =
    let
        x =
            3

        direct =
            let
                w =
                    WorkA (x + 4)
            in
            case w of
                WorkA n ->
                    n

                _ ->
                    0

        _ =
            Debug.log "direct" direct

        _ =
            Debug.log "helper" (run (makeB x))

        c =
            Green

        _ =
            Debug.log "enum"
                (case c of
                    Red ->
                        "red"

                    Green ->
                        "green"

                    Blue ->
                        "blue"
                )

        _ =
            Debug.log "shared" (size 2)

        nested =
            let
                m =
                    Just (WorkA 5)
            in
            case m of
                Just (WorkA n) ->
                    n

                _ ->
                    0

        _ =
            Debug.log "nested" nested

        _ =
            Debug.log "callArg"
                (let
                    w =
                        WorkB (x * 3) 1
                 in
                 case w of
                    WorkB a _ ->
                        a

                    _ ->
                        0
                )

        shadowed =
            let
                v =
                    1

                w =
                    WorkA v
            in
            let
                v_ =
                    v + 2
            in
            case w of
                WorkA n ->
                    n + v_ - 1

                _ ->
                    0

        _ =
            Debug.log "shadow" shadowed
    in
    text "done"
