module DebugValueContextTest exposing (main)

{-| `Debug.toString` used as a value where the surrounding code does not fix its
argument type at the point of use: bound by `let` and applied later, stored in a
record field, in a list, and chosen by an `if`.

## eco

`Compiler.PreMono.TypedDebugValues` rewrites each of these values into a lambda,
whose parameter type monomorphization fixes from the context. Here the context
fixes it later than at the use. Monomorphization must still resolve the
parameter to `Box`, so that each value prints with its constructor.

-}

-- CHECK: letBound: "Box 1"
-- CHECK: field: "Box 2"
-- CHECK: listed: ["Box 3"]
-- CHECK: chosen: "Box 4"

import Html exposing (text)


{-| A type whose constructor must appear in the output.
-}
type Box
    = Box Int


main =
    let
        show =
            Debug.toString

        holder =
            { show = Debug.toString }

        shows =
            [ Debug.toString ]

        pick =
            if List.isEmpty shows then
                \_ -> ""

            else
                Debug.toString

        _ =
            Debug.log "letBound" (show (Box 1))

        _ =
            Debug.log "field" (holder.show (Box 2))

        _ =
            Debug.log "listed" (List.map (\f -> f (Box 3)) shows)

        _ =
            Debug.log "chosen" (pick (Box 4))
    in
    text "done"
