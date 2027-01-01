module Compiler.Facts.Program exposing
    ( Program, Spec, Source, fromIndex, fromOpened
    , Piece, replace
    , specAt, partAt, isFlagged, decidedAt, count, countBefore, nameOf, idOf, globalOf, refsOf, callsOf, edgesOf, asksOf, moduleOfPart
    , Unit, unitAt, asBefore
    , live, loops, fused, fusedBefore, bucketCounts, decided
    , sourceOf, rowsUnder, said, saidOfRow, Answered, answeredDifferently, saidElsewhere, holdersWith, lambdasIn, holdersOf
    , shapeOf, showsOf
    )

{-| The program as the rows of the index describe it, where some parts have been replaced by newer ones. A build that redoes only some parts
solves on this what depends on the whole program (rule 1 in plans/per-module-work-skipping.md): which specializations are in the program, which are in a
cycle of calls, how many units each module has, and what code generation decides for a function with the help of others. Each is solved from
its start, never from what the last build found.

A specialization has a number here. For one of the old index it is its position among the functions of that index. New names get the next ones.

The segments of the old index are opened and not decoded (`IndexFile.open`): what the solves ask of every function is read from the columns, and the rows of
one function are read when it is asked for.

@docs Program, Spec, Source, fromIndex, fromOpened
@docs Piece, replace
@docs specAt, partAt, isFlagged, decidedAt, count, countBefore, nameOf, idOf, globalOf, refsOf, callsOf, edgesOf, asksOf, moduleOfPart
@docs Unit, unitAt, asBefore


# What depends on the whole program

@docs live, loops, fused, fusedBefore, bucketCounts, decided


# What rows say

@docs sourceOf, rowsUnder, said, saidOfRow, Answered, answeredDifferently, saidElsewhere, holdersWith, lambdasIn, holdersOf
@docs shapeOf, showsOf

-}

import Array exposing (Array)
import Bytes.Decode as BD
import Compiler.Config as Config
import Compiler.Core.StableHash as StableHash
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.Facts.Decisions as Decisions
import Compiler.Facts.Hashes as Hashes
import Compiler.Facts.IndexFile as IndexFile exposing (Flag, Opened)
import Compiler.Facts.Load as Load
import Compiler.Facts.Places as P
import Compiler.Facts.Parts as Parts exposing (Index, Name, Part, SpecRow, Stored)
import Compiler.Facts.Rows as Rows
import Compiler.Facts.Shapes as Shapes
import Compiler.GenerateMlir.Units as Units
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Registry as Registry
import Compiler.Monomorphize.Solver.Engine as Engine
import Compiler.Monomorphize.Solver.SpecCodec as Codec exposing (Row(..))
import Data.BitSet as BitSet exposing (BitSet)
import Data.Graph.Cycles as Cycles
import Dict exposing (Dict)
import Set exposing (Set)


{-| The tables of a part, which the rows in it refer to by position. `idAt` gives the number that the program has for a name of the part, for a part of the old
index: each of its rows is read with these numbers, and no name is looked up. The names of a newer part are looked up, and it has no `idAt`.
-}
type alias Source =
    { rowAt : Int -> Maybe Row
    , stringAt : Int -> Maybe String
    , nameAt : Int -> Maybe Name
    , idAt : Maybe (Int -> Maybe Int)
    }


{-| A specialization: the label of its part, its row, and the tables that the row refers to.
-}
type alias Spec =
    { part : String
    , row : SpecRow
    , source : Source
    }


{-| A part of the old index (`Load.Unit`).
-}
type alias Unit =
    Load.Unit


{-| The program. `units` are the parts of the old index and `unitOf` has the position in them of the part of each of its functions, `changed` the
specializations of parts that were replaced, with `Nothing` for one that is gone. `replaced` are the labels of these parts.
-}
type alias Program =
    { units : Array Unit
    , unitOf : Array Int
    , changed : Dict Int (Maybe Spec)
    , replaced : Set String
    , names : Array Name
    , ids : Dict Name Int
    }


{-| Returns the tables of the rows that the index has of a part, or of a part, where the names are looked up.
-}
sourceOf : { a | rows : List Row, strings : List String, names : List Name } -> Source
sourceOf file =
    let
        rows : Array Row
        rows =
            Array.fromList file.rows

        strings : Array String
        strings =
            Array.fromList file.strings

        names : Array Name
        names =
            Array.fromList file.names
    in
    { rowAt = \i -> Array.get i rows
    , stringAt = \i -> Array.get i strings
    , nameAt = \i -> Array.get i names
    , idAt = Nothing
    }


{-| The tables of the segment of a part of the old index.
-}
sourceIn : Unit -> Source
sourceIn unit =
    { rowAt = IndexFile.typeRowAt unit.opened
    , stringAt = IndexFile.stringAt unit.opened
    , nameAt = IndexFile.nameAt unit.opened
    , idAt = Just (numberIn unit)
    }


{-| The number that the program has for a local number of a part of the old index.
-}
numberIn : Unit -> Int -> Maybe Int
numberIn unit local =
    let
        id : Int
        id =
            Load.pidAt unit local
    in
    if id < 0 then
        Nothing

    else
        Just id


{-| The numbers for these local numbers, without those that have none.
-}
numbersIn : Unit -> List Int -> List Int
numbersIn unit locals =
    List.filterMap (numberIn unit) locals


{-| Returns the program that an index describes, or `Nothing` when the segment of a part does not fit.
-}
fromIndex : Index -> Maybe Program
fromIndex index =
    List.foldr (\segment acc -> Maybe.map2 (::) (IndexFile.open segment) acc) (Just []) index.rows
        |> Maybe.map (\opened -> fromOpened (List.map2 (\part segment -> ( part.label, segment )) index.parts opened))


