module Compiler.Facts.Assemble exposing (Env, prepare, prepareBeside, Whole, wholeOf, labels, partOf, Asked, Saw, sawOf, Answers, answersOf, readersOf, asksOf, readersFrom, namesOf, indexOf, pieceOf, Kept, indexMerged, IndexTables, tablesOf, tablesDiffer, StateFiles)

{-| Turns what a build collected (`Compiler.Facts.Gather`) into the files that it leaves for the next one
(`Compiler.Facts.Parts`). `prepare` finds which part each specialization is in, and gives every type, string and
specialization its stable hash. `partOf` then makes one part, `readersOf` the file that says who asks for what, and `indexOf` the index of all.

@docs Env, prepare, prepareBeside, Whole, wholeOf, labels, partOf, Asked, Saw, sawOf, Answers, answersOf, readersOf, asksOf, readersFrom, namesOf, indexOf, pieceOf, Kept, indexMerged, IndexTables, tablesOf, tablesDiffer, StateFiles

-}

import Array exposing (Array)
import Compiler.Core.StableHash as StableHash
import Compiler.Facts.Gather exposing (Gathered, Mentions, UnitFacts)
import Compiler.Facts.Hashes as Hashes
import Compiler.Facts.Parts as Parts exposing (Index, Name, Part, Stored)
import Compiler.Facts.Readers as Readers exposing (Readers)
import Compiler.Facts.Rows as Rows
import Compiler.Facts.Shapes as Shapes
import Compiler.Facts.Types as Types
import Compiler.GenerateMlir.Units as Units
import Compiler.GenerateMlir.UnitsRun as UnitsRun
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.MonoOpt.CafHoistRun as CafHoistRun
import Compiler.Monomorphize.Solver.SpecCodec as Codec exposing (Row(..))
import Data.BitSet as BitSet
import Dict exposing (Dict)
import Set exposing (Set)


{-| What the parts are made from. `digests` has the hash of each row of the table, `keys` the hash of the layout key of the type of each row
(`Types.keysOf`), `strings` and `rows` are the table,
`names` has the name of each specialization by its number, `origins` what a member of a lambda set stands for by its hash, `customs` the custom types
by their rows, each with the hash of its key and the hash of what is said of it, and `members` are the specializations of each part, by symbol. `known` has for the type of each row what is left of it when
wrappers are erased, and `erased` the types of which something else is left (`Compiler.Facts.Shapes`). `made` has what the registry says of each
specialization that a step after the monomorphizer made (`Compiler.Facts.Rows.MadeRow`). `offers` has what others see of the specializations whose rows this
build has not made, as an earlier build wrote it down, and is empty in a build of the whole program.
-}
type alias Env =
    { gathered : Gathered
    , offers : Dict Mono.SpecId Parts.Offers
    , registry : Mono.SpecializationRegistry
    , rows : Array Row
    , strings : Array String
    , stringDigests : Array Name
    , digests : Array Name
    , keys : Array Name
    , known : Array ( Shapes.Kind, Name )
    , erased : List ( Name, Maybe Name )
    , names : Array ( String, Name )
    , made : Array (Maybe Codec.Item)
    , unitOf : Array Units.UnitId
    , members : Dict Units.UnitId (List ( String, Mono.SpecId ))
    , units : Dict Units.UnitId UnitFacts
    , slices : Dict String String
    , sections : Dict String String
    , origins : Dict Int String
    , customs : { early : List ( Int, ( Name, Name ) ), late : List ( Int, ( Name, Name ) ) }
    }


{-| The hashes of the state file and of the definitions file of this build, and for each section of the state file, by its home, the
hash of its records.
-}
type alias StateFiles =
    { state : String
    , definitions : String
    , sections : Dict String String
    }


{-| Starts to make the files. The result is `Err` with a reason when no facts may be written: `names-clash`
when two specializations have one name, and `no-hash` when a member of a lambda set has none.
-}
prepare : StateFiles -> Gathered -> Result String Env
prepare =
    prepareBeside Dict.empty


{-| Does what `prepare` does for a build that has collected the rows of a part of the program. `offers` has what others see of each specialization that it
has no rows of, from the facts of an earlier build.
-}
prepareBeside : Dict Mono.SpecId Parts.Offers -> StateFiles -> Gathered -> Result String Env
prepareBeside offers files gathered0 =
    let
        -- The rows of the specializations that were made later, for which the registry is all there is.
        ( made, tables ) =
            let
                ctx : Codec.Ctx
                ctx =
                    Rows.context gathered0.hashes gathered0.registry
            in
            Array.foldl
                (\entry ( specId, ( acc, t ) ) ->
                    ( specId + 1
                    , case entry of
                        Just ( global, tipe ) ->
                            if specId >= gathered0.given then
                                Codec.encodeWith
                                    (Rows.madeE ctx
                                        { symbol = StableNames.symbolOf gathered0.registry specId

                                        -- The numbers of the hoisted constants run through the program, so an edit elsewhere changes them.
                                        , global =
                                            case global of
                                                Mono.Global home name ->
                                                    if String.startsWith CafHoistRun.hoistPrefix name then
                                                        Mono.Global home CafHoistRun.hoistPrefix

                                                    else
                                                        global

                                                Mono.Accessor _ ->
                                                    global
                                        , tipe = tipe
                                        , unit = Dict.get specId gathered0.registry.unitModules
                                        }
                                    )
                                    t
                                    |> Tuple.mapFirst (\item -> Array.push (Just item) acc)

                            else
                                ( Array.push Nothing acc, t )

                        Nothing ->
                            ( Array.push Nothing acc, t )
                    )
                )
                ( 0, ( Array.empty, gathered0.tables ) )
                gathered0.registry.reverseMapping
                |> Tuple.second

        gathered : Gathered
        gathered =
            { gathered0 | tables = tables }

        rows : Array Row
        rows =
            Array.fromList (List.reverse gathered.tables.rows)

        strings : Array String
        strings =
            Array.fromList (List.reverse gathered.tables.strings)

        digests : { strings : Array Name, rows : Array Name }
        digests =
            Hashes.tableOf (List.reverse gathered.tables.strings) (Array.toList rows)

        keys : Array Name
        keys =
            Types.keysOf digests.strings digests.rows rows

        -- One that no step has a row of may have no entry in the registry.
        names : Array ( String, Name )
        names =
            Array.initialize (Array.length gathered.registry.reverseMapping)
                (\specId ->
                    if isAt specId gathered.registry.reverseMapping then
                        let
                            symbol : String
                            symbol =
                                StableNames.symbolOf gathered.registry specId
                        in
                        ( symbol, Parts.nameOf symbol )

                    else
                        ( "", ( 0, 0 ) )
                )

        hasRow : Mono.SpecId -> Bool
        hasRow specId =
            isAt specId gathered.source || isAt specId gathered.inline || isAt specId gathered.emit || isAt specId gathered.optimize

        stored : List Mono.SpecId
        stored =
            List.filter hasRow (List.range 0 (Array.length names - 1))

        unitOf : Array Units.UnitId
        unitOf =
            Array.initialize (Array.length names)
                (\specId ->
                    if isAt specId gathered.registry.reverseMapping then
                        UnitsRun.partOf gathered.registry gathered.plan specId

                    else
                        Units.linkUnit
                )

        -- What a type is that is erased must be plain for itself, so the first pass takes nothing as erased.
        knownBy : Shapes.Erased -> Array ( Shapes.Kind, Name )
        knownBy by =
            Array.foldl
                (\row acc -> Array.push (Shapes.knownWith by { textAt = Hashes.digestIn digests.strings, raw = Hashes.digestIn digests.rows } (knownIn acc) (Array.length acc) row) acc)
                Array.empty
                rows

        plain : Array ( Shapes.Kind, Name )
        plain =
            knownBy Dict.empty

        erased : List ( Name, Maybe Name )
        erased =
            List.filterMap
                (\custom ->
                    if custom.row == custom.erased then
                        Nothing

                    else
                        Just
                            ( Hashes.digestIn digests.rows custom.row
                            , case knownIn plain custom.erased of
                                ( Shapes.Plain, left ) ->
                                    Just left

                                _ ->
                                    Nothing
                            )
                )
                gathered.customs.early
                |> List.sortBy Tuple.first

        known : Array ( Shapes.Kind, Name )
        known =
            if List.isEmpty erased then
                plain

            else
                knownBy (Dict.fromList erased)

        distinct : Int
        distinct =
            List.foldl (\specId acc -> Set.insert (Tuple.second (nameAt names specId)) acc) Set.empty stored |> Set.size
    in
    if distinct /= List.length stored then
        Err "names-clash"

    else if List.member Codec.badRow gathered.tables.rows then
        Err "no-hash"

    else
        Ok
            { gathered = gathered
            , offers = offers
            , registry = gathered.registry
            , rows = rows
            , strings = strings
            , stringDigests = digests.strings
            , digests = digests.rows
            , keys = keys
            , known = known
            , erased = erased
            , names = names
            , made = made
            , unitOf = unitOf
            , members =
                List.foldl
                    (\specId acc ->
                        Dict.update (Maybe.withDefault Units.linkUnit (Array.get specId unitOf))
                            (\old -> Just (( Tuple.first (nameAt names specId), specId ) :: Maybe.withDefault [] old))
                            acc
                    )
                    Dict.empty
                    stored
                    |> Dict.map (\_ specs -> List.sort specs)
            , units = Dict.fromList gathered.units
            , slices = List.foldl (\( _, unit ) acc -> List.foldl (\( symbol, hash ) -> Dict.insert symbol hash) acc unit.slices) Dict.empty gathered.units
            , sections = files.sections
            , origins =
                Dict.foldl
                    (\member origin acc ->
                        case Dict.get member gathered.hashes of
                            Just hash ->
                                Dict.insert hash (Rows.originText origin) acc

                            Nothing ->
                                acc
                    )
                    Dict.empty
                    gathered.origins
            , customs = Types.hashesOf digests.rows keys gathered.customs
            }


