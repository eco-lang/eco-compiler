module Compiler.Type.State.Ground exposing
    ( Table, empty
    , internAlias
    , contentOf, canType, child, isInt
    , Child(..)
    )

{-| The type checker gives a use of a type alias one solver variable for each
part of the alias's body, so a record of 200 fields that 1,000 functions
mention costs hundreds of thousands of variables, nearly all of them equal. This
module lets such a use be one variable until something looks inside it.

A type is _ground_ when it is finished: it holds no type variable, no
extensible record and no function arrow. (An arrow is left out because each of
its occurrences needs an identity of its own.) Every use of a ground type is the
same type, whatever the solver learns, so the solver can share one description
of it. A `Table` holds those descriptions, one for each distinct ground type,
numbered by its _ground id_. A solver variable whose content is a `Vars.Ground`
stands for the type with the id it carries. `Compiler.Type.Open` replaces such a content
by one level of ordinary contents when unification has to look inside.

Types get into the table only through `internAlias`, which decides whether an
alias is ground. Two ground types with different ids may still be the same type
to Elm, since an alias is transparent: `type alias Name = String` has an id of
its own. So equal ids prove two types equal, and different ids prove nothing.

What the table stores for a type is exactly what `Compiler.Type.Type` would
build from the expanded variables: every alias is `Filled`, with its arguments
substituted, and every record field has index 0. The types are interned in a
`Compiler.IR.Canonical.TypeIntern.Types`, which later becomes the module's own
(`Compiler.Type.SolverRoots.stampAndInternNodes`), so a ground id is also the
type's interned id there.

The table lives in the solver's state (`Compiler.Type.State.IO.State`) and only
grows. The monomorphization solver uses the same state type with an empty table,
and never makes a `Vars.Ground`.


# The table

@docs Table, empty


# Adding types

@docs internAlias


# Reading types

@docs contentOf, canType, child, isInt
@docs Child

-}

import Array exposing (Array)
import Compiler.Core.Name exposing (Name)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Canonical.TypeIntern as TypeIntern
import Compiler.IR.Typed.TypeVars as Vars
import Dict exposing (Dict)
import System.Crash exposing (crash)


{-| The ground types met so far.

`types` interns them, and `canTypes` holds each one at its id. `sources` holds,
for each interned use of an alias with arguments, the alias's body as it was
declared, in terms of its parameters: opening such a use needs to know which
parts of the body are the arguments. `aliases` remembers, for each alias without
arguments, its id, or `Nothing` when it is not ground.

-}
type alias Table =
    { types : TypeIntern.Types
    , canTypes : Array (Can.Type Name)
    , sources : Dict Int (Can.Type Name)
    , aliases : Dict ( String, String ) (Maybe Int)
    }


{-| The table with no types in it.
-}
empty : Table
empty =
    { types = TypeIntern.emptyTypes
    , canTypes = Array.empty
    , sources = Dict.empty
    , aliases = Dict.empty
    }


{-| Returns the ground id of the alias `name` of module `home`, which has no
arguments and the given body, or `Nothing` if the alias is not ground.

The body is looked at only the first time the alias is met, whatever the answer.

-}
internAlias : ModuleName.Canonical -> Name -> Can.AliasType Name -> Table -> ( Maybe Int, Table )
internAlias home name aliasType table =
    let
        key : ( String, String )
        key =
            ( ModuleName.toComparableCanonical home, name )
    in
    case Dict.get key table.aliases of
        Just known ->
            ( known, table )

        Nothing ->
            let
                body : Can.Type Name
                body =
                    case aliasType of
                        Can.Holey t ->
                            t

                        Can.Filled t ->
                            t

                ( result, table2 ) =
                    case walk Dict.empty body table of
                        ( Just bodyId, table1 ) ->
                            add (TypeIntern.RAlias home name [] True bodyId)
                                (\_ -> Can.TAlias home name [] (Can.Filled (canType bodyId table1)))
                                table1
                                |> Tuple.mapFirst Just

                        ( Nothing, table1 ) ->
                            ( Nothing, table1 )
            in
            ( result, { table2 | aliases = Dict.insert key result table2.aliases } )


