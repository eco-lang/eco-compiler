module Compiler.Facts.Assemble exposing (Env, prepare, prepareBeside, Whole, wholeOf, sameForms, labels, partOf, Asked, Saw, sawOf, Answers, answersOf, asksOf, placed, namesOf, ForIndex, indexOf, pieceOf, Kept, indexMerged, IndexTables, tablesOf, tablesDiffer, StateFiles)

{-| Turns what a build collected (`Compiler.Facts.Gather`) into the files that it leaves for the next one
(`Compiler.Facts.Parts`). `prepare` finds which part each specialization is in, and gives every type, string and
specialization its stable hash. `partOf` then makes one part, and `indexOf` the index of all, which has for each part what it asks of the rest
of the program.

@docs Env, prepare, prepareBeside, Whole, wholeOf, sameForms, labels, partOf, Asked, Saw, sawOf, Answers, answersOf, asksOf, placed, namesOf, ForIndex, indexOf, pieceOf, Kept, indexMerged, IndexTables, tablesOf, tablesDiffer, StateFiles

-}

import Array exposing (Array)
import Bytes exposing (Bytes)
import Compiler.Core.StableHash as StableHash
import Compiler.Facts.Gather exposing (Gathered, Mentions, UnitFacts)
import Compiler.Facts.Hashes as Hashes
import Compiler.Facts.Parts as Parts exposing (Index, Name, Part, Stored)
import Compiler.Facts.IndexFile as IndexFile exposing (Asks)
import Compiler.Facts.Rows as Rows
import Compiler.Facts.Shapes as Shapes
import Compiler.Facts.Types as Types
import Compiler.GenerateMlir.Units as Units
import Compiler.GenerateMlir.UnitsRun as UnitsRun
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Registry as Registry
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
    , said : { early : Dict Name Name, late : Dict Name Name }
    , own : Array (Maybe Parts.Offers)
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
            Array.initialize (Registry.size gathered.registry)
                (\specId ->
                    if Registry.has specId gathered.registry then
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
                    if Registry.has specId gathered.registry then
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
        let
            customs : { early : List ( Int, ( Name, Name ) ), late : List ( Int, ( Name, Name ) ) }
            customs =
                Types.hashesOf digests.rows keys gathered.customs
        in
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
            , customs = customs
            , said = { early = Dict.fromList (List.map Tuple.second customs.early), late = Dict.fromList (List.map Tuple.second customs.late) }
            , own =
                Array.initialize (Array.length names)
                    (\specId ->
                        if hasRow specId then
                            Just (offersIn { gathered = gathered, names = names, stringDigests = digests.strings, digests = digests.rows } specId)

                        else
                            Nothing
                    )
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


{-| Tells whether a build chose for every custom type what the build of an index chose: the same types have an entry before the wrappers are erased and after
that, and the same is said of each (`Compiler.Facts.Types.hashesOf`). Then two types that this build holds in different forms were held in different forms by
that build too.
-}
sameForms : { index | types : List ( Name, Name ), layouts : List ( Name, Name ) } -> Whole -> Bool
sameForms index whole =
    index.types == Dict.toList (Dict.fromList whole.types) && index.layouts == Dict.toList (Dict.fromList whole.layouts)


{-| Returns the functions whose declared types leave something open, with a hash of that.
-}
homeTypesIn : Env -> List ( Mono.SpecId, Name )
homeTypesIn env =
    List.filter
        (\( specId, _ ) ->
            case Registry.globalAt specId env.registry of
                Just (Mono.Global _ _) ->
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

-}
type alias Table =
    { rowAt : Dict Int Int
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


{-| Returns the position of a new row that is given with the positions of this file in it.
-}
addRow : Int -> List Int -> List Int -> List Int -> Table -> ( Int, Table )
addRow tag nums ss kids table =
    ( table.rowCount, { table | rows = Row tag nums ss kids :: table.rows, rowCount = table.rowCount + 1 } )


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


closureAt : { env | gathered : Gathered } -> Int -> String
closureAt env uid =
    Maybe.withDefault "" (Dict.get uid env.gathered.closureSymbols)


{-| Adds the hash of what a row says. It does not depend on the file that the row is in.
-}
maybeHash : { env | gathered : Gathered, names : Array ( String, Name ), stringDigests : Array Name, digests : Array Name } -> Maybe Codec.Item -> StableHash.Wide -> StableHash.Wide
maybeHash env =
    Hashes.maybeHash .uids { stringOf = Hashes.digestIn env.stringDigests, rowOf = Hashes.digestIn env.digests, nameOf = \specId -> Tuple.second (nameAt env.names specId), closureOf = closureAt env }



-- ====== A PART ======


{-| Returns the hashes of what others see of a specialization. They follow from its own rows and never from who else refers to it: a build that has not
looked at the others must find the same.

What the choice of the representations sees of it is the type of its node, which is the first type of its row, and what the index has. It has a row there
for one that others use at another type too, which says no more than that type (`Hashes.saysMore`).

Every part that asks for a specialization asks for them, so those of the build's own are made once (`Env.own`).

-}
offersOf : Env -> Mono.SpecId -> Parts.Offers
offersOf env specId =
    case Dict.get specId env.offers of
        Just given ->
            given

        Nothing ->
            case at specId env.own of
                Just made ->
                    made

                Nothing ->
                    offersIn { gathered = env.gathered, names = env.names, stringDigests = env.stringDigests, digests = env.digests } specId


{-| Makes the hashes of `offersOf` from the rows of the specialization.
-}
offersIn : { gathered : Gathered, names : Array ( String, Name ), stringDigests : Array Name, digests : Array Name } -> Mono.SpecId -> Parts.Offers
offersIn env specId =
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
    { source = StableHash.initW |> nodeType |> maybeHash env (at specId gathered.adds |> Hashes.saysMore) |> StableHash.finishW
    , inline = StableHash.initW |> maybeHash env (at specId gathered.inline) |> StableHash.finishW
    , optimize = StableHash.initW |> maybeHash env (at specId gathered.optimize) |> StableHash.finishW
    , emit = StableHash.initW |> maybeHash env (at specId gathered.emit) |> StableHash.finishW
    }


{-| What a part asks for, with the numbers of this build: types and members as rows of its table, and specializations of other parts. This is for
`asksOf`. `types` has every type at any depth, and `layouts` the custom types whose layout is in a slice of the unit (`layoutsIn`).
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
answersOf : Env -> Asks -> Answers
answersOf env asks =
    let
        answerIn : Dict Name Name -> Name -> ( Name, Name )
        answerIn table key =
            ( key, Maybe.withDefault Types.absent (Dict.get key table) )
    in
    { types = List.map (answerIn env.said.early) asks.types
    , layouts = List.map (answerIn env.said.late) asks.layouts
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
            List.foldl Set.insert referred (Maybe.withDefault [] (Maybe.map .reached unitFacts))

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

        inTypes : Set Int
        inTypes =
            closed env (List.foldl (\m acc -> Set.union m.types acc) Set.empty mentioned) Set.empty

        ( erased, members ) =
            typesAndMembers env inTypes

        -- The types that a `case` tests are among those of the expressions (`Traverse.mapNodeTypesMaybe` visits the paths of a decision tree too), so
        -- this adds none. They are kept apart in the part for `Compiler.Facts.Sound`.
        inTested : Set Int
        inTested =
            closed env allTested inTypes

        allTested : Set Int
        allTested =
            List.foldl (\m acc -> Set.union m.tested acc) Set.empty mentioned

        looked : List Int
        looked =
            if Set.size inTested == Set.size inTypes then
                erased

            else
                Tuple.first (typesAndMembers env inTested)

        byDigest : List Int -> List Int
        byDigest =
            List.sortBy (\row -> Maybe.withDefault ( 0, 0 ) (Array.get row env.digests))

        ( erasures, t4 ) =
            useAll (useRow env) (byDigest erased) t3

        ( tested, t5 ) =
            useAll (useRow env) (byDigest (Set.toList allTested)) t4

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

        -- The rows that the index has too (`segmentOf`), here with the tables of the part.
        ( adds, t6 ) =
            useMaybe env (at specId gathered.adds) t5

        ( graph, t7 ) =
            useMaybe env (at specId gathered.graph) t6

        ( chain, t8 ) =
            useMaybe env (at specId gathered.chain) t7

        sorted : List Mono.SpecId -> List Mono.SpecId
        sorted =
            List.sortBy (\other -> Tuple.first (nameAt env.names other))

        ( before, t9 ) =
            useAll useSpec (sorted (Maybe.withDefault [] (Maybe.map .refs (at specId gathered.mentions)))) t8

        ( inlined, t10 ) =
            useAll useSpec (sorted (refsAt specId gathered.inlineRefs)) t9

        ( final, t11 ) =
            useAll useSpec (sorted (refsAt specId gathered.refs)) t10

        ( stamped, t12 ) =
            useAll useSpec (sorted (Set.toList (Set.fromList (listAt specId gathered.stamped)))) t11

        ( copies, t13 ) =
            useAll useSpec (sorted (Maybe.withDefault [] (Dict.get specId gathered.copies))) t12

        -- Only of one that is there once inlining is done, as the others keep nothing in the program.
        ( called, t14 ) =
            useAll useSpec
                (if isAt specId gathered.inlineRefs then
                    sorted (Set.toList (Set.fromList (listAt specId gathered.called)))

                 else
                    []
                )
                t13
    in
    ( { symbol = symbol
      , source = source
      , inline = inline
      , optimize = optimize
      , closures = closures
      , emit = emit
      , adds = adds
      , graph = graph
      , chain = chain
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
    , t14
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


{-| Adds the types and the members of lambda sets that are in the types `start`, at any depth, and these types themselves, to `there`, a set that was made in this
way too. Those without parts are left out, as nothing is chosen for them.
-}
closed : Env -> Set Int -> Set Int -> Set Int
closed env start there =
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
    Set.foldl go there start


{-| Returns the types of a set of rows, and the members of lambda sets.
-}
typesAndMembers : Env -> Set Int -> ( List Int, List Int )
typesAndMembers env rows =
    Set.toList rows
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
            case Registry.globalAt specId env.registry of
                Just (Mono.Global home _) ->
                    Set.insert (UnitsRun.homeOfUnit home) acc

                _ ->
                    acc
        )
        Set.empty
        specs
        |> Set.toList
        |> List.map (\home -> ( home, Maybe.withDefault "" (Dict.get home env.sections) ))



-- ====== WHAT THE PARTS ASK FOR ======


{-| Returns the names of the specializations of each part, in the order of the index.
-}
namesOf : Env -> List ( Units.UnitId, List Name )
namesOf env =
    List.map (Tuple.mapSecond (List.map (\( _, specId ) -> Tuple.second (nameAt env.names specId)))) (Dict.toList env.members)


{-| Returns what a part asks for as the index holds it. `inIndex` says whether the index of this build has a row of the specialization with a name. One
that it has no row of counts in `lost`, and is left out: no later build can say what changed of it.
-}
placed : (Name -> Bool) -> Asks -> Asks
placed inIndex asks =
    let
        ( early, lostEarly ) =
            List.partition inIndex asks.early

        ( late, lostLate ) =
            List.partition inIndex asks.late
    in
    { asks | early = early, late = late, lost = asks.lost + List.length lostEarly + List.length lostLate }


{-| The tables of an index that are about the whole program (`Parts.Index`), given the members of lambda sets that the parts of the index ask for,
alone or with a fit. The custom types and the erased types are those of this build, whatever the parts ask for. The members are those that are asked for,
each with what it stands for in this build, or with the empty text when it is a lambda: the monomorphizer of a build that reuses its state does not know
the same members as that of a clean build, and of those that a part asks for both say the same.

A type that a part asks for and that no table has is in none of them. It is found when a table comes to have it, as a type of which something else is said
then (`Compiler.Facts.Predict`).

-}
programTables : Env -> List Int -> { types : List ( Name, Name ), layouts : List ( Name, Name ), origins : List String, members : List ( Int, Int ), erased : List ( Name, Maybe Name ) }
programTables env asked =
    let
        members : List Int
        members =
            Set.toList (Set.fromList asked)

        standsFor : Int -> String
        standsFor hash =
            Maybe.withDefault "" (Dict.get hash env.origins)

        origins : List String
        origins =
            List.foldl (\hash acc -> Set.insert (standsFor hash) acc) Set.empty members |> Set.toList

        originAt : Dict String Int
        originAt =
            Dict.fromList (List.indexedMap (\i text -> ( text, i )) origins)
    in
    { types = Dict.toList (Dict.fromList (List.map Tuple.second env.customs.early))
    , layouts = Dict.toList (Dict.fromList (List.map Tuple.second env.customs.late))
    , origins = origins
    , members = List.map (\hash -> ( hash, Maybe.withDefault 0 (Dict.get (standsFor hash) originAt) )) members
    , erased = env.erased
    }


{-| The members of lambda sets that a part asks for, alone or with a fit.
-}
membersAsked : Asks -> List Int
membersAsked asks =
    asks.members ++ List.map Tuple.first asks.fits


{-| Returns what a part asks for in terms that are the same in every build: custom types by the hashes of their layout keys, members by their hashes, and
specializations by their names.

A type is named by its layout key, as the tables of the compiler have one entry for all the types with one key, and a part may have the type in another
form than the table. A type that is no custom type has nothing chosen for it, and is left out. A member is written by its hash, or no facts are written at
all (`prepare`, `no-hash`). One that is not counts in `lost`.

-}
asksOf : Env -> Asked -> Asks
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



-- ====== THE INDEX ======


{-| What the index takes of a part that the build made: the hash that names its file, the key of its unit, the labels of the parts whose files it
read, and what it asks for (`placed`).
-}
type alias ForIndex a =
    { a | file : String, unit : String, asks : List String, said : Asks }


{-| Makes the index of a build that made every part, given each part in the order of `labels` with what it asks for in the numbers of this build. With it
come two counts for the statistics: `lost` are the asks that have no form that a later build can compare, by which their parts are concerned by every
change, and `absent` the types and layouts that are asked for and that no table of the build has.
-}
indexOf : Env -> StateFiles -> List { a | file : String, unit : String, asks : List String, asked : Asked } -> ( Index, { lost : Int, absent : Int } )
indexOf env files made =
    let
        inIndex : Set Name
        inIndex =
            List.foldl (\( _, names ) acc -> List.foldl Set.insert acc names) Set.empty (namesOf env)

        asks : List Asks
        asks =
            List.map (\part -> asksOf env part.asked) made

        said : List Asks
        said =
            List.map (placed (\name -> Set.member name inIndex)) asks

        index : Index
        index =
            indexWith env files Nothing Dict.empty [] (Dict.toList env.members) (List.map2 (\part one -> { file = part.file, unit = part.unit, asks = part.asks, said = one }) made said)

        known : List ( Name, Name ) -> Set Name
        known table =
            Set.fromList (List.map Tuple.first table)

        absentIn : Set Name -> (Asks -> List Name) -> Int
        absentIn table field =
            List.foldl (\part acc -> List.foldl Set.insert acc (List.filter (\key -> not (Set.member key table)) (field part))) Set.empty asks |> Set.size
    in
    ( index
    , { lost = List.sum (List.map .lost said)
      , absent = absentIn (known index.types) .types + absentIn (known index.layouts) .layouts
      }
    )


{-| Makes an index that has only these parts, for a build that has made a part of the program, and returns with it the rows of each of them as the index
has them (`IndexFile.canonical`). What the index says of the whole program is what this build knows of it, but for the members of lambda sets, of
which it has those that these parts ask for.
-}
pieceOf : Env -> StateFiles -> List ( Units.UnitId, ForIndex a ) -> ( Index, List Parts.Segment )
pieceOf env files made =
    let
        units : List ( Units.UnitId, List ( String, Mono.SpecId ) )
        units =
            List.map (\( unit, _ ) -> ( unit, Maybe.withDefault [] (Dict.get unit env.members) )) made

        said : List IndexFile.Unit
        said =
            List.map2 (\( unit, own ) ( _, part ) -> IndexFile.canonical (segmentUnit env unit own part)) units made
    in
    ( headWith env files Dict.empty (List.concatMap (Tuple.second >> .said >> membersAsked) made) units (List.map Tuple.second made) (List.map IndexFile.encodeUnit said)
    , List.map .segment said
    )


{-| What a build that has made a part of the program takes over from the index of the last build: that index, and the labels of the parts that are not
taken over, because the build made them again or because the program has them no more (`joined`).
-}
type alias Kept =
    { index : Index
    , joined : Set String
    }


{-| Makes the index of the whole program in a build that has made a part of it. `made` are the parts that the build made, and `ready` the segments of these
in the same order, as `pieceOf` made them for the index of these parts alone (`Index.rows`). Every other part of the index
of the last build is taken over (`Kept`): its row, with the sections of the state file as they are now, and its segment as the bytes that it was, with
what the part asks for in it. Nothing of them is made again or read. What the index says of the whole program is what this build knows of it, as in
`pieceOf`.

The index is the one that a build of the whole program writes, byte for byte: the parts are in the order of their units, and the rows of a part say
nothing of another part but names (`Parts.Segment`), so they are the same bytes in every index of a program in which the part is the same.

The result is `Err` when a part that is taken over reads a part that the program has no more, or names a specialization that it has no more, among them
those that it asks for. Only the parts that were made again can have lost one. So the names of the others are read only when one of these is gone.

-}
indexMerged : Env -> StateFiles -> Kept -> List ( Units.UnitId, ForIndex a ) -> List Bytes -> Result String Index
indexMerged env files kept made ready =
    let
        oldLabels : Array String
        oldLabels =
            Array.fromList (List.map .label kept.index.parts)

        old : List ( Parts.PartRow, Bytes )
        old =
            List.map2 Tuple.pair kept.index.parts kept.index.rows

        taken : List ( Units.UnitId, ( Bytes, Parts.PartRow ) )
        taken =
            List.filterMap
                (\( part, rows ) ->
                    if Set.member part.label kept.joined then
                        Nothing

                    else
                        Just ( Units.unitOfLabel part.label, ( rows, part ) )
                )
                old

        own : List ( Units.UnitId, List ( String, Mono.SpecId ) )
        own =
            List.map (\( unit, _ ) -> ( unit, Maybe.withDefault [] (Dict.get unit env.members) )) made

        labelsNow : Set String
        labelsNow =
            Set.fromList (List.map (Tuple.first >> Units.unitLabel) (own ++ List.map (Tuple.mapSecond (\_ -> [])) taken))

        readBy : Parts.PartRow -> List String
        readBy part =
            List.filterMap (\i -> Array.get i oldLabels) part.asks

        -- Every part that a part which is taken over reads is still there.
        reads : Bool
        reads =
            List.all (\( _, ( _, part ) ) -> List.length (readBy part) == List.length part.asks && List.all (\label -> Set.member label labelsNow) (readBy part)) taken

        namesNow : Set Name
        namesNow =
            List.foldl (\( _, specs ) acc -> List.foldl (\( _, specId ) -> Set.insert (Tuple.second (nameAt env.names specId))) acc specs) Set.empty own

        -- The names of the parts that are not taken over which the program has no more, or `Nothing` when the rows of one cannot be read.
        gone : Maybe (Set Name)
        gone =
            List.foldl
                (\( part, rows ) acc ->
                    if Set.member part.label kept.joined then
                        Maybe.map2
                            (\names found -> List.foldl Set.insert found (List.filter (\name -> not (Set.member name namesNow)) names))
                            (IndexFile.ownNamesIn rows)
                            acc

                    else
                        acc
                )
                (Just Set.empty)
                old

        -- The members of lambda sets that the parts which are taken over ask for, or `Nothing` when the segment of one cannot be read.
        askedByTaken : Maybe (List Int)
        askedByTaken =
            List.foldl (\( _, ( rows, _ ) ) acc -> Maybe.map2 (++) (IndexFile.askedMembersIn rows) acc) (Just []) taken

        -- Whether the rows of a part that is taken over name one of these.
        dangles : Set Name -> Bool
        dangles names =
            List.any
                (\( _, ( rows, _ ) ) ->
                    case IndexFile.otherNamesIn rows of
                        Just others ->
                            List.any (\name -> Set.member name names) others

                        Nothing ->
                            True
                )
                taken

        -- What a part that is taken over asks for is in its segment, and is not looked at here.
        all : List ( Units.UnitId, ( List ( String, Mono.SpecId ), { file : String, unit : String, asks : List String, said : Asks } ) )
        all =
            List.sortBy Tuple.first
                (List.map2 (\( unit, specs ) ( _, part ) -> ( unit, ( specs, { file = part.file, unit = part.unit, asks = part.asks, said = part.said } ) )) own made
                    ++ List.map (\( unit, ( _, part ) ) -> ( unit, ( [], { file = part.file, unit = part.unit, asks = readBy part, said = noAsks } ) )) taken
                )
    in
    if not reads then
        Err "kept-unknown"

    else if List.length all /= Set.size (Set.fromList (List.map Tuple.first all)) then
        Err "kept-twice"

    else
        case ( gone, askedByTaken ) of
            ( Just names, Just asked ) ->
                if not (Set.isEmpty names) && dangles names then
                    Err "kept-dangling"

                else
                    Ok
                        (indexWith env
                            files
                            (Just (Dict.fromList (List.map (\( _, ( rows, part ) ) -> ( part.label, ( rows, part ) )) taken)))
                            (Dict.fromList (List.map2 (\( unit, _ ) rows -> ( Units.unitLabel unit, rows )) made ready))
                            asked
                            (List.map (Tuple.mapSecond Tuple.first) all)
                            (List.map (Tuple.second >> Tuple.second) all)
                        )

            _ ->
                Err "kept-unknown"


{-| What an index says of the whole program and not of one part: the number of units of each module, the blocked members, the hash of the open declared
types of each part, the specializations that the program starts from, the types that did not get the ordinary representation with what they got, and the
tables of the custom types and of the types that wrappers are erased of (`Parts.Index`). Types and specializations are here by their hashes, so that the
tables of two indexes can be compared. The table of the members is not here: it has the members that the parts of the index ask for, so that of an
index with some of the parts (`pieceOf`) is not that of the whole program.
-}
type alias IndexTables =
    { buckets : List ( String, Int )
    , blocked : List Int
    , homeTypes : List ( String, Name )
    , roots : List Name
    , erased : List Name
    , nullable : List ( Name, String )
    , tagged : List ( Name, String )
    , types : List ( Name, Name )
    , layouts : List ( Name, Name )
    , erasedTypes : List ( Name, Maybe Name )
    }


{-| Returns what an index says of the whole program.
-}
tablesOf : Index -> IndexTables
tablesOf index =
    let
        digests : { strings : Array Name, rows : Array Name }
        digests =
            Hashes.tableOf index.forms.strings index.forms.rows

        formed : List ( Int, String ) -> List ( Name, String )
        formed =
            List.map (Tuple.mapFirst (Hashes.digestIn digests.rows))
    in
    { buckets = index.buckets
    , blocked = index.blocked
    , homeTypes = index.homeTypes
    , roots = index.roots
    , erased = List.map (Hashes.digestIn digests.rows) index.forms.erased
    , nullable = formed index.forms.nullable
    , tagged = formed index.forms.tagged
    , types = index.types
    , layouts = index.layouts
    , erasedTypes = index.erased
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
        , differs "the custom types" a.types b.types
        , differs "the layouts" a.layouts b.layouts
        , differs "the types that are another one once wrappers are erased" a.erasedTypes b.erasedTypes
        ]
        |> List.head


differs : String -> a -> a -> Maybe String
differs what a b =
    if a == b then
        Nothing

    else
        Just what


{-| Makes an index of these parts, in this order. The segment of a part that is in `kept`, by its label, is the bytes that are there, and its sections of the
state file are those that its row there names; the segment of every other part is that in `ready`, by its label too, or is made from what this build
collected. `asked` are the members of lambda sets that the parts in `kept` ask for.
-}
indexWith :
    Env
    -> StateFiles
    -> Maybe (Dict String ( Bytes, Parts.PartRow ))
    -> Dict String Bytes
    -> List Int
    -> List ( Units.UnitId, List ( String, Mono.SpecId ) )
    -> List (ForIndex a)
    -> Index
indexWith env files kept ready asked units made =
    let
        taken : Dict String ( Bytes, Parts.PartRow )
        taken =
            Maybe.withDefault Dict.empty kept
    in
    headWith env
        files
        (Dict.map (\_ ( _, part ) -> part) taken)
        -- A part that is taken over is in `made` with nothing asked for: what it asks for is in `asked`.
        (asked ++ List.concatMap (.said >> membersAsked) made)
        units
        made
        (List.map2
            (\( unit, own ) part ->
                case Dict.get (Units.unitLabel unit) taken of
                    Just ( rows, _ ) ->
                        rows

                    Nothing ->
                        case Dict.get (Units.unitLabel unit) ready of
                            Just rows ->
                                rows

                            Nothing ->
                                IndexFile.encodeUnit (segmentUnit env unit own part)
            )
            units
            made
        )


{-| Returns what the index has of a part that this build made beside its row: its label, the names of its sections of the state file, the names of the
labels of the parts whose files it read, what it asks for, and the rows of its specializations, which are given in the order of their symbols.
-}
segmentUnit : Env -> Units.UnitId -> List ( String, Mono.SpecId ) -> ForIndex a -> IndexFile.Unit
segmentUnit env unit own part =
    { label = Units.unitLabel unit
    , sections = List.map Tuple.first (sectionsOf env (List.map Tuple.second own))
    , reads = List.map Parts.nameOf part.asks
    , asks = part.said
    , segment = segmentOf env own
    }


{-| A part that asks for nothing.
-}
noAsks : Asks
noAsks =
    { types = [], layouts = [], members = [], fits = [], early = [], late = [], lost = 0 }


{-| Makes an index of these parts, in this order, given the segment of each as bytes. A part that is in `kept`, by its label, has the sections of the state
file, the number of specializations and the hash of the graph part that its row there has. The parts that a part reads are in the order of the names of
their labels, as an index that is read has them (`IndexFile.decodeIndex`). `asked` are the members of lambda sets that the parts ask for
(`programTables`).
-}
headWith :
    Env
    -> StateFiles
    -> Dict String Parts.PartRow
    -> List Int
    -> List ( Units.UnitId, List ( String, Mono.SpecId ) )
    -> List { a | file : String, unit : String, asks : List String }
    -> List Bytes
    -> Index
headWith env files kept asked units made rows =
    let
        gathered : Gathered
        gathered =
            env.gathered

        placeOf : Dict String Int
        placeOf =
            Dict.fromList (List.indexedMap (\i ( unit, _ ) -> ( Units.unitLabel unit, i )) units)

        ( erased, u1 ) =
            formRows env gathered.forms.erased (startTable [])

        ( nullable, u2 ) =
            formRows env gathered.forms.nullable u1

        ( tagged, u3 ) =
            formRows env gathered.forms.tagged u2

        tables : { types : List ( Name, Name ), layouts : List ( Name, Name ), origins : List String, members : List ( Int, Int ), erased : List ( Name, Maybe Name ) }
        tables =
            programTables env asked
    in
    { state = files.state
    , definitions = files.definitions
    , buckets = Dict.toList gathered.plan.buckets
    , blocked = List.filterMap (\member -> Dict.get member gathered.hashes) (Dict.keys gathered.blocked) |> List.sort
    , homeTypes =
        List.foldl
            (\( specId, hash ) ->
                Dict.update (Units.unitLabel (Maybe.withDefault Units.linkUnit (Array.get specId env.unitOf))) (Maybe.withDefault ( 0, 0 ) >> Hashes.plus hash >> Just)
            )
            Dict.empty
            (homeTypesIn env)
            |> Dict.toList
    , roots = List.map (nameAt env.names >> Tuple.second) gathered.roots
    , forms = { strings = List.reverse u3.strings, rows = List.reverse u3.rows, erased = List.map Tuple.first erased, nullable = nullable, tagged = tagged }
    , types = tables.types
    , layouts = tables.layouts
    , origins = tables.origins
    , members = tables.members
    , erased = tables.erased
    , parts =
        List.map3
            (\( unit, own ) part segment ->
                { label = Units.unitLabel unit
                , file = part.file
                , unit = part.unit
                , sections =
                    -- A part that is taken over is in the sections that it was in, and their hashes are those of this build.
                    case Dict.get (Units.unitLabel unit) kept of
                        Just row ->
                            List.map (\( home, _ ) -> ( home, Maybe.withDefault "" (Dict.get home env.sections) )) row.sections

                        Nothing ->
                            sectionsOf env (List.map Tuple.second own)
                , specs =
                    case Dict.get (Units.unitLabel unit) kept of
                        Just row ->
                            row.specs

                        Nothing ->
                            List.length own
                , asks =
                    Dict.fromList (List.map (\label -> ( Parts.nameOf label, label )) part.asks)
                        |> Dict.values
                        |> List.filterMap (\label -> Dict.get label placeOf)
                , graph =
                    case Dict.get (Units.unitLabel unit) kept of
                        Just row ->
                            row.graph

                        Nothing ->
                            Maybe.withDefault "" (IndexFile.graphHash segment)
                }
            )
            units
            made
            rows
    , rows = rows
    }


{-| Makes the rows that the index has of the specializations of a part, which are given in the order of their symbols.

The tables have their entries in the order in which the rows first need them. The `madeAs` items of all are looked at before anything else, so that a
build can read them with the start of the tables alone (`IndexFile.madeIn`).

-}
segmentOf : Env -> List ( String, Mono.SpecId ) -> Parts.Segment
segmentOf env own =
    let
        gathered : Gathered
        gathered =
            env.gathered

        specs : List Mono.SpecId
        specs =
            List.map Tuple.second own

        ( madeItems, t1 ) =
            useAll (\specId -> useMaybe env (at specId env.made)) specs (startTable specs)

        sorted : List Mono.SpecId -> List Mono.SpecId
        sorted =
            List.sortBy (\other -> Tuple.first (nameAt env.names other))

        needsOf : Mono.SpecId -> List Mono.SpecId
        needsOf specId =
            if isAt specId gathered.emit then
                Set.diff
                    (Set.fromList (refsAt specId gathered.inlineRefs ++ listAt specId gathered.called ++ listAt specId gathered.stamped))
                    (Set.fromList (refsAt specId gathered.refs))
                    |> Set.toList

            else
                []

        step : ( Mono.SpecId, Maybe Stored ) -> ( List Parts.SpecRow, Table ) -> ( List Parts.SpecRow, Table )
        step ( specId, madeAs ) ( acc, t2 ) =
            let
                ( home, name ) =
                    case Registry.globalAt specId env.registry of
                        Just (Mono.Global canonical global) ->
                            -- The numbers of the hoisted constants run through the program, so an edit elsewhere changes them.
                            ( UnitsRun.homeOfUnit canonical
                            , if UnitsRun.isHoist env.registry specId then
                                CafHoistRun.hoistPrefix

                              else
                                global
                            )

                        Just (Mono.Accessor field) ->
                            ( "", field )

                        _ ->
                            ( "", "" )

                ( adds, t3 ) =
                    useMaybe env (at specId gathered.adds) t2

                ( graph, t4 ) =
                    useMaybe env (at specId gathered.graph) t3

                ( chain, t5 ) =
                    useMaybe env (at specId gathered.chain) t4

                ( refs, t6 ) =
                    useAll useSpec (sorted (refsAt specId gathered.refs)) t5

                ( needs, t7 ) =
                    useAll useSpec (sorted (needsOf specId)) t6

                -- All of these are among the references and the needs, so the table has them.
                ( edges, t8 ) =
                    if isAt specId gathered.emit then
                        useAll useSpec (refsAt specId gathered.inlineRefs ++ listAt specId gathered.called) t7

                    else
                        ( [], t7 )
            in
            ( { home = home
              , name = name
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

        ( rows, table ) =
            List.foldl step ( [], t1 ) (List.map2 Tuple.pair specs madeItems)
    in
    { names = List.reverse (List.map (\specId -> Tuple.second (nameAt env.names specId)) table.specs)
    , strings = List.reverse table.strings
    , rows = List.reverse table.rows
    , made = { strings = t1.stringCount, rows = t1.rowCount }
    , specs = List.reverse rows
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