{-| What this build knows of the whole program after the monomorphizer, before any later step has looked at a node: for the custom types what was
chosen for each and its layout, which of them were erased, what each member of a lambda set stands for by its hash, the hashes of the blocked members, the symbol and
the module of each specialization that has a home type with a hash of it, and the names of the specializations that the program starts from.
-}
type alias Whole =
    { types : List ( Name, Name )
    , layouts : List ( Name, Name )
    , erased : List ( Name, Maybe Name )
    , origins : Dict Int String
    , blocked : List Int
    , lambdaModules : Dict Int String
    , homeTypes : List ( String, ( String, Name ) )
    , roots : List Name
    }


{-| Returns what a build knows of the whole program.
-}
wholeOf : Env -> Whole
wholeOf env =
    { types = List.map Tuple.second env.customs.early
    , layouts = List.map Tuple.second env.customs.late
    , erased = env.erased
    , origins = env.origins
    , blocked = List.filterMap (\member -> Dict.get member env.gathered.hashes) (Dict.keys env.gathered.blocked)
    , lambdaModules =
        Dict.foldl
            (\member home acc ->
                case Dict.get member env.gathered.hashes of
                    Just hash ->
                        Dict.insert hash (UnitsRun.homeOfUnit home) acc

                    Nothing ->
                        acc
            )
            Dict.empty
            env.gathered.lambdaModules
    , homeTypes =
        List.map
            (\( specId, hash ) ->
                -- The module of its part, which is not always that of its global.
                ( Tuple.first (nameAt env.names specId), ( UnitsRun.homeOfUnit (CafHoistRun.homeOf env.registry specId), hash ) )
            )
            (homeTypesIn env)
    , roots = List.map (nameAt env.names >> Tuple.second) env.gathered.roots
    }


{-| Returns the functions whose declared types leave something open, with a hash of that.
-}
homeTypesIn : Env -> List ( Mono.SpecId, Name )
homeTypesIn env =
    List.filter
        (\( specId, _ ) ->
            case Array.get specId env.registry.reverseMapping of
                Just (Just ( Mono.Global _ _, _ )) ->
                    True

                _ ->
                    False
        )
        (Dict.toList env.gathered.homeTypes)


knownIn : Array ( Shapes.Kind, Name ) -> Int -> ( Shapes.Kind, Name )
knownIn known i =
    Maybe.withDefault ( Shapes.Unsure, ( 0, 0 ) ) (Array.get i known)


isAt : Int -> Array (Maybe a) -> Bool
isAt i items =
    case Array.get i items of
        Just (Just _) ->
            True

        _ ->
            False


at : Int -> Array (Maybe a) -> Maybe a
at i items =
    Array.get i items |> Maybe.andThen identity


nameAt : Array ( String, Name ) -> Mono.SpecId -> ( String, Name )
nameAt names specId =
    Maybe.withDefault ( "", ( 0, 0 ) ) (Array.get specId names)


wideAt : Array Name -> Int -> StableHash.Wide -> StableHash.Wide
wideAt digests i =
    StableHash.pairW (Maybe.withDefault ( 0, 0 ) (Array.get i digests))


{-| Returns the parts of the program, in the order of the index.
-}
labels : Env -> List Units.UnitId
labels env =
    Dict.keys env.members



-- ====== THE TABLES OF A FILE ======


{-| The tables of a file while it is made. The maps go from what the build has to the position in the file, and the lists are in
reverse.

A file that takes rows over from a file of the last build beside those of this build (`indexMerged`) has `valueAt`: every row that it has by what the row
says, with the positions of this file in it, so that a row that comes from both is in the file once. `oldRowAt` goes from the position of a row in the
file of the last build to its position here. The table of a build has each row once (`SpecCodec`), so a file that is made from it alone needs neither.

-}
type alias Table =
    { rowAt : Dict Int Int
    , oldRowAt : Dict Int Int
    , valueAt : Maybe (Dict ( Int, List Int, ( List Int, List Int ) ) Int)
    , rows : List Row
    , rowCount : Int
    , stringAt : Dict String Int
    , strings : List String
    , stringCount : Int
    , specAt : Dict Mono.SpecId Int
    , specs : List Mono.SpecId
    , specCount : Int
    }


{-| Returns the tables with these specializations as the first ones.
-}
startTable : List Mono.SpecId -> Table
startTable specs =
    { rowAt = Dict.empty
    , oldRowAt = Dict.empty
    , valueAt = Nothing
    , rows = []
    , rowCount = 0
    , stringAt = Dict.empty
    , strings = []
    , stringCount = 0
    , specAt = Dict.fromList (List.indexedMap (\i specId -> ( specId, i )) specs)
    , specs = List.reverse specs
    , specCount = List.length specs
    }


useString : String -> Table -> ( Int, Table )
useString s table =
    case Dict.get s table.stringAt of
        Just i ->
            ( i, table )

        Nothing ->
            ( table.stringCount
            , { table | stringAt = Dict.insert s table.stringCount table.stringAt, strings = s :: table.strings, stringCount = table.stringCount + 1 }
            )


useSpec : Mono.SpecId -> Table -> ( Int, Table )
useSpec specId table =
    case Dict.get specId table.specAt of
        Just i ->
            ( i, table )

        Nothing ->
            ( table.specCount
            , { table | specAt = Dict.insert specId table.specCount table.specAt, specs = specId :: table.specs, specCount = table.specCount + 1 }
            )