{-| Returns the program that the segments of an index describe, given in the order of its parts, each with the label of its part.
-}
fromOpened : List ( String, Opened ) -> Program
fromOpened segments =
    let
        names : List Name
        names =
            List.concatMap (\( _, opened ) -> IndexFile.ownNamesOf opened) segments

        ids : Dict Name Int
        ids =
            Dict.fromList (List.indexedMap (\i name -> ( name, i )) names)

        ( units, _ ) =
            List.foldl
                (\( label, opened ) ( acc, first ) ->
                    ( Array.push
                        { label = label
                        , opened = opened
                        , first = first
                        , others = Array.fromList (List.map (\name -> Maybe.withDefault -1 (Dict.get name ids)) (IndexFile.otherNamesOf opened))
                        }
                        acc
                    , first + IndexFile.countOf opened
                    )
                )
                ( Array.empty, 0 )
                segments
    in
    { units = units
    , unitOf = Array.fromList (List.concat (List.indexedMap (\i ( _, opened ) -> List.repeat (IndexFile.countOf opened) i) segments))
    , changed = Dict.empty
    , replaced = Set.empty
    , names = Array.fromList names
    , ids = ids
    }


{-| New facts of some parts: an index that has these parts, the rows that it has of them, read, by their labels, and their files.
-}
type alias Piece =
    { index : Index
    , segments : Dict String Parts.Segment
    , parts : List Part
    }


{-| Puts new parts in place of those with the given labels. One that the piece does not have is gone.
-}
replace : List String -> Piece -> Program -> Program
replace labels piece program =
    let
        asked : Set String
        asked =
            Set.fromList labels

        -- The rows of the parts that are put in place, each with its part, the tables of that and its position there. The last comes first.
        own : List ( ( String, Source ), ( Int, SpecRow ) )
        own =
            List.foldl
                (\part acc ->
                    case ( Set.member part.label asked, Dict.get part.label piece.segments ) of
                        ( True, Just segment ) ->
                            let
                                source : Source
                                source =
                                    sourceOf segment
                            in
                            List.foldl (\row specs -> ( ( part.label, source ), row ) :: specs) acc (List.indexedMap Tuple.pair segment.specs)

                        _ ->
                            acc
                )
                []
                piece.index.parts

        named : Source -> Int -> Program -> Program
        named source i p =
            case source.nameAt i of
                Just name ->
                    if Dict.member name p.ids then
                        p

                    else
                        { p | ids = Dict.insert name (Array.length p.names) p.ids, names = Array.push name p.names }

                Nothing ->
                    p

        gone : Program
        gone =
            Array.foldl
                (\unit acc ->
                    if Set.member unit.label asked then
                        List.foldl
                            (\id changed ->
                                if Dict.member id changed then
                                    changed

                                else
                                    Dict.insert id Nothing changed
                            )
                            acc
                            (List.range unit.first (unit.first + IndexFile.countOf unit.opened - 1))

                    else
                        acc
                )
                program.changed
                program.units
                |> (\changed -> { program | changed = changed, replaced = Set.union asked program.replaced })

        add : ( ( String, Source ), ( Int, SpecRow ) ) -> Program -> Program
        add ( ( label, source ), ( i, row ) ) p0 =
            let
                p1 : Program
                p1 =
                    List.foldl (named source) p0 (i :: row.refs ++ row.needs ++ specsIn row.graph ++ specsIn row.chain)
            in
            case source.nameAt i |> Maybe.andThen (\name -> Dict.get name p1.ids) of
                Just id ->
                    { p1 | changed = Dict.insert id (Just { part = label, row = row, source = source }) p1.changed }

                Nothing ->
                    p1
    in
    List.foldl add gone own


specsIn : Maybe Stored -> List Int
specsIn item =
    Maybe.withDefault [] (Maybe.map .specs item)


{-| Where a specialization is: at a position of a part of the old index, in a part that was put in place, or in no part.
-}
type Place
    = Old Unit Int
    | New Spec
    | Gone


placeOf : Program -> Int -> Place
placeOf program id =
    case Dict.get id program.changed of
        Just (Just spec) ->
            New spec

        Just Nothing ->
            Gone

        Nothing ->
            case unitAt program id of
                Just ( unit, i ) ->
                    Old unit i

                Nothing ->
                    Gone


{-| Returns the part of the old index that a specialization is in, whatever was put in place of it since, and its position there. `Nothing` for one that the
old index does not have.
-}
unitAt : Program -> Int -> Maybe ( Unit, Int )
unitAt program id =
    case Array.get id program.unitOf of
        Just part ->
            Maybe.map (\unit -> ( unit, id - unit.first )) (Array.get part program.units)

        Nothing ->
            Nothing


{-| Returns the program as the old index describes it, whatever was put in place since. The names that were new since keep their numbers.
-}
asBefore : Program -> Program
asBefore program =
    { program | changed = Dict.empty, replaced = Set.empty }


{-| Returns a specialization, if the program has it.
-}
specAt : Program -> Int -> Maybe Spec
specAt program id =
    case placeOf program id of
        New spec ->
            Just spec

        Old unit i ->
            Maybe.map (\row -> { part = unit.label, row = row, source = sourceIn unit }) (IndexFile.specAt unit.opened i)

        Gone ->
            Nothing


{-| Returns the label of the part of a specialization, if the program has it.
-}
partAt : Program -> Int -> Maybe String
partAt program id =
    case placeOf program id of
        New spec ->
            Just spec.part

        Old unit _ ->
            Just unit.label

        Gone ->
            Nothing


{-| Tells whether this is said of a specialization, if the program has it.
-}
isFlagged : Flag -> Program -> Int -> Maybe Bool
isFlagged flag program id =
    case placeOf program id of
        New { row } ->
            Just
                (case flag of
                    IndexFile.Live ->
                        row.live

                    IndexFile.Made ->
                        row.made

                    IndexFile.Loops ->
                        row.loops

                    IndexFile.Counts ->
                        row.counts
                )

        Old unit i ->
            Just (IndexFile.isFlagged flag unit.opened i)

        Gone ->
            Nothing


{-| Returns the hash of what code generation decided for a specialization with the help of others, if it decided anything.
-}
decidedAt : Program -> Int -> Maybe Name
decidedAt program id =
    case placeOf program id of
        New { row } ->
            row.decided

        Old unit i ->
            IndexFile.decidedAt unit.opened i

        Gone ->
            Nothing


{-| Returns how many specializations the old index has. Their numbers are those below it.
-}
countBefore : Program -> Int
countBefore program =
    Array.length program.unitOf


