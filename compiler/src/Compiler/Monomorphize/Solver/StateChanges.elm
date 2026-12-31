module Compiler.Monomorphize.Solver.StateChanges exposing (Changes, noChanges, between)

{-| Compares two state files of the monomorphizer (`Compiler.Monomorphize.Solver.SpecState`) and says for which specializations it made
something else. Most sections are the same bytes in both. Only the others are looked into.

What is compared of a specialization is what its record says it was made into, not why: a definition that was changed and still gives the same node is no
change. The members of lambda sets in a record are compared by the hashes that name them after the monomorphizer (`StoredNames.Token`), as those depend on
the definitions of other modules.

@docs Changes, noChanges, between

-}

import Array exposing (Array)
import Bytes exposing (Bytes)
import Compiler.Core.StableHash as StableHash
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.Facts.Hashes as Hashes
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.Monomorphize.Solver.SpecCodec as Codec exposing (Row(..))
import Compiler.Monomorphize.Solver.SpecState as SpecState
import Compiler.Monomorphize.Solver.StoredNames as StoredNames
import Dict exposing (Dict)
import Set exposing (Set)


{-| The changes between two files.

  - `homes` are the sections that are not the same bytes, as `author/project/Module`.
  - `symbols` are the symbols of the specializations that changed, came or went, without the ending that tells apart two that would have one, each
    with the modules that its code belongs to, as `author/project:Module`, or an empty text for one that belongs to none. There are two for one whose
    code belonged to another module before: the module of the first file, and that of the second.
  - `globals` are those of which a specialization changed that has no name in the file, since its type was only settled after the work loop.

-}
type alias Changes =
    { homes : Set String
    , symbols : Dict String (Set String)
    , globals : List Mono.Global
    }


{-| Nothing changed.
-}
noChanges : Changes
noChanges =
    { homes = Set.empty, symbols = Dict.empty, globals = [] }


{-| A specialization in a section. `said` is a hash of its record and of what became of it.
-}
type alias Entry =
    { global : Mono.Global
    , hash : Maybe Int
    , place : String
    , said : ( Int, Int )
    }


{-| Returns the changes from the first file to the second, or `Nothing` when one of them cannot be read.
-}
between : Bytes -> Bytes -> Maybe Changes
between before after =
    Maybe.map2
        (\old new ->
            let
                sectionsOf : SpecState.File -> Dict String SpecState.FileSection
                sectionsOf file =
                    Dict.fromList (List.map (\section -> ( section.home, section )) file.sections)

                compare_ : String -> Maybe SpecState.FileSection -> Maybe SpecState.FileSection -> Maybe Changes -> Maybe Changes
                compare_ home a b acc =
                    if Maybe.map .records a == Maybe.map .records b && Maybe.map .names a == Maybe.map .names b then
                        acc

                    else
                        Maybe.map3 (addSection home) (entriesOf a) (entriesOf b) acc
            in
            Dict.merge
                (\home a -> compare_ home (Just a) Nothing)
                (\home a b -> compare_ home (Just a) (Just b))
                (\home b -> compare_ home Nothing (Just b))
                (sectionsOf old)
                (sectionsOf new)
                (Just noChanges)
        )
        (SpecState.parse before)
        (SpecState.parse after)
        |> Maybe.andThen identity


addSection : String -> Dict ( Int, Int ) Entry -> Dict ( Int, Int ) Entry -> Changes -> Changes
addSection home old new changes =
    let
        add : Entry -> Changes -> Changes
        add entry acc =
            case entry.hash of
                Just hash ->
                    { acc | symbols = Dict.update (StableNames.specSymbol entry.global hash) (\places -> Just (Set.insert entry.place (Maybe.withDefault Set.empty places))) acc.symbols }

                Nothing ->
                    { acc | globals = entry.global :: acc.globals }
    in
    Dict.merge
        (\_ a -> add a)
        (\_ a b acc ->
            if a.said == b.said && a.hash == b.hash then
                acc

            else
                add a (add b acc)
        )
        (\_ b -> add b)
        old
        new
        { changes | homes = Set.insert home changes.homes }