{-| Returns the position of a row of the build's table, after adding it and the rows it is made of if they are new.
-}
useRow : Env -> Int -> Table -> ( Int, Table )
useRow env i table =
    case Dict.get i table.rowAt of
        Just j ->
            ( j, table )

        Nothing ->
            case Array.get i env.rows of
                Just (Row tag nums ss kids) ->
                    let
                        ( kids1, t1 ) =
                            useAll (useRow env) kids table

                        ( ss1, t2 ) =
                            useAll (\s -> useString (Maybe.withDefault "" (Array.get s env.strings))) ss t1

                        ( j, t3 ) =
                            addRow tag nums ss1 kids1 t2
                    in
                    ( j, { t3 | rowAt = Dict.insert i j t3.rowAt } )

                Nothing ->
                    ( 0, table )


{-| Returns the position of a row that is given with the positions of this file in it, after adding it if the file has not got it.
-}
addRow : Int -> List Int -> List Int -> List Int -> Table -> ( Int, Table )
addRow tag nums ss kids table =
    case table.valueAt of
        Nothing ->
            ( table.rowCount, { table | rows = Row tag nums ss kids :: table.rows, rowCount = table.rowCount + 1 } )

        Just valueAt ->
            case Dict.get ( tag, nums, ( ss, kids ) ) valueAt of
                Just j ->
                    ( j, table )

                Nothing ->
                    ( table.rowCount
                    , { table | valueAt = Just (Dict.insert ( tag, nums, ( ss, kids ) ) table.rowCount valueAt), rows = Row tag nums ss kids :: table.rows, rowCount = table.rowCount + 1 }
                    )


{-| The tables of a file of the last build, for the rows that are taken over from it: its rows, its strings, and for each of its names the specialization
of this build.
-}
type alias Old =
    { rows : Array Row
    , strings : Array String
    , specs : Array (Maybe Mono.SpecId)
    }


{-| Does for a row of a file of the last build what `useRow` does for one of the build's table, in the same order: the rows it is made of, its strings,
and then the row.
-}
useOldRow : Old -> Int -> Table -> ( Int, Table )
useOldRow old i table =
    case Dict.get i table.oldRowAt of
        Just j ->
            ( j, table )

        Nothing ->
            case Array.get i old.rows of
                Just (Row tag nums ss kids) ->
                    let
                        ( kids1, t1 ) =
                            useAll (useOldRow old) kids table

                        ( ss1, t2 ) =
                            useAll (useOldString old) ss t1

                        ( j, t3 ) =
                            addRow tag nums ss1 kids1 t2
                    in
                    ( j, { t3 | oldRowAt = Dict.insert i j t3.oldRowAt } )

                Nothing ->
                    ( 0, table )


useOldString : Old -> Int -> Table -> ( Int, Table )
useOldString old i =
    useString (Maybe.withDefault "" (Array.get i old.strings))


useOldSpecs : Old -> List Int -> Table -> ( List Int, Table )
useOldSpecs old positions =
    useAll useSpec (List.filterMap (\i -> Array.get i old.specs |> Maybe.andThen identity) positions)


{-| Does for a row of facts of a file of the last build what `useItem` does for one that this build made, in the same order.
-}
useOldItem : Old -> Maybe Stored -> Table -> ( Maybe Stored, Table )
useOldItem old maybeStored t0 =
    case maybeStored of
        Nothing ->
            ( Nothing, t0 )

        Just stored ->
            let
                ( rows, t1 ) =
                    useAll (useOldRow old) stored.rows t0

                ( strings, t2 ) =
                    useAll (useOldString old) stored.strings t1

                ( specs, t3 ) =
                    useOldSpecs old stored.specs t2

                ( lambdas, t4 ) =
                    useAll (useOldString old) stored.lambdas t3
            in
            ( Just { rows = rows, strings = strings, specs = specs, lambdas = lambdas, vars = stored.vars, blob = stored.blob }, t4 )


{-| Returns what the member of a lambda set stands for in words, or an empty text for a lambda.
-}
originOf : Env -> Int -> String
originOf env row =
    case Array.get row env.rows of
        Just (Row _ [ high, low ] _ _) ->
            Maybe.withDefault "" (Dict.get (high * 67108864 + low) env.origins)

        _ ->
            ""


useAll : (a -> Table -> ( b, Table )) -> List a -> Table -> ( List b, Table )
useAll use items table =
    case items of
        [] ->
            ( [], table )

        _ ->
            case List.foldl (\item ( acc, t ) -> use item t |> Tuple.mapFirst (\i -> i :: acc)) ( [], table ) items of
                ( acc, t ) ->
                    ( List.reverse acc, t )


useItem : Env -> Codec.Item -> Table -> ( Stored, Table )
useItem env item t0 =
    let
        ( rows, t1 ) =
            useAll (useRow env) item.rows t0

        ( strings, t2 ) =
            useAll (\s -> useString (Maybe.withDefault "" (Array.get s env.strings))) item.strings t1

        ( specs, t3 ) =
            useAll useSpec item.specs t2

        ( lambdas, t4 ) =
            useAll (\uid -> useString (closureAt env uid)) item.uids t3
    in
    ( { rows = rows, strings = strings, specs = specs, lambdas = lambdas, vars = item.vars, blob = item.blob }, t4 )


useMaybe : Env -> Maybe Codec.Item -> Table -> ( Maybe Stored, Table )
useMaybe env maybeItem table =
    case maybeItem of
        Just item ->
            Tuple.mapFirst Just (useItem env item table)

        Nothing ->
            ( Nothing, table )


closureAt : Env -> Int -> String
closureAt env uid =
    Maybe.withDefault "" (Dict.get uid env.gathered.closureSymbols)


{-| Adds the hash of what a row says. It does not depend on the file that the row is in.
-}
maybeHash : Env -> Maybe Codec.Item -> StableHash.Wide -> StableHash.Wide
maybeHash env =
    Hashes.maybeHash .uids { stringOf = Hashes.digestIn env.stringDigests, rowOf = Hashes.digestIn env.digests, nameOf = \specId -> Tuple.second (nameAt env.names specId), closureOf = closureAt env }



-- ====== A PART ======


{-| Returns the hashes of what others see of a specialization. They follow from its own rows and never from who else refers to it: a build that has not
looked at the others must find the same.

What the choice of the representations sees of it is the type of its node, which is the first type of its row, and what the index has. It has a row there
for one that others use at another type too, which says no more than that type (`Hashes.saysMore`).

-}
offersOf : Env -> Mono.SpecId -> Parts.Offers
offersOf env specId =
    let
        gathered : Gathered
        gathered =
            env.gathered

        nodeType : StableHash.Wide -> StableHash.Wide
        nodeType h =
            case at specId gathered.source |> Maybe.map .rows of
                Just (first :: _) ->
                    wideAt env.digests first h

                _ ->
                    h
    in
    case Dict.get specId env.offers of
        Just given ->
            given

        Nothing ->
            { source = StableHash.initW |> nodeType |> maybeHash env (at specId gathered.adds |> Hashes.saysMore) |> StableHash.finishW
            , inline = StableHash.initW |> maybeHash env (at specId gathered.inline) |> StableHash.finishW
            , optimize = StableHash.initW |> maybeHash env (at specId gathered.optimize) |> StableHash.finishW
            , emit = StableHash.initW |> maybeHash env (at specId gathered.emit) |> StableHash.finishW
            }


