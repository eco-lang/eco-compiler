module Compiler.Facts.Shapes exposing (Kind(..), Erased, knownWith, Shape, shapeWith, keyOf, anyKey)

{-| Says which specializations of a global a call can fit, from the rows of types (`SpecCodec.Row`).

Global optimization makes a call through a local variable direct when the only member of the variable's lambda set stands for a global
(`AbiCloning.matchSpec`, `AbiCloning.papResolve`). It looks for a specialization of that global with the type of the variable, apart from annotations.
So a new specialization is of no concern to a call at another type. Both sides get a key here, and a call can only fit a specialization with
the same key.

The key is that of the type once wrappers are erased, as it is then that the calls are looked at. A type that takes or returns functions has no key, since those
calls are turned away before anything is looked for. A type with a variable in it, and some others, are compared by other rules than by what
their rows say. Their key is `anyKey`, and it fits all.

@docs Kind, Erased, knownWith, Shape, shapeWith, keyOf, anyKey

-}

import Compiler.Core.StableHash as StableHash
import Compiler.Facts.Hashes as Hashes
import Compiler.Facts.Parts exposing (Name)
import Compiler.Monomorphize.Solver.SpecCodec exposing (Row(..))
import Dict exposing (Dict)


{-| What is in a type: `Plain` is a type that is equal to another one iff their rows say the same, `Passes` has a function in it, and `Unsure` is every other.
-}
type Kind
    = Plain
    | Unsure
    | Passes


{-| Which types are erased, by the hashes of their rows. Each has the hash of what is left of it (`Compiler.Facts.Types.Customs`), or `Nothing` if that is not a
`Plain` type.
-}
type alias Erased =
    Dict Name (Maybe Name)


{-| Returns the kind of the type of a row, and the hash of the type once wrappers are erased. `raw` gives the hash of a row as it is, `textAt` that of a string,
and `knownAt` the answer for the rows that this one is made of.

A custom type with a function or a variable in it is not listed with them (`Mono.LayoutMap`), so whether it is erased is not known here. That is `Unsure`.

-}
knownWith : Erased -> { textAt : Int -> Name, raw : Int -> Name } -> (Int -> ( Kind, Name )) -> Int -> Row -> ( Kind, Name )
knownWith erased { textAt, raw } knownAt i ((Row tag _ _ kids) as row) =
    if tag == 12 then
        ( Passes, raw i )

    else if tag == 6 then
        ( Unsure, raw i )

    else
        let
            inside : Kind
            inside =
                List.foldl (\kid acc -> worse (Tuple.first (knownAt kid)) acc) Plain kids

            left : () -> Name
            left () =
                if List.all (\kid -> Tuple.second (knownAt kid) == raw kid) kids then
                    raw i

                else
                    Hashes.digestWith textAt (\kid -> Tuple.second (knownAt kid)) row
        in
        if tag == 11 then
            case ( inside, Dict.get (raw i) erased ) of
                ( Plain, Just (Just to) ) ->
                    ( Plain, to )

                ( Plain, Nothing ) ->
                    ( Plain, left () )

                _ ->
                    ( Unsure, raw i )

        else
            ( inside, left () )


worse : Kind -> Kind -> Kind
worse a b =
    if a == Passes || b == Passes then
        Passes

    else if a == Unsure || b == Unsure then
        Unsure

    else
        Plain


{-| The arguments that a type takes over all its stages, and what it returns in the end, each with its kind and the hash of its row.
-}
type alias Shape =
    { takes : List ( Kind, Name )
    , returns : ( Kind, Name )
    }


{-| Returns the shape of the type of a row, given how to find a row and what is known of it.
-}
shapeWith : (Int -> Maybe Row) -> (Int -> ( Kind, Name )) -> Int -> Shape
shapeWith rowAt known =
    let
        go : List ( Kind, Name ) -> Int -> Shape
        go taken i =
            case rowAt i of
                Just (Row 12 nums _ kids) ->
                    case List.reverse (List.drop (membersOf nums) kids) of
                        result :: args ->
                            go (List.map known args ++ taken) result

                        [] ->
                            { takes = List.reverse taken, returns = known i }

                _ ->
                    { takes = List.reverse taken, returns = known i }

        membersOf : List Int -> Int
        membersOf nums =
            case nums of
                [ form, size ] ->
                    if form >= 2 then
                        size

                    else
                        0

                _ ->
                    0
    in
    go []


{-| The key of a type that may fit any other.
-}
anyKey : Name
anyKey =
    ( 0, 0 )


{-| Returns the key of what is left of a type when `held` arguments are given, or `Nothing` if no call fits it.
-}
keyOf : Int -> Shape -> Maybe Name
keyOf held shape =
    let
        parts : List ( Kind, Name )
        parts =
            shape.returns :: List.drop held shape.takes

        kind : Kind
        kind =
            List.foldl (\( k, _ ) acc -> worse k acc) Plain parts
    in
    if kind == Passes then
        Nothing

    else if kind == Unsure then
        Just anyKey

    else if List.length shape.takes <= held then
        Nothing

    else
        Just (StableHash.finishW (List.foldl (\( _, digest ) -> StableHash.pairW digest) StableHash.initW parts))