{-| Interns `row`, whose children are already in the table, and returns its id.
`make` builds the type itself, and is called only when the row is new, which
keeps `canTypes` in step with `types`.
-}
add : TypeIntern.Row -> (() -> Can.Type Name) -> Table -> ( Int, Table )
add row make table =
    let
        ( id, types1 ) =
            TypeIntern.internRow row table.types
    in
    if id < Array.length table.canTypes then
        ( id, table )

    else
        ( id, { table | types = types1, canTypes = Array.push (make ()) table.canTypes } )


{-| Interns `tipe`, whose type variables stand for the ground types `env` gives
them, and returns its id, or `Nothing` if it is not ground.

A variable is looked up rather than refused, so an alias use such as `Pair Int`
is ground although the declaration of `Pair` mentions a variable.

-}
walk : Dict Name Int -> Can.Type Name -> Table -> ( Maybe Int, Table )
walk env tipe table =
    case tipe of
        Can.TLambda _ _ _ ->
            ( Nothing, table )

        Can.TVar name ->
            ( Dict.get name env, table )

        Can.TType home name args ->
            case walkList env args [] table of
                ( Just ids, table1 ) ->
                    add (TypeIntern.RType home name ids)
                        (\_ -> Can.TType home name (List.map (\id -> canType id table1) ids))
                        table1
                        |> Tuple.mapFirst Just

                ( Nothing, table1 ) ->
                    ( Nothing, table1 )

        Can.TRecord _ (Just _) ->
            ( Nothing, table )

        Can.TRecord fields Nothing ->
            let
                names : List Name
                names =
                    Dict.keys fields
            in
            case walkList env (List.map (\(Can.FieldType _ t) -> t) (Dict.values fields)) [] table of
                ( Just ids, table1 ) ->
                    add (TypeIntern.RRecord (List.map2 (\name id -> ( name, 0, id )) names ids) Nothing)
                        (\_ ->
                            Can.TRecord
                                (Dict.fromList (List.map2 (\name id -> ( name, Can.FieldType 0 (canType id table1) )) names ids))
                                Nothing
                        )
                        table1
                        |> Tuple.mapFirst Just

                ( Nothing, table1 ) ->
                    ( Nothing, table1 )

        Can.TUnit ->
            add TypeIntern.RUnit (\_ -> Can.TUnit) table
                |> Tuple.mapFirst Just

        Can.TTuple a b maybeC ->
            case walkList env (a :: b :: maybeToList maybeC) [] table of
                ( Just [ ia, ib ], table1 ) ->
                    add (TypeIntern.RTuple ia ib Nothing)
                        (\_ -> Can.TTuple (canType ia table1) (canType ib table1) Nothing)
                        table1
                        |> Tuple.mapFirst Just

                ( Just [ ia, ib, ic ], table1 ) ->
                    add (TypeIntern.RTuple ia ib (Just ic))
                        (\_ -> Can.TTuple (canType ia table1) (canType ib table1) (Just (canType ic table1)))
                        table1
                        |> Tuple.mapFirst Just

                ( _, table1 ) ->
                    ( Nothing, table1 )

        Can.TAlias home name [] aliasType ->
            internAlias home name aliasType table

        Can.TAlias _ _ _ (Can.Filled _) ->
            -- Its arguments are already substituted, so opening it could not
            -- give the body the same variables as the arguments.
            ( Nothing, table )

        Can.TAlias home name args (Can.Holey body) ->
            let
                names : List Name
                names =
                    List.map Tuple.first args
            in
            case walkList env (List.map Tuple.second args) [] table of
                ( Just ids, table1 ) ->
                    let
                        params : List ( Name, Int )
                        params =
                            List.map2 Tuple.pair names ids
                    in
                    case walk (Dict.fromList params) body table1 of
                        ( Just bodyId, table2 ) ->
                            let
                                ( id, table3 ) =
                                    add (TypeIntern.RAlias home name params True bodyId)
                                        (\_ ->
                                            Can.TAlias home
                                                name
                                                (List.map (Tuple.mapSecond (\i -> canType i table2)) params)
                                                (Can.Filled (canType bodyId table2))
                                        )
                                        table2
                            in
                            ( Just id, { table3 | sources = Dict.insert id body table3.sources } )

                        ( Nothing, table2 ) ->
                            ( Nothing, table2 )

                ( Nothing, table1 ) ->
                    ( Nothing, table1 )