{-| What a part asks for, with the numbers of this build: types and members as rows of its table, and specializations of other parts. This is for
`readersOf`. `types` has every type at any depth, and `layouts` the custom types whose layout is in a slice of the unit (`layoutsIn`).
-}
type alias Asked =
    { types : List Int
    , layouts : List Int
    , members : List Int
    , fits : List ( Int, Name )
    , early : List Mono.SpecId
    , late : List Mono.SpecId
    }


{-| What a part was told of a specialization of another part that it asked for: the symbol and the name of that one, whether a step before the end of
inlining asked, whether a later one did, and the hashes of what the steps see of it.
-}
type alias Saw =
    { symbol : String
    , name : Name
    , early : Bool
    , late : Bool
    , offers : Parts.Offers
    }


{-| Returns what a part was told of each specialization of another part that it asked for, in the order of their symbols.
-}
sawOf : Env -> Asked -> List Saw
sawOf env asked =
    let
        early : Set Mono.SpecId
        early =
            Set.fromList asked.early

        late : Set Mono.SpecId
        late =
            Set.fromList asked.late
    in
    Set.toList (Set.union early late)
        |> List.map
            (\specId ->
                case nameAt env.names specId of
                    ( symbol, name ) ->
                        { symbol = symbol, name = name, early = Set.member specId early, late = Set.member specId late, offers = offersOf env specId }
            )
        |> List.sortBy .symbol


{-| What a part was told of the types, the layouts and the members that it asks for. A type or a layout is named by the hash of its layout key and has the
hash of what the build chose for it, or `Types.absent` when no table has it. A member is named by its hash and has what it stands for.
-}
type alias Answers =
    { types : List ( Name, Name )
    , layouts : List ( Name, Name )
    , members : List ( Int, String )
    }


{-| Returns the answers to what a part asks for of types, layouts and members.
-}
answersOf : Env -> Readers.Asks -> Answers
answersOf env asks =
    let
        said : List ( Int, ( Name, Name ) ) -> Dict Name Name
        said known =
            Dict.fromList (List.map Tuple.second known)

        early : Dict Name Name
        early =
            said env.customs.early

        late : Dict Name Name
        late =
            said env.customs.late

        answerIn : Dict Name Name -> Name -> ( Name, Name )
        answerIn table key =
            ( key, Maybe.withDefault Types.absent (Dict.get key table) )
    in
    { types = List.map (answerIn early) asks.types
    , layouts = List.map (answerIn late) asks.layouts
    , members = List.map (\member -> ( member, Maybe.withDefault "" (Dict.get member env.origins) )) asks.members
    }


{-| Makes a part, and returns what it asks for with it.
-}
partOf : Env -> Units.UnitId -> ( Part, Asked )
partOf env unit =
    let
        gathered : Gathered
        gathered =
            env.gathered

        own : List ( String, Mono.SpecId )
        own =
            Maybe.withDefault [] (Dict.get unit env.members)

        ( specs, t1 ) =
            List.foldl (specStep env) ( [], startTable (List.map Tuple.second own) ) own

        unitFacts : Maybe UnitFacts
        unitFacts =
            Dict.get unit env.units

        copied : Set Mono.SpecId
        copied =
            List.foldl (\( _, specId ) acc -> copiesInto gathered.copies specId acc) Set.empty own

        mentioned : List Mentions
        mentioned =
            List.filterMap (\specId -> at specId gathered.mentions) (List.map Tuple.second own ++ Set.toList copied)

        bySymbols : Set Mono.SpecId -> List Mono.SpecId
        bySymbols =
            Set.toList >> List.sortBy (\specId -> Tuple.first (nameAt env.names specId))

        -- What the inliner reads: also what the bodies it copied refer to.
        early : Set Mono.SpecId
        early =
            List.foldl (\m acc -> List.foldl Set.insert acc m.refs) copied mentioned

        -- What code generation reads is what the slices of the unit have, from the same walk. The optimizer reads the others. It can read a reference that
        -- no slice has.
        late : Set Mono.SpecId
        late =
            List.foldl
                (\( _, specId ) acc -> List.foldl Set.insert acc (refsAt specId gathered.refs ++ refsAt specId gathered.inlineRefs ++ listAt specId gathered.stamped))
                (Set.fromList (Maybe.withDefault [] (Maybe.map .reached unitFacts)))
                own

        elsewhere : Mono.SpecId -> Bool
        elsewhere specId =
            Array.get specId env.unitOf /= Just unit

        asked : Dict Units.UnitId (List Mono.SpecId)
        asked =
            List.foldr
                (\specId acc ->
                    case Array.get specId env.unitOf of
                        Just other ->
                            Dict.update other (\old -> Just (specId :: Maybe.withDefault [] old)) acc

                        Nothing ->
                            acc
                )
                Dict.empty
                (bySymbols (Set.filter elsewhere (Set.union early late)))

        askOf : ( Units.UnitId, List Mono.SpecId ) -> ( List Parts.Ask, Table ) -> ( List Parts.Ask, Table )
        askOf ( other, names ) ( acc, table ) =
            let
                ( positions, table1 ) =
                    useAll useSpec names table

                value : Mono.SpecId -> StableHash.Wide -> StableHash.Wide
                value specId =
                    Hashes.askValue { early = Set.member specId early, late = Set.member specId late } (offersOf env specId)
            in
            ( { part = Units.unitLabel other, names = positions, values = StableHash.finishW (List.foldl value StableHash.initW names) } :: acc, table1 )

        ( asks, t2 ) =
            List.foldl askOf ( [], t1 ) (Dict.toList asked)

        layouts : List ( String, Int )
        layouts =
            Maybe.withDefault [] (Maybe.map .layouts unitFacts)
                |> List.map (\( digest, row ) -> ( ( digest, Maybe.withDefault ( 0, 0 ) (Array.get row env.digests) ), ( digest, row ) ))
                -- Two types that differ only in the numbers of their variables have the same row.
                |> Dict.fromList
                |> Dict.values

        -- They are among the names asked for, so they add none to the table.
        ( through, t2b ) =
            useAll useSpec (bySymbols (Set.filter elsewhere (Set.diff late referred))) t2

        referred : Set Mono.SpecId
        referred =
            List.foldl
                (\( _, specId ) acc -> List.foldl Set.insert acc (refsAt specId gathered.refs ++ refsAt specId gathered.inlineRefs ++ listAt specId gathered.stamped))
                Set.empty
                own

        ( layoutRows, t3 ) =
            useAll (\( _, row ) -> useRow env row) layouts t2b

        ( erased, members ) =
            closed env (List.foldl (\m acc -> Set.union m.types acc) Set.empty mentioned)

        -- The types that a `case` tests are among those of the expressions (`Traverse.mapNodeTypesMaybe` visits the paths of a decision tree too), so
        -- this adds none. They are kept apart in the part for `Compiler.Facts.Sound`.
        ( looked, _ ) =
            closed env (List.foldl (\m acc -> Set.union m.types (Set.union m.tested acc)) Set.empty mentioned)

        byDigest : List Int -> List Int
        byDigest =
            List.sortBy (\row -> Maybe.withDefault ( 0, 0 ) (Array.get row env.digests))

        ( erasures, t4 ) =
            useAll (useRow env) (byDigest erased) t3

        ( tested, t5 ) =
            useAll (useRow env) (byDigest (Set.toList (List.foldl (\m acc -> Set.union m.tested acc) Set.empty mentioned))) t4

        ( memberRows, t6 ) =
            useAll
                (\row table ->
                    let
                        ( member, table1 ) =
                            useRow env row table
                    in
                    useString (originOf env row) table1 |> Tuple.mapFirst (Tuple.pair member)
                )
                (byDigest members)
                t5
    in
    ( { label = Units.unitLabel unit
      , unit = Maybe.withDefault "" (Maybe.map .key unitFacts)
      , hoisted = List.length (List.filter (\( _, specId ) -> isAt specId gathered.emit && UnitsRun.isHoist env.registry specId) own)
      , strings = List.reverse t6.strings
      , rows = List.reverse t6.rows
      , names = List.reverse (List.map (\specId -> Tuple.second (nameAt env.names specId)) t6.specs)
      , specs = List.reverse specs
      , asks = List.reverse asks
      , through = through
      , layouts = layoutRows
      , layoutsHash = StableHash.finishW (List.foldl (\( digest, _ ) -> StableHash.stringW digest) StableHash.initW layouts)
      , erasures = erasures
      , tested = tested
      , members = memberRows
      }
    , { types = looked
      , layouts = Set.toList (List.foldl (\( _, row ) acc -> layoutsIn env row acc) Set.empty layouts)
      , members = members
      , fits =
            List.concatMap (\( _, specId ) -> listAt specId gathered.values) own
                |> Set.fromList
                |> Set.toList
                |> List.filterMap (fitOf env)
      , early = List.filter elsewhere (Set.toList early)
      , late = List.filter elsewhere (Set.toList late)
      }
    )