{-| Returns the specializations of a section that are in the final graph, by their filing keys.
-}
entriesOf : Maybe SpecState.FileSection -> Maybe (Dict ( Int, Int ) Entry)
entriesOf maybeSection =
    case maybeSection of
        Nothing ->
            Just Dict.empty

        Just { records, names } ->
            Maybe.map2 entriesIn (SpecState.parseSection records) (StoredNames.parseNames names)


entriesIn : SpecState.Section -> StoredNames.Names -> Dict ( Int, Int ) Entry
entriesIn section names =
    let
        strings : Array String
        strings =
            Array.fromList section.strings

        texts : Array ( Int, Int )
        texts =
            (Hashes.tableOf section.strings []).strings

        -- The tokens are those of the rows that are members, in order.
        digests : Array ( Int, Int )
        digests =
            List.foldl
                (\row ( acc, tokens ) ->
                    case ( Codec.isMember row, tokens ) of
                        ( True, (Just token) :: rest ) ->
                            ( Array.push (StableHash.finishW (StableHash.initW |> StableHash.stringW "member" |> StableHash.intW token.hash)) acc, rest )

                        ( True, Nothing :: rest ) ->
                            ( Array.push (Hashes.digestOf texts acc row) acc, rest )

                        _ ->
                            ( Array.push (Hashes.digestOf texts acc row) acc, tokens )
                )
                ( Array.empty, names.members )
                section.rows
                |> Tuple.first

        keys : Array ( Int, Int )
        keys =
            Array.fromList (List.map .key section.specs ++ section.outside)

        unitStrings : Array String
        unitStrings =
            Array.fromList (section.strings ++ names.strings)

        links : Hashes.Links
        links =
            { stringOf = Hashes.digestIn texts
            , rowOf = Hashes.digestIn digests
            , nameOf = Hashes.digestIn keys
            , closureOf = String.fromInt
            }

        said : SpecState.Stored -> StoredNames.Name -> ( Int, Int )
        said spec name =
            StableHash.initW
                |> StableHash.stringW (Maybe.withDefault "" (Maybe.andThen (\i -> Array.get i unitStrings) name.unit))
                |> (case spec.body of
                        Just body ->
                            StableHash.intW body.lambdas
                                >> StableHash.intW (List.length body.refs)
                                >> Hashes.itemHash links { rows = body.completed :: body.rows, strings = body.strings, specs = body.refs ++ body.specs, blob = body.blob } []

                        Nothing ->
                            StableHash.intW -1
                   )
                |> StableHash.finishW

        add : SpecState.Stored -> StoredNames.Name -> Dict ( Int, Int ) Entry -> Dict ( Int, Int ) Entry
        add spec name acc =
            case ( name.fate, SpecState.globalOf strings spec.names ) of
                ( StoredNames.Kept, Just global ) ->
                    Dict.insert spec.key { global = global, hash = name.hash, place = placeOf unitStrings name.unit global, said = said spec name } acc

                _ ->
                    acc
    in
    List.foldl (\( spec, name ) -> add spec name) Dict.empty (List.map2 Tuple.pair section.specs names.specs)


{-| Returns the module that the code of a specialization belongs to: the stored one, or else that of its global.
-}
placeOf : Array String -> Maybe Int -> Mono.Global -> String
placeOf strings unit global =
    case Maybe.andThen (\i -> Array.get i strings) unit |> Maybe.map (String.split "/") of
        Just [ author, project, moduleName ] ->
            author ++ "/" ++ project ++ ":" ++ moduleName

        _ ->
            case global of
                Mono.Global (ModuleName.Canonical pkg moduleName) _ ->
                    if pkg == Pkg.kernel then
                        ""

                    else
                        Pkg.toChars pkg ++ ":" ++ moduleName

                Mono.Accessor _ ->
                    ""
