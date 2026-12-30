module LocalMutualRecursionTypesTest exposing (main)

{-| Local functions that call each other are copied together for each type they are used at.

`ev` and `od` have type annotations, so one may call the other at another type than its own. A copy of
the group for one use has to reach the copies of the other members at the types of its own calls. The
compiler once copied each function by itself, and a call inside the group could reach a copy for another
type, which reads a `Maybe` in the wrong form.

`sameType` keeps the type in all calls. `otherTypeOneWay` changes it in one call, `otherTypeBothWays` in
the calls of both. `tailCalls` has a member that is a loop, and a group inside a function that is itself
used at several types. `LocalMutualRecursionGrowingTypeTest` has a type that grows with each call.

The expected values are recorded from Elm on node.

-}

-- CHECK: sameType: "nnooon"
-- CHECK: otherTypeOneWay: "ww"
-- CHECK: otherTypeBothWays: "jjooon"
-- CHECK: tailCalls: "([Just (2,\"q\"),Just (2,\"q\"),Nothing,Just (2,\"q\"),Nothing],[Nothing,Nothing,Nothing,Just 1.5,Nothing],[Just \"t\",Just \"s\",Just \"s\",Nothing,Just \"s\",Nothing,Just \"s\",Nothing])([Just 2,Just 2,Just 2,Nothing],[Nothing,Nothing,Nothing,Nothing],[Just 4,Just 4,Just 4,Nothing])"

import Html exposing (text)


type alias P =
    ( Int, String )


sameType : Int -> String
sameType k =
    let
        ev : Int -> a -> Maybe a -> String
        ev n x m =
            if n <= 0 then
                case m of
                    Just _ ->
                        "j"

                    Nothing ->
                        "n"

            else
                od (n - 1) x Nothing ++ od 0 x m

        od : Int -> a -> Maybe a -> String
        od n x m =
            if n <= 0 then
                "o"

            else
                ev (n - 2) x Nothing ++ ev 0 x m
    in
    ev k ( k, "q" ) (Just ( k, "r" )) ++ od k 1 Nothing


otherTypeOneWay : Int -> String
otherTypeOneWay k =
    let
        ev : Int -> a -> Maybe a -> String
        ev n x m =
            if n <= 0 then
                case m of
                    Just _ ->
                        "j"

                    Nothing ->
                        "n"

            else
                od (n - 1) ( n, "o" ) (Just ( n, "p" ))

        od : Int -> a -> Maybe a -> String
        od n x m =
            if n <= 0 then
                "o"

            else
                "w"++ (if n > 100 then ev 0 x m else "")
    in
    ev k ( k, "q" ) (Just ( k, "r" )) ++ od k 1 Nothing


otherTypeBothWays : Int -> String
otherTypeBothWays k =
    let
        ev : Int -> a -> Maybe a -> String
        ev n x m =
            if n <= 0 then
                case m of
                    Just _ ->
                        "j"

                    Nothing ->
                        "n"

            else
                od (n - 1) ( n, "o" ) (Just ( n, "p" )) ++ od 0 x m

        od : Int -> a -> Maybe a -> String
        od n x m =
            if n <= 0 then
                "o"

            else
                ev (n - 2) "z" (Just "z") ++ ev 0 x m
    in
    ev k ( k, "q" ) (Just ( k, "r" )) ++ od k 1 Nothing


tailCalls : Int -> String
tailCalls k =
    let
        loop : Int -> a -> Maybe a -> List (Maybe a)
        loop n x m =
            if n <= 0 then
                step n x m

            else
                loop (n - 1) x (Just x)

        step : Int -> a -> Maybe a -> List (Maybe a)
        step n x m =
            if n < 0 then
                [ m, Nothing ]

            else
                m :: loop (n - 1) x m ++ step (0 - 1) x (Just x)

        one =
            loop k ( k, "q" ) Nothing

        inner h y =
            let
                a n =
                    if n <= 0 then
                        [ h y, Nothing ]

                    else
                        b (n - 1)

                b n =
                    h y :: a (n - 1)
            in
            a 3
    in
    Debug.toString ( one, loop 0 1.5 Nothing, step k "s" (Just "t") )
        ++ Debug.toString ( inner Just k, inner (\_ -> Nothing) "z", inner (\r -> Maybe.map .n r) (Just { n = 4 }) )


main =
    let
        _ =
            Debug.log "sameType" (sameType 3)

        _ =
            Debug.log "otherTypeOneWay" (otherTypeOneWay 3)

        _ =
            Debug.log "otherTypeBothWays" (otherTypeBothWays 3)

        _ =
            Debug.log "tailCalls" (tailCalls 2)
    in
    text "done"