{-| Returns how many numbers are given out. All are below it.
-}
count : Program -> Int
count program =
    Array.length program.names


{-| Returns the name with a number.
-}
nameOf : Program -> Int -> Name
nameOf program id =
    Hashes.digestIn program.names id


{-| Returns the number of a name.
-}
idOf : Program -> Name -> Maybe Int
idOf program name =
    Dict.get name program.ids


idsOf : Program -> Spec -> List Int -> List Int
idsOf program spec positions =
    List.filterMap (idAt program spec.source) positions


{-| Returns the number that the program has for the name at a position in the tables of a part.
-}
idAt : Program -> Source -> Int -> Maybe Int
idAt program source i =
    case source.idAt of
        Just numberOf ->
            numberOf i

        Nothing ->
            source.nameAt i |> Maybe.andThen (idOf program)


{-| Returns the specializations that one keeps in the program.
-}
refsOf : Program -> Spec -> List Int
refsOf program spec =
    idsOf program spec (spec.row.refs ++ spec.row.needs)


{-| Returns the specializations that one calls when the inliner runs.
-}
callsOf : Program -> Spec -> List Int
callsOf program spec =
    idsOf program spec (specsIn spec.row.graph)


{-| Returns the specializations that one refers to once inlining is done, with those that it keeps in the program then through the lambdas it calls
(`Parts.SpecRow.edges`).
-}
edgesOf : Program -> Spec -> List Int
edgesOf program spec =
    idsOf program spec spec.row.edges


{-| Returns the specializations that code generation asks for when it decides for one.
-}
asksOf : Program -> Spec -> List Int
asksOf program spec =
    idsOf program spec (specsIn spec.row.chain)


{-| Returns the module in the label of a part, or an empty text for one of the pool that belongs to no module.
-}
moduleOfPart : String -> String
moduleOfPart label =
    case List.reverse (String.indexes "#" label) of
        i :: _ ->
            if String.left i label == "synthetic" then
                ""

            else
                String.left i label

        [] ->
            ""



-- ====== THE WHOLE PROGRAM ======


{-| Returns the specializations that the program has when it starts from these, and those of them that no part has facts of.
-}
live : List Int -> Program -> { reached : BitSet, unknown : List Int }
live roots program =
    let
        visit : List Int -> BitSet -> List Int -> { reached : BitSet, unknown : List Int }
        visit todo reached unknown =
            case todo of
                [] ->
                    { reached = reached, unknown = unknown }

                id :: rest ->
                    if BitSet.member id reached then
                        visit rest reached unknown

                    else
                        case placeOf program id of
                            Old unit i ->
                                visit
                                    (pushNumbers unit (IndexFile.needsAt unit.opened i) (pushNumbers unit (IndexFile.refsAt unit.opened i) rest))
                                    (BitSet.insertGrowing id reached)
                                    unknown

                            New spec ->
                                visit (List.foldl (::) rest (refsOf program spec)) (BitSet.insertGrowing id reached) unknown

                            Gone ->
                                visit rest (BitSet.insertGrowing id reached) (id :: unknown)
    in
    visit roots (BitSet.emptyWithSize (count program)) []


{-| Puts the numbers for these local numbers of a part before others.
-}
pushNumbers : Unit -> List Int -> List Int -> List Int
pushNumbers unit locals acc =
    case locals of
        [] ->
            acc

        local :: rest ->
            case numberIn unit local of
                Just id ->
                    pushNumbers unit rest (id :: acc)

                Nothing ->
                    pushNumbers unit rest acc


{-| Returns the specializations in a cycle of calls when the inliner runs (`Compiler.MonoOpt.InlineRun.recursiveSpecs`).
-}
loops : Program -> BitSet
loops program =
    cyclesIn (count program)
        (\id ->
            case placeOf program id of
                Old unit i ->
                    Maybe.map (numbersIn unit) (IndexFile.callsAt unit.opened i)

                New spec ->
                    if spec.row.graph /= Nothing then
                        Just (callsOf program spec)

                    else
                        Nothing

                Gone ->
                    Nothing
        )


{-| Returns the specializations of the final program that are in a cycle of what they refer to once inlining is done (`edgesOf`). Code generation copies the body
of none of these into another function (`Compiler.MonoOpt.InlineRun.copyableBodies`).
-}
fused : Program -> BitSet
fused program =
    cyclesIn (count program)
        (\id ->
            case placeOf program id of
                Old unit i ->
                    edgesIn unit i

                New spec ->
                    if spec.row.live then
                        Just (edgesOf program spec)

                    else
                        Nothing

                Gone ->
                    Nothing
        )


edgesIn : Unit -> Int -> Maybe (List Int)
edgesIn unit i =
    if IndexFile.isFlagged IndexFile.Live unit.opened i then
        Just (numbersIn unit (IndexFile.linksAt unit.opened i))

    else
        Nothing


{-| Returns what `fused` returned for the program as the last build left it, whatever was put in place since.
-}
fusedBefore : Program -> BitSet
fusedBefore program =
    cyclesIn (countBefore program) (\id -> unitAt program id |> Maybe.andThen (\( unit, i ) -> edgesIn unit i))


{-| Returns the numbers that are in a cycle, given for each number below `size` what it leads to, or `Nothing` for one that is no node. An edge
to one that is no node does not count.
-}
cyclesIn : Int -> (Int -> Maybe (List Int)) -> BitSet
cyclesIn size edgesAt =
    -- One that is no node leads nowhere, so no cycle goes through it.
    Cycles.cycles (Array.initialize size (\id -> Maybe.withDefault [] (edgesAt id)))


{-| Returns the number of units of each module, given the specializations that the program has.
-}
bucketCounts : BitSet -> Program -> Dict String Int
bucketCounts reached program =
    let
        step : Int -> Dict String Int -> Dict String Int
        step id acc =
            if BitSet.member id reached && isFlagged IndexFile.Counts program id == Just True then
                Dict.update (Maybe.withDefault "" (partAt program id)) (\n -> Just (1 + Maybe.withDefault 0 n)) acc

            else
                acc
    in
    List.foldl step Dict.empty (List.range 0 (count program - 1))
        |> Dict.foldl (\part n -> Dict.update (moduleOfPart part) (\old -> Just (n + Maybe.withDefault 0 old))) Dict.empty
        |> Dict.map (\_ n -> Units.bucketCount n)