{-| Interns each of `types` as `walk` does, stopping at the first that is not
ground. `revIds` holds the ids of the types before them, last first.
-}
walkList : Dict Name Int -> List (Can.Type Name) -> List Int -> Table -> ( Maybe (List Int), Table )
walkList env types revIds table =
    case types of
        [] ->
            ( Just (List.reverse revIds), table )

        t :: rest ->
            case walk env t table of
                ( Just id, table1 ) ->
                    walkList env rest (id :: revIds) table1

                ( Nothing, table1 ) ->
                    ( Nothing, table1 )


{-| Returns the value in `maybe` as a list of one element or none.
-}
maybeToList : Maybe a -> List a
maybeToList maybe =
    case maybe of
        Just x ->
            [ x ]

        Nothing ->
            []


{-| Returns the type with ground id `id`. Crashes on an id the table did not
give.
-}
canType : Int -> Table -> Can.Type Name
canType id table =
    case Array.get id table.canTypes of
        Just t ->
            t

        Nothing ->
            crash "Compiler.Type.State.Ground.canType: no ground type has this id"


{-| Returns the content of a solver variable that stands for the type with ground
id `id`, whose aliases are to be written out as `copies` says. A type with no
parts, such as `Int` or `()`, is given its ordinary content, which costs no more
than a `Vars.Ground` and never needs opening.
-}
contentOf : Vars.Copies -> Int -> Table -> Vars.Content
contentOf copies id table =
    case canType id table of
        Can.TUnit ->
            Vars.Structure Vars.Unit1

        Can.TType home name [] ->
            Vars.Structure (Vars.App1 home name [])

        _ ->
            Vars.Ground copies id


{-| One level of a ground type, with its parts as ground ids.

`ChildAlias` carries the arguments, the id of the body, and, when there are
arguments, the body as it was declared, in terms of the parameters.

-}
type Child
    = ChildType ModuleName.Canonical Name (List Int)
    | ChildRecord (List ( Name, Int ))
    | ChildUnit
    | ChildTuple Int Int (Maybe Int)
    | ChildAlias ModuleName.Canonical Name (List ( Name, Int )) Int (Maybe (Can.Type Name))


{-| Returns the outermost level of the type with ground id `id`. Crashes on an id
the table did not give.
-}
child : Int -> Table -> Child
child id table =
    case TypeIntern.row id table.types of
        Just (TypeIntern.RType home name args) ->
            ChildType home name args

        Just (TypeIntern.RRecord fields Nothing) ->
            ChildRecord (List.map (\( name, _, fieldId ) -> ( name, fieldId )) fields)

        Just TypeIntern.RUnit ->
            ChildUnit

        Just (TypeIntern.RTuple a b c) ->
            ChildTuple a b c

        Just (TypeIntern.RAlias home name args _ body) ->
            ChildAlias home name args body (Dict.get id table.sources)

        _ ->
            crash "Compiler.Type.State.Ground.child: no ground type has this id"


{-| Tells whether the type with ground id `id` is `Int`, directly or through type
aliases.
-}
isInt : Int -> Table -> Bool
isInt id table =
    case child id table of
        ChildType home name [] ->
            home == ModuleName.basics && name == "Int"

        ChildAlias _ _ _ body _ ->
            isInt body table

        _ ->
            False