{-| Adds the custom types whose layout the digest of a type has in it (`Compiler.GenerateMlir.Slices.typeDigest`): the type itself, and for a function
type those of its arguments and of its result, by the same rule. The types inside a list, a tuple, a record or a custom type count without their layouts,
so they are not among them.
-}
layoutsIn : Env -> Int -> Set Int -> Set Int
layoutsIn env row acc =
    case Array.get row env.rows of
        Just ((Row tag _ _ _) as found) ->
            if tag == 11 then
                Set.insert row acc

            else if tag == 12 then
                List.foldl (layoutsIn env) acc (Types.typesOfFunction found)

            else
                acc

        Nothing ->
            acc


{-| Returns the member and the key of a function type whose lambda set has one member that stands for a global, a constructor or an accessor. A call of a
value of this type may be made direct to a specialization with the same key.
-}
fitOf : Env -> Int -> Maybe ( Int, Name )
fitOf env i =
    case Array.get i env.rows of
        Just (Row 12 [ 2, 1 ] _ (member :: _)) ->
            let
                origin : String
                origin =
                    originOf env member
            in
            if origin == "" || String.startsWith "kernel " origin then
                Nothing

            else
                Shapes.shapeWith (\k -> Array.get k env.rows) (knownIn env.known) i
                    |> Shapes.keyOf 0
                    |> Maybe.map (Tuple.pair member)

        _ ->
            Nothing


listAt : Int -> Array (List a) -> List a
listAt i lists =
    Maybe.withDefault [] (Array.get i lists)


refsAt : Int -> Array (Maybe (List Mono.SpecId)) -> List Mono.SpecId
refsAt specId refs =
    Maybe.withDefault [] (at specId refs)


specStep : Env -> ( String, Mono.SpecId ) -> ( List Parts.SpecRows, Table ) -> ( List Parts.SpecRows, Table )
specStep env ( symbol, specId ) ( acc, t0 ) =
    let
        gathered : Gathered
        gathered =
            env.gathered

        ( source, t1 ) =
            useMaybe env (at specId gathered.source) t0

        ( inline, t2 ) =
            useMaybe env (at specId gathered.inline) t1

        ( optimize, t3 ) =
            useMaybe env (at specId gathered.optimize) t2

        ( closures, t4 ) =
            useMaybe env (at specId gathered.closures) t3

        ( emit, t5 ) =
            useMaybe env (at specId gathered.emit) t4

        sorted : List Mono.SpecId -> List Mono.SpecId
        sorted =
            List.sortBy (\other -> Tuple.first (nameAt env.names other))

        ( before, t6 ) =
            useAll useSpec (sorted (Maybe.withDefault [] (Maybe.map .refs (at specId gathered.mentions)))) t5

        ( inlined, t7 ) =
            useAll useSpec (sorted (refsAt specId gathered.inlineRefs)) t6

        ( final, t8 ) =
            useAll useSpec (sorted (refsAt specId gathered.refs)) t7

        ( stamped, t9 ) =
            useAll useSpec (sorted (Set.toList (Set.fromList (listAt specId gathered.stamped)))) t8

        ( copies, t10 ) =
            useAll useSpec (sorted (Maybe.withDefault [] (Dict.get specId gathered.copies))) t9

        -- Only of one that is there once inlining is done, as the others keep nothing in the program.
        ( called, t11 ) =
            useAll useSpec
                (if isAt specId gathered.inlineRefs then
                    sorted (Set.toList (Set.fromList (listAt specId gathered.called)))

                 else
                    []
                )
                t10
    in
    ( { symbol = symbol
      , source = source
      , inline = inline
      , optimize = optimize
      , closures = closures
      , emit = emit
      , offers = offersOf env specId
      , slice = Maybe.withDefault "" (Dict.get symbol env.slices)
      , before = before
      , inlined = inlined
      , final = final
      , stamped = stamped
      , copies = copies
      , called = called
      }
        :: acc
    , t11
    )


{-| Adds the specializations whose bodies ended up in this one: those copied into it, and those that were copied into them before.
-}
copiesInto : Dict Mono.SpecId (List Mono.SpecId) -> Mono.SpecId -> Set Mono.SpecId -> Set Mono.SpecId
copiesInto copies specId acc =
    List.foldl
        (\from seen ->
            if Set.member from seen then
                seen

            else
                copiesInto copies from (Set.insert from seen)
        )
        acc
        (Maybe.withDefault [] (Dict.get specId copies))


{-| Returns the types and the members of lambda sets that are in types, at any depth, with the types themselves. Those without parts
are left out, as nothing is chosen for them.
-}
closed : Env -> Set Int -> ( List Int, List Int )
closed env start =
    let
        go : Int -> Set Int -> Set Int
        go i seen =
            if i < 6 || Set.member i seen then
                seen

            else
                case Array.get i env.rows of
                    Just (Row _ _ _ kids) ->
                        List.foldl go (Set.insert i seen) kids

                    Nothing ->
                        seen
    in
    Set.foldl go Set.empty start
        |> Set.toList
        |> List.partition
            (\i ->
                case Array.get i env.rows of
                    Just row ->
                        not (Codec.isMember row)

                    Nothing ->
                        True
            )


{-| Returns the sections of the state file that specializations are in, with the hash of each, or an empty one for a section that
the file does not have. The section of a specialization is that of its global.
-}
sectionsOf : Env -> List Mono.SpecId -> List ( String, String )
sectionsOf env specs =
    List.foldl
        (\specId acc ->
            case Array.get specId env.registry.reverseMapping of
                Just (Just ( Mono.Global home _, _ )) ->
                    Set.insert (UnitsRun.homeOfUnit home) acc

                _ ->
                    acc
        )
        Set.empty
        specs
        |> Set.toList
        |> List.map (\home -> ( home, Maybe.withDefault "" (Dict.get home env.sections) ))



-- ====== THE READERS ======


{-| Makes the file that says which part asks for what, given what each asks for, in the order of `labels`.
-}
readersOf : Env -> List Asked -> Readers
readersOf env asked =
    readersFrom env (List.concatMap Tuple.second (namesOf env)) (List.map (asksOf env) asked)


{-| Returns the names of the specializations of each part, in the order of the index.
-}
namesOf : Env -> List ( Units.UnitId, List Name )
namesOf env =
    List.map (Tuple.mapSecond (List.map (\( _, specId ) -> Tuple.second (nameAt env.names specId)))) (Dict.toList env.members)