{-| Returns what code generation decides, as the hash that the index has, for those of the given specializations and of all others whose decision can depend on
them. The result is `Err` when a row cannot be read.

A decision depends on the functions that the row of a function asks for, and on what these ask for in turn. A `$hashed` worker depends on those that
call the function too, so all functions with such rows that are connected are decided together. `asked` are functions that one of the given asks for, or did
before it changed: they are only looked at for this.

-}
decided : Config.EcoConfig -> { starts : List Int, asked : List Int } -> Program -> Result String (Dict Int (Maybe Name))
decided config { starts, asked } program =
    let
        chained : List ( Int, List Int )
        chained =
            List.foldl
                (\id acc ->
                    case placeOf program id of
                        Old unit i ->
                            case IndexFile.asksAt unit.opened i of
                                Just locals ->
                                    ( id, numbersIn unit locals ) :: acc

                                Nothing ->
                                    acc

                        New spec ->
                            if spec.row.chain == Nothing then
                                acc

                            else
                                ( id, asksOf program spec ) :: acc

                        Gone ->
                            acc
                )
                []
                (List.range 0 (count program - 1))

        asks : Dict Int (List Int)
        asks =
            Dict.fromList chained

        askers : Dict Int (List Int)
        askers =
            List.foldl
                (\( id, others ) acc -> List.foldl (\other -> Dict.update other (\old -> Just (id :: Maybe.withDefault [] old))) acc others)
                Dict.empty
                chained

        closure : Dict Int (List Int) -> List Int -> Set Int -> Set Int
        closure edges todo seen =
            case todo of
                [] ->
                    seen

                id :: rest ->
                    if Set.member id seen then
                        closure edges rest seen

                    else
                        closure edges (List.foldl (::) rest (Maybe.withDefault [] (Dict.get id edges))) (Set.insert id seen)

        affected : Set Int
        affected =
            closure askers starts Set.empty

        -- Adds what is connected to functions with `$hashed` rows until there is none left.
        grow : Set Int -> ReadRows -> Result String { read : ReadRows, all : Set Int, linked : Set Int }
        grow piece known =
            chainRows program (List.filter (\id -> not (Dict.member id known.rows)) (Set.toList piece)) known
                |> Result.andThen
                    (\read ->
                        let
                            rows : Dict Int Rows.ChainRow
                            rows =
                                read.rows

                            linked : List Int
                            linked =
                                List.filter (\id -> Maybe.andThen .hashed (Dict.get id rows) /= Nothing) (Set.toList piece)

                            wider : Set Int
                            wider =
                                closure asks (List.concatMap (\id -> Maybe.withDefault [] (Dict.get id askers)) linked ++ Set.toList piece) Set.empty
                        in
                        if Set.size wider == Set.size piece then
                            Ok { read = read, all = piece, linked = Set.fromList linked }

                        else
                            grow wider read
                    )
    in
    grow (closure asks (asked ++ Set.toList affected) Set.empty) { rows = Dict.empty, members = Dict.empty, closures = Dict.empty }
        |> Result.map
            (\piece ->
                let
                    order : Array Int
                    order =
                        Array.fromList (Set.toList piece.all)

                    results : Dict Int (Maybe Rows.Decided)
                    results =
                        decideAll config program order piece.read.rows
                in
                hashesOf program piece.read (Dict.filter (\id _ -> Set.member id affected || Set.member id piece.linked) results)
            )


{-| The chain rows that were read, the members of lambda sets in them, which have their hash for a number, and the numbers that their closures got,
by symbol.
-}
type alias ReadRows =
    { rows : Dict Int Rows.ChainRow
    , members : Dict Int Int
    , closures : Dict String Int
    }


{-| Reads the chain rows of more specializations.
-}
chainRows : Program -> List Int -> ReadRows -> Result String ReadRows
chainRows program ids known =
    let
        -- The rows of the old index and those of each new one have their own tables.
        bySource : List ( ( String, Source ), Bool, List ( Int, Stored ) )
        bySource =
            List.foldl
                (\id acc ->
                    case specAt program id of
                        Just spec ->
                            case spec.row.chain of
                                Just item ->
                                    addTo spec (Set.member spec.part program.replaced) ( id, item ) acc

                                Nothing ->
                                    acc

                        Nothing ->
                            acc
                )
                []
                ids

        addTo : Spec -> Bool -> ( Int, Stored ) -> List ( ( String, Source ), Bool, List ( Int, Stored ) ) -> List ( ( String, Source ), Bool, List ( Int, Stored ) )
        addTo spec isNew item groups =
            case groups of
                [] ->
                    [ ( ( spec.part, spec.source ), isNew, [ item ] ) ]

                (( ( part, source ), new, items ) as group) :: rest ->
                    -- A part has one set of tables at a time: those of the old index, or those of the round that made it last.
                    if new == isNew && part == spec.part then
                        ( ( part, source ), new, item :: items ) :: rest

                    else
                        group :: addTo spec isNew item rest

        read : ( ( String, Source ), Bool, List ( Int, Stored ) ) -> ReadRows -> Result String ReadRows
        read ( ( _, source ), isNew, items ) acc0 =
            readItems program source isNew Rows.chainD items { members = acc0.members, closures = acc0.closures }
                |> Result.map
                    (\( found, numbers ) ->
                        { rows = List.foldl (\( id, row ) -> Dict.insert id row) acc0.rows found, members = numbers.members, closures = numbers.closures }
                    )
    in
    List.foldl (\group -> Result.andThen (read group)) (Ok known) bySource


{-| The numbers that items were read with, so that others can be read with the same.
-}
type alias Numbers =
    { members : Dict Int Int
    , closures : Dict String Int
    }


