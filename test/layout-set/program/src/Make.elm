module Make exposing (build, callback, captured, carried, decoded, encoded, fieldKind, newCtor, payloads, resultOnly, secondCtor, shown, sizeOfDecoded)

{-| Values of the types in `Types`. An edit that changes a constructor changes its use here. The
readers are given these values and do not name the constructors that change.
-}

import BuildType exposing (Build(..))
import Types exposing (..)


carried : List { kind : Carried, size : Int }
carried =
    [ { kind = Red, size = 1 }, { kind = Blue, size = 2 } ]


newCtor : List NewCtor
newCtor =
    [ Named "a", Sized 1, Blank ]


secondCtor : SecondCtor
secondCtor =
    Only 1 2


fieldKind : List FieldKind
fieldKind =
    [ Fields 1 2, Fields 3 4 ]


build : List Build
build =
    [ BNamed (Inner 1 2) ]


payloads : List (Maybe Payload)
payloads =
    [ Nothing, Just None, Just (Some "a") ]


{-| The callback that `Callback.run` gives to `List.filterMap`.
-}
callback : Int -> Maybe Found
callback n =
    if n > 2 then
        Nothing

    else if n > 1 then
        callback (n - 1)

    else
        Just (Found "b")


resultOnly : { it : ResultOnly, size : Int }
resultOnly =
    { it = ResultOnly 1 2, size = 3 }


captured : { it : Captured, size : Int }
captured =
    { it = Captured 1 2, size = 3 }


encoded : List Encoded
encoded =
    [ Encoded 1 2, Encoded 3 4 ]


decoded : List Decoded
decoded =
    [ DNamed "a", DSized 1 ]


{-| Keeps the fields of `Decoded` alive.
-}
sizeOfDecoded : List Decoded -> Int -> Int
sizeOfDecoded items n =
    case items of
        [] ->
            n

        (DSized size) :: rest ->
            sizeOfDecoded rest (n + size)

        _ :: rest ->
            sizeOfDecoded rest n


shown : List Shown
shown =
    [ On, Off ]