{-| Returns what a part asks for in terms that are the same in every build: custom types by the hashes of their layout keys, members by their hashes, and
specializations by their names.

A type is named by its layout key, as the tables of the compiler have one entry for all the types with one key, and a part may have the type in another
form than the table. A type that is no custom type has nothing chosen for it, and is left out. A member is written by its hash, or no facts are written at
all (`prepare`, `no-hash`). One that is not counts in `lost`.

-}
asksOf : Env -> Asked -> Readers.Asks
asksOf env asked =
    let
        customs : List Int -> List Name
        customs rows =
            List.filterMap
                (\row ->
                    case Array.get row env.rows of
                        Just (Row 11 _ _ _) ->
                            Array.get row env.keys

                        _ ->
                            Nothing
                )
                rows
                |> Set.fromList
                |> Set.toList

        hashOf : Int -> Maybe Int
        hashOf row =
            Maybe.andThen Codec.memberHashOf (Array.get row env.rows)

        ( members, lostMembers ) =
            List.foldl
                (\row ( found, lost ) ->
                    case hashOf row of
                        Just hash ->
                            ( Set.insert hash found, lost )

                        Nothing ->
                            ( found, lost + 1 )
                )
                ( Set.empty, 0 )
                asked.members

        ( fits, lostFits ) =
            List.foldl
                (\( row, key ) ( found, lost ) ->
                    case hashOf row of
                        Just hash ->
                            ( Set.insert ( hash, key ) found, lost )

                        Nothing ->
                            ( found, lost + 1 )
                )
                ( Set.empty, 0 )
                asked.fits

        names : List Mono.SpecId -> List Name
        names specs =
            List.map (\specId -> Tuple.second (nameAt env.names specId)) specs |> Set.fromList |> Set.toList
    in
    { types = customs asked.types
    , layouts = customs asked.layouts
    , members = Set.toList members
    , fits = Set.toList fits
    , early = names asked.early
    , late = names asked.late
    , lost = lostMembers + lostFits
    }


{-| Makes the file of the readers from what each part asks for, in the order of the index. `names` are the names of the specializations of the whole program
in the order of the index. The tables of the custom types, what the members stand for and the erased types are those of this build.

Nothing that a part asks for is left out without a word. A type that no table has is listed with `Types.absent` in the place of what is said of it, so that
the part is found when a table comes to have it. A specialization that is not among `names` counts in `lost`, and a part with any is taken as concerned by
every change (`Compiler.Facts.Predict`).

-}
readersFrom : Env -> List Name -> List Readers.Asks -> Readers
readersFrom env names asks =
    let
        placesOf : List a -> (a -> comparable) -> Dict comparable Int
        placesOf items keyOf =
            Dict.fromList (List.indexedMap (\i item -> ( keyOf item, i )) items)

        -- The places of the items, and how many of them have none.
        placed : Dict comparable Int -> List comparable -> ( List Int, Int )
        placed places items =
            List.foldl
                (\item ( found, lost ) ->
                    case Dict.get item places of
                        Just place ->
                            ( Set.insert place found, lost )

                        Nothing ->
                            ( found, lost + 1 )
                )
                ( Set.empty, 0 )
                items
                |> Tuple.mapFirst Set.toList

        withAbsent : List ( Int, ( Name, Name ) ) -> (Readers.Asks -> List Name) -> List ( Name, Name )
        withAbsent known field =
            List.foldl
                (\part acc ->
                    List.foldl
                        (\key inner ->
                            if Dict.member key inner then
                                inner

                            else
                                Dict.insert key Types.absent inner
                        )
                        acc
                        (field part)
                )
                (Dict.fromList (List.map Tuple.second known))
                asks
                |> Dict.toList

        types : List ( Name, Name )
        types =
            withAbsent env.customs.early .types

        layouts : List ( Name, Name )
        layouts =
            withAbsent env.customs.late .layouts

        members : List Int
        members =
            List.foldl (\part acc -> List.foldl Set.insert (List.foldl (Tuple.first >> Set.insert) acc part.fits) part.members) Set.empty asks
                |> Set.toList

        originOfMember : Int -> String
        originOfMember hash =
            Maybe.withDefault "" (Dict.get hash env.origins)

        origins : List String
        origins =
            List.foldl (\hash -> Set.insert (originOfMember hash)) Set.empty members |> Set.toList

        typeAt : Dict Name Int
        typeAt =
            placesOf types Tuple.first

        layoutAt : Dict Name Int
        layoutAt =
            placesOf layouts Tuple.first

        memberAt : Dict Int Int
        memberAt =
            placesOf members identity

        originAt : Dict String Int
        originAt =
            placesOf origins identity

        -- Every member of a fit is among `members`.
        fitsOf : Readers.Asks -> List ( Int, Name )
        fitsOf part =
            List.map (\( member, key ) -> ( Maybe.withDefault 0 (Dict.get member memberAt), key )) part.fits

        fits : List ( Int, Name )
        fits =
            List.foldl (\part acc -> List.foldl Set.insert acc (fitsOf part)) Set.empty asks |> Set.toList

        fitAt : Dict ( Int, Name ) Int
        fitAt =
            placesOf fits identity

        specAt : Dict Name Int
        specAt =
            placesOf names identity
    in
    { types = types
    , layouts = layouts
    , origins = origins
    , members = List.map (\hash -> ( hash, Maybe.withDefault 0 (Dict.get (originOfMember hash) originAt) )) members
    , fits = fits
    , erased = env.erased
    , parts =
        List.map
            (\part ->
                let
                    ( typesAsked, lostTypes ) =
                        placed typeAt part.types

                    ( layoutsAsked, lostLayouts ) =
                        placed layoutAt part.layouts

                    ( membersAsked, lostMembers ) =
                        placed memberAt part.members

                    ( fitsAsked, lostFits ) =
                        placed fitAt (fitsOf part)

                    ( early, lostEarly ) =
                        placed specAt part.early

                    ( late, lostLate ) =
                        placed specAt part.late
                in
                { types = typesAsked
                , layouts = layoutsAsked
                , members = membersAsked
                , fits = fitsAsked
                , early = early
                , late = late
                , lost = part.lost + lostTypes + lostLayouts + lostMembers + lostFits + lostEarly + lostLate
                }
            )
            asks
    }



-- ====== THE INDEX ======


{-| Makes the index, given the hash that names the file of the readers, and for each part in the order of `labels` the hash that names its file, the key of
its unit and the labels of the parts that it reads.
-}
indexOf : Env -> StateFiles -> String -> List { a | file : String, unit : String, asks : List String } -> Index
indexOf env files readers made =
    indexWith env files readers Nothing (Dict.toList env.members) made


{-| Makes an index that has only these parts, for a build that has made a part of the program. Each part comes with the hash that names its file, the key of its unit and the labels
of the parts that it reads. What the index says of the whole program is what this build knows of it.
-}
pieceOf : Env -> StateFiles -> List ( Units.UnitId, { a | file : String, unit : String, asks : List String } ) -> Index
pieceOf env files made =
    indexWith env
        files
        ""
        Nothing
        (List.map (\( unit, _ ) -> ( unit, Maybe.withDefault [] (Dict.get unit env.members) )) made)
        (List.map Tuple.second made)


{-| What a build that has made a part of the program takes over from the index of the last build: that index, for each of its names the specialization of
this build (`specs`, in the order of `index.names`), and the labels of the parts that are not taken over, because the build made them again or because the
program has them no more (`joined`).
-}
type alias Kept =
    { index : Index
    , specs : List (Maybe Mono.SpecId)
    , joined : Set String
    }