{-| Reads items of one part (`idAt`).
-}
readItems : Program -> Source -> Bool -> (Codec.Env -> BD.Decoder a) -> List ( Int, Stored ) -> Numbers -> Result String ( List ( Int, a ), Numbers )
readItems program source _ decoder items known =
    let
        rows : List Int
        rows =
            rowsUnder source (List.concatMap (\( _, item ) -> item.rows) items)

        members : Dict Int Int
        members =
            List.foldl
                (\i acc ->
                    case source.rowAt i |> Maybe.andThen Codec.memberHashOf of
                        Just hash ->
                            Dict.insert hash hash acc

                        Nothing ->
                            acc
                )
                known.members
                rows

        -- One that the final program does not have has no symbol.
        closures : Dict String Int
        closures =
            List.foldl
                (\i acc ->
                    case source.stringAt i of
                        Just symbol ->
                            if symbol == "" || Dict.member symbol acc then
                                acc

                            else
                                Dict.insert symbol (Dict.size acc) acc

                        Nothing ->
                            acc
                )
                known.closures
                (List.concatMap (\( _, item ) -> item.lambdas) items)
    in
    Load.readSome
        { count = count program, specOf = \_ -> Nothing, members = members, unfiled = Set.empty, closures = closures, holders = Dict.empty, nextClosure = 1048576, nextVar = 1048576 }
        { rowAt = source.rowAt, stringAt = source.stringAt, specAt = idAt program source }
        rows
        decoder
        items
        |> Result.map (\found -> ( found, { members = members, closures = closures } ))


decideAll : Config.EcoConfig -> Program -> Array Int -> Dict Int Rows.ChainRow -> Dict Int (Maybe Rows.Decided)
decideAll config program order rows =
    -- The rows name specializations by the numbers of the program, so the arrays are as long as that.
    if Array.isEmpty order then
        Dict.empty

    else
        let
            size : Int
            size =
                count program

            -- Also those without a row: a constant can call one of `Basics`.
            looked : Set Int
            looked =
                Set.fromList (Array.toList order)

            all : Array (Maybe Rows.Decided)
            all =
                Decisions.decide config
                    { main = Nothing
                    , globals =
                        Array.initialize size
                            (\id ->
                                if Set.member id looked then
                                    Maybe.withDefault (Mono.Accessor "") (Maybe.map globalOf (specAt program id))

                                else
                                    Mono.Accessor ""
                            )
                    , arities =
                        Array.initialize size
                            (\id ->
                                case arityAt program id of
                                    0 ->
                                        Nothing

                                    n ->
                                        Just (n - 1)
                            )
                    , rows = Array.initialize size (\id -> Dict.get id rows)
                    }
        in
        Array.foldl (\id -> Dict.insert id (Array.get id all |> Maybe.andThen identity)) Dict.empty order


{-| One more than the number of the parameters of a specialization in the final program, or 0 when that does not have it.
-}
arityAt : Program -> Int -> Int
arityAt program id =
    case placeOf program id of
        New { row } ->
            row.arity

        Old unit i ->
            IndexFile.arityAt unit.opened i

        Gone ->
            0


{-| Returns the global of a specialization.
-}
globalOf : Spec -> Mono.Global
globalOf spec =
    case ( String.split ":" spec.row.home, spec.row.name ) of
        ( [ pkg, moduleName ], name ) ->
            case String.split "/" pkg of
                [ author, project ] ->
                    Mono.Global (ModuleName.Canonical ( author, project ) moduleName) name

                _ ->
                    Mono.Global (ModuleName.Canonical Pkg.kernel moduleName) name

        ( _, name ) ->
            Mono.Accessor name


{-| Returns decisions as the hashes that the index has of them.
-}
hashesOf : Program -> ReadRows -> Dict Int (Maybe Rows.Decided) -> Dict Int (Maybe Name)
hashesOf program read results =
    let
        ctx : Codec.Ctx
        ctx =
            Rows.context read.members Registry.emptyRegistry

        made : List ( Int, Rows.Decided )
        made =
            Dict.toList results |> List.filterMap (\( id, choice ) -> Maybe.map (Tuple.pair id) choice)
    in
    List.map2 (\( id, _ ) hash -> ( id, Just hash )) made (hashesOfItems program { members = read.members, closures = read.closures } (List.map (Tuple.second >> Rows.decidedE ctx) made))
        |> List.foldl (\( id, hash ) -> Dict.insert id hash) (Dict.map (\_ _ -> Nothing) results)


{-| Writes items with the numbers of the program, and returns the hash of each, which does not depend on these numbers.
-}
hashesOfItems : Program -> Numbers -> List (Codec.Acc -> Codec.Acc) -> List Name
hashesOfItems program numbers writers =
    let
        ( items, tables ) =
            List.foldl (\write ( acc, t ) -> Codec.encodeWith write t |> Tuple.mapFirst (\item -> item :: acc)) ( [], Codec.emptyTables Engine.disabledMonoKeys ) writers

        digests : { strings : Array Name, rows : Array Name }
        digests =
            Hashes.tableOf (List.reverse tables.strings) (List.reverse tables.rows)

        symbols : Dict Int String
        symbols =
            Dict.foldl (\symbol uid -> Dict.insert uid symbol) Dict.empty numbers.closures

        links : Hashes.Links
        links =
            { stringOf = Hashes.digestIn digests.strings, rowOf = Hashes.digestIn digests.rows, nameOf = nameOf program, closureOf = \uid -> Maybe.withDefault "" (Dict.get uid symbols) }
    in
    List.foldl (\item acc -> StableHash.finishW (Hashes.maybeHash .uids links (Just item) StableHash.initW) :: acc) [] items



-- ====== ROWS ======


{-| Returns these rows and all that they are made of, in order.
-}
rowsUnder : Source -> List Int -> List Int
rowsUnder source starts =
    let
        visit : Int -> Set Int -> Set Int
        visit i seen =
            if Set.member i seen then
                seen

            else
                case source.rowAt i of
                    Just (Row _ _ _ kids) ->
                        List.foldl visit (Set.insert i seen) kids

                    Nothing ->
                        seen
    in
    Set.toList (List.foldl visit Set.empty starts)


