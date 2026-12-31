module Compiler.Facts.Hashes exposing (tableOf, digestIn, digestOf, digestWith, Links, itemHash, maybeHash, saysMore, askValue, plus)

{-| The hashes of the facts (`Compiler.Facts.Parts`). They depend on what is said, not on the file or the build that says it, so they can be
made from the tables of a build as well as from those of a file.

@docs tableOf, digestIn, digestOf, digestWith, Links, itemHash, maybeHash, saysMore, askValue, plus

-}

import Array exposing (Array)
import Bytes exposing (Bytes)
import Compiler.Core.StableHash as StableHash
import Compiler.Facts.Parts as Parts exposing (Name)
import Compiler.Facts.Rows as Rows
import Compiler.Monomorphize.Solver.SpecCodec exposing (Row(..))


{-| Returns the hash of each string and of each row of a table, in which a row comes after those that it is made of.
-}
tableOf : List String -> List Row -> { strings : Array Name, rows : Array Name }
tableOf strings rows =
    let
        texts : Array Name
        texts =
            Array.fromList (List.map (\s -> StableHash.finishW (StableHash.stringW s StableHash.initW)) strings)
    in
    { strings = texts, rows = List.foldl (\row acc -> Array.push (digestOf texts acc row) acc) Array.empty rows }


{-| Returns the hash at a position. One that is not there has the hash `( 0, 0 )`.
-}
digestIn : Array Name -> Int -> Name
digestIn digests i =
    Maybe.withDefault ( 0, 0 ) (Array.get i digests)


{-| Returns the hash of a row, given those of the strings and rows it is made of.
-}
digestOf : Array Name -> Array Name -> Row -> Name
digestOf strings digests =
    digestWith (digestIn strings) (digestIn digests)


{-| Returns the hash of a row, given how to find those of the strings and rows it is made of.
-}
digestWith : (Int -> Name) -> (Int -> Name) -> Row -> Name
digestWith textAt digestAt (Row tag nums ss kids) =
    StableHash.initW
        |> StableHash.intW tag
        |> StableHash.intW (List.length nums)
        |> (\h -> List.foldl StableHash.intW h nums)
        |> StableHash.intW (List.length ss)
        |> (\h -> List.foldl (\i -> StableHash.pairW (textAt i)) h ss)
        |> (\h -> List.foldl (\i -> StableHash.pairW (digestAt i)) h kids)
        |> StableHash.finishW


{-| What the numbers in the lists of an item stand for: the hashes of rows and strings, the names of specializations and the symbols of closures.
-}
type alias Links =
    { stringOf : Int -> Name
    , rowOf : Int -> Name
    , nameOf : Int -> Name
    , closureOf : Int -> String
    }


{-| Returns the sum of two hashes, for a set whose order does not matter.
-}
plus : Name -> Name -> Name
plus ( a, b ) ( c, d ) =
    ( modBy 4503599627370496 (a + c), modBy 4503599627370496 (b + d) )


{-| Adds the hash of what an item says. `lambdas` are its closures.
-}
itemHash : Links -> { a | rows : List Int, strings : List Int, specs : List Int, blob : Bytes } -> List Int -> StableHash.Wide -> StableHash.Wide
itemHash links item lambdas h0 =
    h0
        |> StableHash.stringW (Rows.hashOf item.blob)
        |> (\h -> List.foldl (\i -> StableHash.pairW (links.rowOf i)) h item.rows)
        |> (\h -> List.foldl (\i -> StableHash.pairW (links.stringOf i)) h item.strings)
        |> (\h -> List.foldl (\specId -> StableHash.pairW (links.nameOf specId)) h item.specs)
        |> (\h -> List.foldl (\lambda -> StableHash.stringW (links.closureOf lambda)) h lambdas)


{-| Adds the hash of an item that may not be there. The first argument gives its closures.
-}
maybeHash : ({ a | rows : List Int, strings : List Int, specs : List Int, blob : Bytes } -> List Int) -> Links -> Maybe { a | rows : List Int, strings : List Int, specs : List Int, blob : Bytes } -> StableHash.Wide -> StableHash.Wide
maybeHash lambdasOf links maybeItem h =
    case maybeItem of
        Just item ->
            itemHash links item (lambdasOf item) (StableHash.intW 1 h)

        Nothing ->
            StableHash.intW 0 h


{-| Returns a row of the kind `adds` if it says more than the type of its node. One that does not is there only because
another specialization uses this one at another type.
-}
saysMore : Maybe { a | strings : List Int, specs : List Int } -> Maybe { a | strings : List Int, specs : List Int }
saysMore maybeItem =
    case maybeItem of
        Just item ->
            if List.isEmpty item.strings && List.isEmpty item.specs then
                Nothing

            else
                maybeItem

        Nothing ->
            Nothing


{-| Adds the value of a name that a part asks another part for. `early` says that a step before the end of inlining reads it, and `late` that a later one does.
-}
askValue : { early : Bool, late : Bool } -> Parts.Offers -> StableHash.Wide -> StableHash.Wide
askValue { early, late } offers h =
    h
        |> (if early then
                StableHash.pairW offers.source >> StableHash.pairW offers.inline

            else
                identity
           )
        |> (if late then
                StableHash.pairW offers.optimize >> StableHash.pairW offers.emit

            else
                identity
           )