{-| Makes the index of the whole program in a build that has made a part of it. `made` are the parts that the build made, each with the hash that names its
file, the key of its unit and the labels of the parts that it reads. Every other part of the index of the last build is taken over (`Kept`): its row, with
the sections of the state file as they are now, and the rows of its specializations as they were, with the positions of this index in them. Nothing of them
is made again. What the index says of the whole program is what this build knows of it, as in `pieceOf`.

The index is the one that a build of the whole program writes, byte for byte: the parts are in the order of their units, and every string, row and name
gets its position when it is first used in that order, which is how `indexOf` gives them out. The result is `Err` when a specialization of a part that is
taken over is one that this build does not know.

-}
indexMerged : Env -> StateFiles -> String -> Kept -> List ( Units.UnitId, { a | file : String, unit : String, asks : List String } ) -> Result String Index
indexMerged env files readers kept made =
    let
        oldSpecs : Array (Maybe Mono.SpecId)
        oldSpecs =
            Array.fromList kept.specs

        oldLabels : Array String
        oldLabels =
            Array.fromList (List.map .label kept.index.parts)

        oldRows : Array Parts.SpecRow
        oldRows =
            Array.fromList kept.index.specs

        oldNames : Array Name
        oldNames =
            Array.fromList kept.index.names

        known : Int -> Bool
        known i =
            (Array.get i oldSpecs |> Maybe.andThen identity) /= Nothing

        -- Whether this build knows every specialization that the row names.
        resolves : Parts.SpecRow -> Bool
        resolves row =
            List.all known row.refs
                && List.all known row.needs
                && List.all known row.edges
                && List.all (\item -> List.all known (Maybe.withDefault [] (Maybe.map .specs item))) [ row.adds, row.graph, row.chain, row.madeAs ]

        -- The parts that are taken over, each with its specializations and their rows, and whether this build knows all of them.
        taken : List ( Units.UnitId, ( List ( Mono.SpecId, ( Name, Parts.SpecRow ) ), { file : String, unit : String, asks : List String } ) )
        taken =
            List.foldl
                (\part ( from, acc ) ->
                    ( from + part.specs
                    , if Set.member part.label kept.joined then
                        acc

                      else
                        ( Units.unitOfLabel part.label
                        , ( List.filterMap
                                (\i -> Maybe.map3 (\specId name row -> ( specId, ( name, row ) )) (Array.get i oldSpecs |> Maybe.andThen identity) (Array.get i oldNames) (Array.get i oldRows))
                                (List.range from (from + part.specs - 1))
                          , { file = part.file, unit = part.unit, asks = List.filterMap (\i -> Array.get i oldLabels) part.asks }
                          )
                        )
                            :: acc
                    )
                )
                ( 0, [] )
                kept.index.parts
                |> Tuple.second

        -- This build knows every specialization of the parts that are taken over, and every one that their rows name, and every part that they read.
        whole : Bool
        whole =
            List.map2
                (\( _, ( specs, part ) ) row -> List.length specs == row.specs && List.length part.asks == List.length row.asks && List.all (\( _, ( _, spec ) ) -> resolves spec) specs)
                (List.reverse taken)
                (List.filter (\part -> not (Set.member part.label kept.joined)) kept.index.parts)
                |> List.all identity

        own : List ( Units.UnitId, ( List ( String, Mono.SpecId ), { file : String, unit : String, asks : List String } ) )
        own =
            List.map (\( unit, part ) -> ( unit, ( Maybe.withDefault [] (Dict.get unit env.members), { file = part.file, unit = part.unit, asks = part.asks } ) )) made

        all : List ( Units.UnitId, ( List ( String, Mono.SpecId ), { file : String, unit : String, asks : List String } ) )
        all =
            List.sortBy Tuple.first (own ++ List.map (Tuple.mapSecond (Tuple.mapFirst (List.map (\( specId, _ ) -> ( "", specId ))))) taken)
    in
    if not whole then
        Err "kept-unknown"

    else if List.length all /= Set.size (Set.fromList (List.map Tuple.first all)) then
        Err "kept-twice"

    else
        let
            index : Index
            index =
                indexWith env
                    files
                    readers
                    (Just
                        { rows = Dict.fromList (List.concatMap (Tuple.second >> Tuple.first) taken)
                        , sections =
                            List.filter (\part -> not (Set.member part.label kept.joined)) kept.index.parts
                                |> List.map (\part -> ( part.label, List.map Tuple.first part.sections ))
                                |> Dict.fromList
                        , old = { rows = Array.fromList kept.index.rows, strings = Array.fromList kept.index.strings, specs = oldSpecs }
                        }
                    )
                    (List.map (Tuple.mapSecond Tuple.first) all)
                    (List.map (Tuple.second >> Tuple.second) all)
        in
        -- A row that is taken over and names a specialization of no part would give the index a name too many.
        if List.length index.names /= List.sum (List.map .specs index.parts) then
            Err "kept-dangling"

        else
            Ok index


{-| What an index says of the whole program and not of one part: the number of units of each module, the blocked members, the hash of the open declared
types of each part, the specializations that the program starts from, and the types that did not get the ordinary representation with what they got. Types
and specializations are here by their hashes, so that the tables of two indexes can be compared.
-}
type alias IndexTables =
    { buckets : List ( String, Int )
    , blocked : List Int
    , homeTypes : List ( String, Name )
    , roots : List Name
    , erased : List Name
    , nullable : List ( Name, String )
    , tagged : List ( Name, String )
    }


{-| Returns what an index says of the whole program.
-}
tablesOf : Index -> IndexTables
tablesOf index =
    let
        digests : { strings : Array Name, rows : Array Name }
        digests =
            Hashes.tableOf index.strings index.rows

        names : Array Name
        names =
            Array.fromList index.names

        formed : List ( Int, String ) -> List ( Name, String )
        formed =
            List.map (Tuple.mapFirst (Hashes.digestIn digests.rows))
    in
    { buckets = index.buckets
    , blocked = index.blocked
    , homeTypes = index.homeTypes
    , roots = List.map (Hashes.digestIn names) index.roots
    , erased = List.map (Hashes.digestIn digests.rows) index.erased
    , nullable = formed index.nullable
    , tagged = formed index.tagged
    }


{-| Names the first table that two indexes do not have the same of, if there is one.
-}
tablesDiffer : IndexTables -> IndexTables -> Maybe String
tablesDiffer a b =
    List.filterMap identity
        [ differs "the units of the modules" a.buckets b.buckets
        , differs "the blocked members" a.blocked b.blocked
        , differs "the open declared types" a.homeTypes b.homeTypes
        , differs "the roots" a.roots b.roots
        , differs "the erased types" a.erased b.erased
        , differs "the nullable types" a.nullable b.nullable
        , differs "the types with tagged values" a.tagged b.tagged
        ]
        |> List.head


differs : String -> a -> a -> Maybe String
differs what a b =
    if a == b then
        Nothing

    else
        Just what


indexWith :
    Env
    -> StateFiles
    -> String
    -> Maybe { rows : Dict Mono.SpecId ( Name, Parts.SpecRow ), sections : Dict String (List String), old : Old }
    -> List ( Units.UnitId, List ( String, Mono.SpecId ) )
    -> List { a | file : String, unit : String, asks : List String }
    -> Index