{-| Returns a hash of what each item says, which is the same for two items of different files that say the same.
-}
said : Source -> List (Maybe Stored) -> List Name
said source items =
    let
        textAt : Int -> Name
        textAt i =
            StableHash.finishW (StableHash.stringW (Maybe.withDefault "" (source.stringAt i)) StableHash.initW)

        digests : Dict Int Name
        digests =
            List.foldl
                (\i acc ->
                    case source.rowAt i of
                        Just row ->
                            Dict.insert i (Hashes.digestWith textAt (\k -> Maybe.withDefault ( 0, 0 ) (Dict.get k acc)) row) acc

                        Nothing ->
                            acc
                )
                Dict.empty
                (rowsUnder source (List.concatMap (Maybe.map .rows >> Maybe.withDefault []) items))

        links : Hashes.Links
        links =
            { stringOf = textAt
            , rowOf = \i -> Maybe.withDefault ( 0, 0 ) (Dict.get i digests)
            , nameOf = \i -> Maybe.withDefault ( 0, 0 ) (source.nameAt i)
            , closureOf = \i -> Maybe.withDefault "" (source.stringAt i)
            }
    in
    List.map (\item -> StableHash.finishW (Hashes.maybeHash .lambdas links item StableHash.initW)) items


{-| Returns what a row of the index says, as a hash for each field. A row of the kind `adds` that is there only because another specialization uses this one
at another type does not count, as it says nothing of this one.
-}
saidOfRow : Hashes.Links -> SpecRow -> List ( String, Name )
saidOfRow links row =
    let
        item : Maybe Stored -> Name
        item maybeItem =
            StableHash.finishW (Hashes.maybeHash .lambdas links maybeItem StableHash.initW)

        flags : List Bool -> Name
        flags =
            List.map Rows.flag >> String.concat >> Parts.nameOf

        names : List Int -> Name
        names positions =
            StableHash.finishW (List.foldl (links.nameOf >> StableHash.pairW) StableHash.initW positions)
    in
    [ ( "adds", item (Hashes.saysMore row.adds) )
    , ( "graph", item row.graph )
    , ( "chain", item row.chain )
    , ( "live", flags [ row.live ] )
    , ( "loops", flags [ row.loops ] )
    , ( "made", flags [ row.made, row.counts ] )
    , ( "arity", Parts.nameOf (String.fromInt row.arity) )
    , ( "decided", Maybe.withDefault ( 0, 0 ) row.decided )
    , ( "refs", names row.refs )
    , ( "needs", names row.needs )
    ]


{-| Returns the hashes of the members of lambda sets that an item names itself, and not only in a type.
-}
membersIn : Source -> Maybe Stored -> List Int
membersIn source item =
    List.filterMap (\i -> source.rowAt i |> Maybe.andThen Codec.memberHashOf) (Maybe.withDefault [] (Maybe.map .rows item))


{-| The items of a specialization that answer for members of lambda sets, each with the tables of its file.
-}
type alias Answering =
    { closures : ( Source, Maybe Stored )
    , graph : ( Source, Maybe Stored )
    }


{-| What two versions of a specialization say differently of members of lambda sets, by the hashes of the members.

  - `differ` are the members of which the program as a whole says something else for it.
  - `doubts` are the others of which the two versions do not say the same, each with the entries that only one version has
    (`Compiler.Facts.Rows.Said`, none of them `Whole`). The program says the same of such a member as before when another specialization, one that is the
    same in both programs, has an entry that makes each of these redundant (`Rows.absorbs`).

-}
type alias Answered =
    { differ : List Int
    , doubts : List ( Int, List Rows.Said )
    }


{-| The entries of the rows of a specialization that say something of a member of a lambda set, by the hash of the member and in the order of the rows:
the hash of each entry, and what it is to the whole program.
-}
entriesOf : Program -> Answering -> Numbers -> Result String ( Dict Int (List ( Name, Rows.Said )), Numbers )
entriesOf program items numbers0 =
    let
        one : (Codec.Env -> BD.Decoder row) -> ( Source, Maybe Stored ) -> Numbers -> Result String ( Maybe row, Numbers )
        one decoder ( source, maybeItem ) numbers =
            case maybeItem of
                Just item ->
                    readItems program source True decoder [ ( 0, item ) ] numbers
                        |> Result.map (Tuple.mapFirst (List.head >> Maybe.map Tuple.second))

                Nothing ->
                    Ok ( Nothing, numbers )
    in
    one Rows.closuresD items.closures numbers0
        |> Result.andThen
            (\( closures, numbers1 ) ->
                one Rows.graphD items.graph numbers1
                    |> Result.map
                        (\( graph, numbers2 ) ->
                            let
                                ctx : Codec.Ctx
                                ctx =
                                    Rows.context numbers2.members Registry.emptyRegistry

                                entries : List ( Int, Rows.Said, Codec.Acc -> Codec.Acc )
                                entries =
                                    Rows.answersE ctx closures graph
                            in
                            ( List.foldl (\( member, entry ) -> Dict.update member (\old -> Just (entry :: Maybe.withDefault [] old)))
                                Dict.empty
                                (List.map2 (\( member, said_, _ ) hash -> ( member, ( hash, said_ ) )) entries (hashesOfItems program numbers2 (List.map (\( _, _, write ) -> write) entries)))
                            , numbers2
                            )
                        )
            )


