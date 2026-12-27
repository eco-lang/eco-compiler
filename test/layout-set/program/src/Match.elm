module Match exposing (countSized)

{-| Matches a `NewCtor` by a constructor that no edit changes. The test is on the word when the type is a
tagged union, and on the object's tag when it is not.
-}

import Types exposing (NewCtor(..))


countSized : List NewCtor -> Int -> Int
countSized items n =
    case items of
        [] ->
            n

        (Sized _) :: rest ->
            countSized rest (n + 1)

        _ :: rest ->
            countSized rest n