indexWith env files readers kept units made =
    let
        gathered : Gathered
        gathered =
            env.gathered

        -- The row of a specialization that is taken over from the index of the last build, with the positions of this index.
        keptStep : Old -> Parts.SpecRow -> ( List Parts.SpecRow, Table ) -> ( List Parts.SpecRow, Table )
        keptStep old row ( acc, t0 ) =
            let
                ( homeAt, t1 ) =
                    useOldString old row.home t0

                ( globalAt, t2 ) =
                    useOldString old row.name t1

                ( adds, t3 ) =
                    useOldItem old row.adds t2

                ( graph, t4 ) =
                    useOldItem old row.graph t3

                ( chain, t5 ) =
                    useOldItem old row.chain t4

                ( madeAs, t5a ) =
                    useOldItem old row.madeAs t5

                ( refs, t6 ) =
                    useOldSpecs old row.refs t5a

                ( needs, t7 ) =
                    useOldSpecs old row.needs t6

                ( edges, t8 ) =
                    useOldSpecs old row.edges t7
            in
            ( { row | home = homeAt, name = globalAt, adds = adds, graph = graph, chain = chain, madeAs = madeAs, refs = refs, needs = needs, edges = Set.toList (Set.fromList edges) } :: acc
            , t8
            )

        start : Table
        start =
            let
                table : Table
                table =
                    startTable specs
            in
            if kept == Nothing then
                table

            else
                { table | valueAt = Just Dict.empty }

        specs : List Mono.SpecId
        specs =
            List.concatMap (\( _, own ) -> List.map Tuple.second own) units

        placeOf : Dict String Int
        placeOf =
            Dict.fromList (List.indexedMap (\i ( unit, _ ) -> ( Units.unitLabel unit, i )) units)

        step : Mono.SpecId -> ( List Parts.SpecRow, Table ) -> ( List Parts.SpecRow, Table )
        step specId state =
            case Maybe.andThen (\some -> Maybe.map (Tuple.pair some.old) (Dict.get specId some.rows)) kept of
                Just ( old, ( _, row ) ) ->
                    keptStep old row state

                Nothing ->
                    ownStep specId state

        ownStep : Mono.SpecId -> ( List Parts.SpecRow, Table ) -> ( List Parts.SpecRow, Table )
        ownStep specId ( acc, t0 ) =
            let
                ( home, name ) =
                    case Array.get specId env.registry.reverseMapping of
                        Just (Just ( Mono.Global canonical global, _ )) ->
                            -- The numbers of the hoisted constants run through the program, so an edit elsewhere changes them.
                            ( UnitsRun.homeOfUnit canonical
                            , if UnitsRun.isHoist env.registry specId then
                                CafHoistRun.hoistPrefix

                              else
                                global
                            )

                        Just (Just ( Mono.Accessor field, _ )) ->
                            ( "", field )

                        _ ->
                            ( "", "" )

                ( homeAt, t1 ) =
                    useString home t0

                ( globalAt, t2 ) =
                    useString name t1

                ( adds, t3 ) =
                    useMaybe env (at specId gathered.adds) t2

                ( graph, t4 ) =
                    useMaybe env (at specId gathered.graph) t3

                ( chain, t5 ) =
                    useMaybe env (at specId gathered.chain) t4

                sorted : List Mono.SpecId -> List Mono.SpecId
                sorted =
                    List.sortBy (\other -> Tuple.first (nameAt env.names other))

                ( madeAs, t5a ) =
                    useMaybe env (at specId env.made) t5

                ( refs, t6 ) =
                    useAll useSpec (sorted (refsAt specId gathered.refs)) t5a

                ( needs, t7 ) =
                    useAll useSpec (sorted (needsOf specId)) t6

                -- All of these are among the references and the needs, so the table has them.
                ( edges, t8 ) =
                    if isAt specId gathered.emit then
                        useAll useSpec (refsAt specId gathered.inlineRefs ++ listAt specId gathered.called) t7

                    else
                        ( [], t7 )
            in
            ( { home = homeAt
              , name = globalAt
              , live = isAt specId gathered.emit
              , made = specId >= gathered.given
              , loops = BitSet.member specId gathered.loops
              , counts = isAt specId gathered.emit && UnitsRun.isCounted env.registry gathered.plan specId
              , arity = Maybe.withDefault 0 (Maybe.map ((+) 1) (at specId gathered.arities))
              , shows =
                    case at specId gathered.shows of
                        Just (Ok n) ->
                            n + 3

                        Just (Err "define") ->
                            1

                        Just (Err _) ->
                            2

                        Nothing ->
                            0
              , decided = Maybe.map (\item -> StableHash.finishW (maybeHash env (Just item) StableHash.initW)) (at specId gathered.decided)
              , adds = adds
              , graph = graph
              , chain = chain
              , madeAs = madeAs
              , refs = refs
              , needs = needs
              , edges = Set.toList (Set.fromList edges)
              , holds = List.sort (List.filterMap (\member -> Dict.get member gathered.hashes) (listAt specId gathered.holds))
              }
                :: acc
            , t8
            )

        needsOf : Mono.SpecId -> List Mono.SpecId
        needsOf specId =
            if isAt specId gathered.emit then
                Set.diff
                    (Set.fromList (refsAt specId gathered.inlineRefs ++ listAt specId gathered.called ++ listAt specId gathered.stamped))
                    (Set.fromList (refsAt specId gathered.refs))
                    |> Set.toList

            else
                []

        ( specRows, u1 ) =
            List.foldl step ( [], start ) specs

        ( erased, u3 ) =
            formRows env gathered.forms.erased u1

        ( nullable, u4 ) =
            formRows env gathered.forms.nullable u3

        ( tagged, u5 ) =
            formRows env gathered.forms.tagged u4

        ( roots, u6 ) =
            useAll useSpec gathered.roots u5
    in
    { state = files.state
    , definitions = files.definitions
    , strings = List.reverse u6.strings
    , rows = List.reverse u6.rows
    , names =
        List.reverse
            (List.map
                (\specId ->
                    -- One that is taken over keeps the name that it had.
                    case Maybe.andThen (\some -> Dict.get specId some.rows) kept of
                        Just ( name, _ ) ->
                            name

                        Nothing ->
                            Tuple.second (nameAt env.names specId)
                )
                u6.specs
            )
    , parts =
        List.map2
            (\( unit, own ) part ->
                { label = Units.unitLabel unit
                , file = part.file
                , unit = part.unit
                , sections =
                    -- A part that is taken over is in the sections that it was in, and their hashes are those of this build.
                    case Maybe.andThen (\some -> Dict.get (Units.unitLabel unit) some.sections) kept of
                        Just homes ->
                            List.map (\home -> ( home, Maybe.withDefault "" (Dict.get home env.sections) )) homes

                        Nothing ->
                            sectionsOf env (List.map Tuple.second own)
                , specs = List.length own
                , asks = List.filterMap (\label -> Dict.get label placeOf) part.asks
                }
            )
            units
            made
    , buckets = Dict.toList gathered.plan.buckets
    , specs = List.reverse specRows
    , blocked = List.filterMap (\member -> Dict.get member gathered.hashes) (Dict.keys gathered.blocked) |> List.sort
    , homeTypes =
        List.foldl
            (\( specId, hash ) ->
                Dict.update (Units.unitLabel (Maybe.withDefault Units.linkUnit (Array.get specId env.unitOf))) (Maybe.withDefault ( 0, 0 ) >> Hashes.plus hash >> Just)
            )
            Dict.empty
            (homeTypesIn env)
            |> Dict.toList
    , roots = roots
    , readers = readers
    , erased = List.map Tuple.first erased
    , nullable = nullable
    , tagged = tagged
    }


{-| Returns the rows of types with what was chosen for each, in the order of their hashes.
-}
formRows : Env -> List ( Int, String ) -> Table -> ( List ( Int, String ), Table )
formRows env forms table =
    List.foldl
        (\( row, form ) ( acc, t ) -> useRow env row t |> Tuple.mapFirst (\i -> ( i, form ) :: acc))
        ( [], table )
        (List.sortBy (\( row, _ ) -> Maybe.withDefault ( 0, 0 ) (Array.get row env.digests)) forms)
        |> Tuple.mapFirst List.reverse