{-| Compares what two versions of a specialization say of members of lambda sets: `a`, and then the second. The second is `Nothing` for a specialization
that is only in one of the two programs. When a row cannot be read, every member that the rows name is one of `differ`.

A member that a row only mentions, such as one in the type of a closure, is in neither list. Two versions that say the same of a member change nothing
for it. Where they do not, each entry that only one of them has is looked at: if one of them is `Rows.Whole` the member is one of `differ`, and else it is
one of `doubts` with these entries.

-}
answeredDifferently : Program -> Answering -> Maybe Answering -> Answered
answeredDifferently program a maybeB =
    let
        -- The entries of the first list that the second has not, each as often as it is there more often.
        onlyIn : List ( Name, Rows.Said ) -> List ( Name, Rows.Said ) -> List Rows.Said
        onlyIn xs ys =
            let
                counted : Dict Name Int
                counted =
                    List.foldl (\( hash, _ ) -> Dict.update hash (\n -> Just (1 + Maybe.withDefault 0 n))) Dict.empty ys
            in
            List.foldl
                (\( hash, said_ ) ( left, acc ) ->
                    case Dict.get hash left of
                        Just n ->
                            if n > 0 then
                                ( Dict.insert hash (n - 1) left, acc )

                            else
                                ( left, said_ :: acc )

                        Nothing ->
                            ( left, said_ :: acc )
                )
                ( counted, [] )
                xs
                |> Tuple.second

        judge : Int -> List ( Name, Rows.Said ) -> List ( Name, Rows.Said ) -> Answered -> Answered
        judge member x y acc =
            if x == y then
                acc

            else
                let
                    only : List Rows.Said
                    only =
                        onlyIn x y ++ onlyIn y x
                in
                if List.isEmpty only then
                    -- The same entries in another order. The tables of the whole program are made in the order of the specializations, not of the entries
                    -- of one, but nothing here proves that for each kind of entry.
                    { acc | differ = member :: acc.differ }

                else if List.member Rows.Whole only then
                    { acc | differ = member :: acc.differ }

                else
                    { acc | doubts = ( member, only ) :: acc.doubts }

        named : Answering -> List Int
        named items =
            List.concatMap (\( source, item ) -> membersIn source item) [ items.closures, items.graph ]
    in
    case
        entriesOf program a { members = Dict.empty, closures = Dict.empty }
            |> Result.andThen
                (\( before, numbers ) ->
                    case maybeB of
                        Just b ->
                            entriesOf program b numbers |> Result.map (\( after, _ ) -> ( before, after ))

                        Nothing ->
                            Ok ( before, Dict.empty )
                )
    of
        Ok ( before, after ) ->
            Dict.merge
                (\member x -> judge member x [])
                judge
                (\member y -> judge member [] y)
                before
                after
                { differ = [], doubts = [] }

        Err _ ->
            { differ = named a ++ Maybe.withDefault [] (Maybe.map named maybeB), doubts = [] }


{-| Returns what the specializations of the given parts say of each of these members, by the hash of the member, as far as it can make an entry of
another specialization redundant (`Rows.absorbs`). The parts are files of the program before, and one that was replaced since is passed over: only a
specialization that is the same in both programs counts. A row that cannot be read says nothing.

The rows of the index are looked at for every specialization of a part that was not replaced, and the row of closures only in the files that are given.

-}
saidElsewhere : Program -> List Part -> Set Int -> Dict Int (List Rows.Said)
saidElsewhere program parts wanted =
    let
        counts : Rows.Said -> Bool
        counts said_ =
            Rows.absorbs said_ said_

        add : Dict Int (List ( Name, Rows.Said )) -> Dict Int (List Rows.Said) -> Dict Int (List Rows.Said)
        add entries acc =
            Dict.foldl
                (\member found d ->
                    if Set.member member wanted then
                        case List.filter counts (List.map Tuple.second found) of
                            [] ->
                                d

                            more ->
                                Dict.update member (\old -> Just (more ++ Maybe.withDefault [] old)) d

                    else
                        d
                )
                acc
                entries

        isWanted : Source -> Int -> Bool
        isWanted source i =
            case source.rowAt i |> Maybe.andThen Codec.memberHashOf of
                Just hash ->
                    Set.member hash wanted

                Nothing ->
                    False

        names : Source -> Maybe Stored -> Bool
        names source maybeItem =
            case maybeItem of
                Just item ->
                    List.any (isWanted source) item.rows

                Nothing ->
                    False

        read : Answering -> Dict Int (List Rows.Said) -> Dict Int (List Rows.Said)
        read items acc =
            case entriesOf program items { members = Dict.empty, closures = Dict.empty } of
                Ok ( entries, _ ) ->
                    add entries acc

                Err _ ->
                    acc

        kept : String -> Bool
        kept label =
            not (Set.member label program.replaced)

        -- The lambdas that the specializations of the parts that stayed hold, from the rows of the index.
        ofIndex : Dict Int (List Rows.Said)
        ofIndex =
            Array.foldl
                (\unit acc ->
                    if kept unit.label then
                        let
                            source : Source
                            source =
                                sourceIn unit
                        in
                        List.foldl (ofFunction unit source) acc (List.range 0 (IndexFile.countOf unit.opened - 1))

                    else
                        acc
                )
                Dict.empty
                program.units

        ofFunction : Unit -> Source -> Int -> Dict Int (List Rows.Said) -> Dict Int (List Rows.Said)
        ofFunction unit source i acc =
            if IndexFile.isFlagged IndexFile.Made unit.opened i || Dict.member (unit.first + i) program.changed then
                acc

            else
                case IndexFile.rowAt IndexFile.Graph unit.opened i of
                    P.Present item ->
                        if names source (Just item) then
                            read { closures = ( source, Nothing ), graph = ( source, Just item ) } acc

                        else
                            acc

                    -- One that cannot be read says nothing.
                    P.Unreadable ->
                        acc

                    P.Absent ->
                        acc

        ofPart : Part -> Dict Int (List Rows.Said) -> Dict Int (List Rows.Said)
        ofPart part acc =
            if kept part.label then
                let
                    source : Source
                    source =
                        sourceOf part
                in
                List.foldl
                    (\rows found ->
                        if names source rows.closures then
                            read { closures = ( source, rows.closures ), graph = ( source, Nothing ) } found

                        else
                            found
                    )
                    acc
                    part.specs

            else
                acc
    in
    if Set.isEmpty wanted then
        Dict.empty

    else
        List.foldl ofPart ofIndex parts


{-| Returns, for each of these members, the labels of the parts that were not replaced in which the row of closures of a specialization says something of
the member, in the order of the parts.
-}
holdersWith : Set Int -> Program -> Dict Int (List String)
holdersWith wanted program =
    let
        add : String -> Int -> Dict Int (List String) -> Dict Int (List String)
        add label member acc =
            if Set.member member wanted then
                Dict.update member
                    (\old ->
                        case old of
                            Just (last :: rest) ->
                                if last == label then
                                    old

                                else
                                    Just (label :: last :: rest)

                            _ ->
                                Just [ label ]
                    )
                    acc

            else
                acc
    in
    if Set.isEmpty wanted then
        Dict.empty

    else
        Array.foldl
            (\unit acc ->
                if Set.member unit.label program.replaced then
                    acc

                else
                    List.foldl
                        (\i found ->
                            if Dict.member (unit.first + i) program.changed then
                                found

                            else
                                List.foldl (add unit.label) found (IndexFile.holdsAt unit.opened i)
                        )
                        acc
                        (List.range 0 (IndexFile.countOf unit.opened - 1))
            )
            Dict.empty
            program.units
            |> Dict.map (\_ labels -> List.reverse labels)


{-| Returns what a call must look like that fits the type of a row, given the types that are erased (`Compiler.Facts.Shapes`).
-}
shapeOf : Shapes.Erased -> Source -> Int -> Shapes.Shape
shapeOf erased source start =
    let
        textAt : Int -> Name
        textAt i =
            StableHash.finishW (StableHash.stringW (Maybe.withDefault "" (source.stringAt i)) StableHash.initW)

        -- For each row its own hash, and what is left when wrappers are erased.
        found : Dict Int { raw : Name, known : ( Shapes.Kind, Name ) }
        found =
            List.foldl
                (\i acc ->
                    case source.rowAt i of
                        Just row ->
                            let
                                raw : Int -> Name
                                raw k =
                                    Maybe.withDefault ( 0, 0 ) (Maybe.map .raw (Dict.get k acc))

                                own : Name
                                own =
                                    Hashes.digestWith textAt raw row

                                rawAt : Int -> Name
                                rawAt k =
                                    if k == i then
                                        own

                                    else
                                        raw k
                            in
                            Dict.insert i { raw = own, known = Shapes.knownWith erased { textAt = textAt, raw = rawAt } (knownIn acc) i row } acc

                        Nothing ->
                            acc
                )
                Dict.empty
                (rowsUnder source [ start ])

        knownIn : Dict Int { raw : Name, known : ( Shapes.Kind, Name ) } -> Int -> ( Shapes.Kind, Name )
        knownIn acc i =
            Maybe.withDefault ( Shapes.Unsure, ( 0, 0 ) ) (Maybe.map .known (Dict.get i acc))
    in
    Shapes.shapeWith source.rowAt (knownIn found) start


{-| Returns for each of these globals what its specializations show of their arity (`Parts.SpecRow.shows`), each number once. A global is written as its
home, a space and its name.
-}
showsOf : Set String -> Program -> Dict String (Set Int)
showsOf globals program =
    let
        names : Set String
        names =
            Set.map (String.split " " >> List.reverse >> List.head >> Maybe.withDefault "") globals

        add : Int -> Dict String (Set Int) -> Dict String (Set Int)
        add id acc =
            case placeOf program id of
                Old unit i ->
                    addOne (IndexFile.showsAt unit.opened i) (\() -> IndexFile.globalNameAt unit.opened i) (\() -> IndexFile.homeAt unit.opened i) acc

                New { row } ->
                    addOne row.shows (\() -> row.name) (\() -> row.home) acc

                Gone ->
                    acc

        addOne : Int -> (() -> String) -> (() -> String) -> Dict String (Set Int) -> Dict String (Set Int)
        addOne shows nameIn homeIn acc =
            if shows == 0 then
                acc

            else
                let
                    name : String
                    name =
                        nameIn ()
                in
                if Set.member name names then
                    let
                        global : String
                        global =
                            homeIn () ++ " " ++ name
                    in
                    if Set.member global globals then
                        Dict.update global (Maybe.withDefault Set.empty >> Set.insert shows >> Just) acc

                    else
                        acc

                else
                    acc
    in
    if Set.isEmpty globals then
        Dict.empty

    else
        List.foldl add Dict.empty (List.range 0 (count program - 1))


{-| Returns the lambdas that a specialization holds before anything is inlined. Their members are hashes.
-}
lambdasIn : Program -> Source -> Maybe Stored -> Result String (List Rows.LambdaRow)
lambdasIn program source maybeItem =
    case maybeItem of
        Just item ->
            readItems program source True Rows.graphD [ ( 0, item ) ] { members = Dict.empty, closures = Dict.empty }
                |> Result.map (Tuple.first >> List.concatMap (Tuple.second >> .lambdas))

        Nothing ->
            Ok []


{-| Returns the specializations that hold one of these lambdas in their own source, by the hash of the lambda's member.
-}
holdersOf : Set Int -> Program -> Result String (Dict Int (List ( Int, Rows.LambdaRow )))
holdersOf wanted program =
    let
        isWanted : Row -> Bool
        isWanted row =
            case Codec.memberHashOf row of
                Just hash ->
                    Set.member hash wanted

                Nothing ->
                    False

        names : Source -> Stored -> Bool
        names source item =
            List.any (\i -> Maybe.withDefault False (Maybe.map isWanted (source.rowAt i))) item.rows

        found : Int -> Source -> Stored -> Result String (Dict Int (List ( Int, Rows.LambdaRow ))) -> Result String (Dict Int (List ( Int, Rows.LambdaRow )))
        found id source item acc =
            if names source item then
                Result.map2 (add id) (lambdasIn program source (Just item)) acc

            else
                acc

        step : Int -> Result String (Dict Int (List ( Int, Rows.LambdaRow ))) -> Result String (Dict Int (List ( Int, Rows.LambdaRow )))
        step id acc =
            case placeOf program id of
                Old unit i ->
                    if IndexFile.isFlagged IndexFile.Made unit.opened i then
                        acc

                    else
                        case IndexFile.rowAt IndexFile.Graph unit.opened i of
                            P.Present item ->
                                found id (sourceIn unit) item acc

                            P.Unreadable ->
                                Err "damaged row"

                            P.Absent ->
                                acc

                New spec ->
                    case ( spec.row.made, spec.row.graph ) of
                        ( False, Just item ) ->
                            found id spec.source item acc

                        _ ->
                            acc

                Gone ->
                    acc

        add : Int -> List Rows.LambdaRow -> Dict Int (List ( Int, Rows.LambdaRow )) -> Dict Int (List ( Int, Rows.LambdaRow ))
        add id lambdas acc =
            List.foldl
                (\lambda d ->
                    if Set.member lambda.member wanted then
                        Dict.update lambda.member (\old -> Just (( id, lambda ) :: Maybe.withDefault [] old)) d

                    else
                        d
                )
                acc
                lambdas
    in
    List.foldl step (Ok Dict.empty) (List.range 0 (count program - 1))
