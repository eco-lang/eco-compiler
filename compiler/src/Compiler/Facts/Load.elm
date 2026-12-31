module Compiler.Facts.Load exposing
    ( Numbers, numbersOf, Given, Tables, rowsOf, readSome, givenOf, codeFacts, readBuilt
    , Beside, Next, beside, addPartBeside, addSpecsBeside, noTables, withClosures, factsBeside
    )

{-| Makes the rows of the specializations (`Compiler.Facts.Rows`) from the facts of an earlier build, with the numbers that this
build has for the names in them.

A row names specializations, members of lambda sets and closures by stable names or their hashes. This build must know each of
them but the closures. A row can name a closure that is not in the final program, for which no name was kept. It gets a number that
no other closure has.

@docs Numbers, numbersOf, Given, Tables, rowsOf, readSome, givenOf, codeFacts, readBuilt


# Beside a part of the program

A build that makes only a part of the program reads the rows of the others here. The earlier build can have had specializations that this
one has not, and a row can name one of those. Such a row is left out and written down in `Tables.damaged`: what it said is not known.

@docs Beside, Next, beside, addPartBeside, addSpecsBeside, noTables, withClosures, factsBeside

-}

import Array exposing (Array)
import Bytes.Decode as BD
import Compiler.Facts.Files exposing (Facts)
import Compiler.Facts.Gather exposing (Gathered)
import Compiler.Facts.GivenRows as GivenRows
import Compiler.Facts.Parts as Parts exposing (Name, Stored)
import Compiler.Facts.Rows as Rows
import Compiler.GenerateMlir.SpecFacts as SpecFacts
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.MonoOpt.RepresentationChoice as RepresentationChoice
import Compiler.Monomorphize.Solver.SpecCodec as Codec exposing (Row, Val(..))
import Dict exposing (Dict)
import Set exposing (Set)


{-| The numbers of a build. `count` is the number of its specializations, `specs` has them by the hash of their symbols, `members` has the
members of lambda sets by their hashes, `closures` the closures by their symbols and `holders` the source lambdas by their
holder names. The numbers from `nextClosure` and `nextVar` on are free.
-}
type alias Numbers =
    { count : Int
    , specs : Dict Name Mono.SpecId
    , members : Dict Int Int
    , closures : Dict String Int
    , holders : Dict String Int
    , nextClosure : Int
    , nextVar : Int
    }


{-| Returns the numbers of the build that collected facts. With them, the facts that it wrote give the rows that it had.
-}
numbersOf : Gathered -> Numbers
numbersOf gathered =
    let
        symbolOf : Int -> Maybe a -> Maybe ( Name, Mono.SpecId )
        symbolOf specId entry =
            Maybe.map (\_ -> ( Parts.nameOf (StableNames.symbolOf gathered.registry specId), specId )) entry

        inverse : Dict comparable String -> Dict String comparable
        inverse =
            Dict.foldl (\k v acc -> Dict.insert v k acc) Dict.empty
    in
    { count = Array.length gathered.registry.reverseMapping
    , specs = Dict.fromList (List.filterMap identity (Array.toList (Array.indexedMap symbolOf gathered.registry.reverseMapping)))
    , members = Dict.foldl (\member hash acc -> Dict.insert hash member acc) Dict.empty gathered.hashes
    , closures = inverse gathered.closureSymbols
    , holders = inverse gathered.registry.lambdaPlaces
    , nextClosure = 1 + Maybe.withDefault 0 (List.maximum (Dict.keys gathered.closureSymbols))
    , nextVar = 1048576
    }


{-| The rows of all specializations, by SpecId. `source` has the facts for the choice of the representations and the home types,
`rows` those of the steps up to code generation, `stamps` what the `List` functions were stamped with, and `emit` and `chain`
the rows of code generation. `edges` has what each node refers to after the inliner, with what it keeps in the program then through the lambdas it
calls, as the graph of a whole program has it in `callEdges` when code is generated (`Prune.pruneAfterInline`): a function in a cycle of these is not
copied (`InlineRun.copyableBodies`). The references of the final nodes are not these: a final node does not refer to the home of a lambda that it calls
through a closure. `arities` has the number of the parameters of each in the final program. `sources` has all that the choice of the representations takes from each node, where `source` has only what the choice is made from.
Of a specialization whose part was not read, `sources`, `emit` and the rows of the steps that are no rows of the index have nothing, `stamps` has only
what its `chain` row has, and `rows.arities` has no closures.
-}
type alias Given =
    { source : { nodes : Array (Maybe RepresentationChoice.Facts), homeTypes : Dict Int Mono.HomeType, incomplete : Set Int }
    , sources : Array (Maybe RepresentationChoice.Facts)
    , rows : GivenRows.Rows
    , stamps : Dict Mono.SpecId Mono.CallbackStamp
    , emit : Array (Maybe Rows.EmitRow)
    , chain : Array (Maybe Rows.ChainRow)
    , edges : Array (Maybe (List Mono.SpecId))
    , arities : Array (Maybe Int)
    }


{-| What is needed to read the items of one file.
-}
type alias File =
    { rowAt : Int -> Maybe Row
    , valAt : Int -> Maybe Val
    , strings : Array String
    , specAt : Int -> Maybe Mono.SpecId
    , numbers : Numbers
    }


{-| The numbers that are given out next: to a closure that has no name, and to a type variable.
-}
type alias Next =
    { closure : Int
    , var : Int
    }


type alias Table a =
    Dict Mono.SpecId a


{-| The rows as they were read, by SpecId. `adds`, `graph`, `chain`, `refs`, `needs`, `edges`, `holds`, `shows` and `arity` come from the index, the
others from the parts. `follows` has for a specialization whose rows were read the specializations that its rows of the inliner and of code generation
name: whoever copies its body asks for these next. `edges` has for a specialization of the final program what `Parts.SpecRow.edges` has, `holds` the members of lambda sets that its row
of closures says something of, `shows` what global optimization sees of its arity, and `arity` the number of its parameters in the final program. `damaged` has the
specializations of which a row could not be read, with the reason, and is empty unless the rows were read beside a part of the program. `offers` has
the hashes of what others see of a specialization, `copies` those whose bodies the inliner copied into it, `inlined` those that its node refers to
after the inliner, and `called` those that it keeps in the program then through the lambdas it calls. `refs` are the specializations that the final node refers to, and `needs` the others that it keeps in the program.
-}
type alias Tables =
    { damaged : Dict Mono.SpecId String
    , offers : Table Parts.Offers
    , copies : Table (List Mono.SpecId)
    , inlined : Table (List Mono.SpecId)
    , called : Table (List Mono.SpecId)
    , needs : Table (List Mono.SpecId)
    , source : Table Rows.SourceRow
    , inline : Table Rows.InlineRow
    , optimize : Table Rows.OptimizeRow
    , closures : Table Rows.ClosuresRow
    , emit : Table Rows.EmitRow
    , adds : Table Rows.SourceRow
    , graph : Table Rows.GraphRow
    , chain : Table Rows.ChainRow
    , refs : Table (List Mono.SpecId)
    , edges : Table (List Mono.SpecId)
    , holds : Table (List Int)
    , follows : Table (List Mono.SpecId)
    , shows : Table (Result String Int)
    , arity : Table Int
    }


{-| Reads the rows, or says what is wrong with the facts.
-}
rowsOf : Numbers -> Facts -> Result String Tables
rowsOf numbers facts =
    let
        start : Result String ( Tables, Next )
        start =
            Ok ( noTables, { closure = numbers.nextClosure, var = numbers.nextVar } )
    in
    List.foldl (\part -> addPart Strict (fileOf numbers part.rows part.strings part.names) part) start facts.parts
        |> (\read ->
                List.foldl
                    (\rows ->
                        Result.andThen
                            (\acc ->
                                case Parts.decodeSegment rows of
                                    Just segment ->
                                        addSegment Strict (fileOf numbers segment.rows segment.strings segment.names) segment (Ok acc)

                                    Nothing ->
                                        Err "the rows of a part in the index cannot be read"
                            )
                    )
                    read
                    facts.index.rows
           )
        |> Result.map Tuple.first


{-| No rows.
-}
noTables : Tables
noTables =
    { damaged = Dict.empty, offers = Dict.empty, copies = Dict.empty, inlined = Dict.empty, called = Dict.empty, needs = Dict.empty, source = Dict.empty, inline = Dict.empty, optimize = Dict.empty, closures = Dict.empty, emit = Dict.empty, adds = Dict.empty, graph = Dict.empty, chain = Dict.empty, refs = Dict.empty, edges = Dict.empty, holds = Dict.empty, follows = Dict.empty, shows = Dict.empty, arity = Dict.empty }


{-| Whether every row must be readable.
-}
type Reading
    = Strict
    | Tolerant



-- ====== BESIDE A PART OF THE PROGRAM ======


{-| What a build that makes a part of the program starts from, of the index of the earlier build.

  - `numbers` are the numbers of this build: those of the monomorphizer, and after them one for each specialization that a later step of the
    earlier build made and the monomorphizer of this build has not. `given` is where these begin.
  - `made` has what the registry of the earlier build said of each of these.
  - `rows` are the specializations of the index by their numbers here, each with the label of its part. One that this build has no number for is not in it.
  - `tables` has the rows of the index, and `next` the numbers that are free after reading them.

-}
type alias Beside =
    { numbers : Numbers
    , given : Int
    , made : List ( Mono.SpecId, Rows.MadeRow )
    , rows : Dict Mono.SpecId ( String, Parts.SpecRow )
    , tables : Tables
    , next : Next
    }


{-| Reads the index of the earlier build for the graph that the monomorphizer of this build returned, given its parts with the rows of each. The numbers
of closures are those of that graph and go on from its `nextLambdaIndex`.
-}
beside : Mono.MonoGraph -> List ( Parts.PartRow, Parts.Segment ) -> Beside
beside (Mono.MonoGraph g) parts =
    let
        given : Int
        given =
            Array.length g.registry.reverseMapping

        inverse : Dict comparable String -> Dict String comparable
        inverse =
            Dict.foldl (\k v acc -> Dict.insert v k acc) Dict.empty

        numbers0 : Numbers
        numbers0 =
            { count = given
            , specs =
                Array.foldl
                    (\entry ( specId, acc ) ->
                        ( specId + 1
                        , case entry of
                            Just _ ->
                                Dict.insert (Parts.nameOf (StableNames.symbolOf g.registry specId)) specId acc

                            Nothing ->
                                acc
                        )
                    )
                    ( 0, Dict.empty )
                    g.registry.reverseMapping
                    |> Tuple.second
            , members = Dict.foldl (\member hash acc -> Dict.insert hash member acc) Dict.empty g.lssMemberHashes
            , closures = Dict.empty
            , holders = inverse g.registry.lambdaPlaces
            , nextClosure = g.nextLambdaIndex
            , nextVar = 1048576
            }
                |> withClosures
                    (List.foldl
                        (\( _, segment ) acc ->
                            List.foldl Set.insert acc (closureSymbols segment.strings (List.concatMap (\spec -> List.filterMap identity [ spec.adds, spec.graph, spec.chain, spec.madeAs ]) segment.specs))
                        )
                        Set.empty
                        parts
                        |> Set.toList
                    )

        -- The specializations that a later step made, which get a number here unless the monomorphizer has made one of that name.
        ( made, numbers, next0 ) =
            List.foldl
                (\( _, segment ) start ->
                    if List.all (\spec -> spec.madeAs == Nothing) segment.specs then
                        start

                    else
                        let
                            file0 : File
                            file0 =
                                fileOf numbers0 (List.take segment.made.rows segment.rows) (List.take segment.made.strings segment.strings) segment.names
                        in
                        List.foldl
                            (\( name, spec ) (( acc, n, free ) as same) ->
                                case spec.madeAs of
                                    Just item ->
                                        if Dict.member name n.specs then
                                            same

                                        else
                                            case readItem file0 free Rows.madeD item of
                                                Ok ( row, next1 ) ->
                                                    ( ( n.count, row ) :: acc, { n | count = n.count + 1, specs = Dict.insert name n.count n.specs }, next1 )

                                                Err _ ->
                                                    same

                                    Nothing ->
                                        same
                            )
                            start
                            (List.map2 Tuple.pair segment.names segment.specs)
                )
                ( [], numbers0, { closure = numbers0.nextClosure, var = numbers0.nextVar } )
                parts

        ( tables, next ) =
            List.foldl
                (\( _, segment ) acc -> addSegment Tolerant (fileOf numbers segment.rows segment.strings segment.names) segment acc)
                (Ok ( noTables, next0 ))
                parts
                |> Result.withDefault ( noTables, next0 )
    in
    { numbers = numbers
    , given = given
    , made = List.reverse made
    , rows =
        List.foldl
            (\( part, segment ) found ->
                List.foldl
                    (\( name, spec ) acc ->
                        case Dict.get name numbers.specs of
                            Just specId ->
                                Dict.insert specId ( part.label, spec ) acc

                            Nothing ->
                                acc
                    )
                    found
                    (List.map2 Tuple.pair segment.names segment.specs)
            )
            Dict.empty
            parts
    , tables = tables
    , next = next
    }


{-| Returns the symbols of the closures that these items of a file name. One that is not in the final program has an empty name and is not among them.
-}
closureSymbols : List String -> List Stored -> List String
closureSymbols strings items =
    let
        texts : Array String
        texts =
            Array.fromList strings
    in
    List.foldl
        (\item acc -> List.foldl (\i -> Set.insert (Maybe.withDefault "" (Array.get i texts))) acc item.lambdas)
        Set.empty
        items
        |> Set.remove ""
        |> Set.toList


{-| Gives each of these closures a number, by its symbol, if it has none yet.
-}
withClosures : List String -> Numbers -> Numbers
withClosures symbols numbers =
    List.foldl
        (\symbol n ->
            if Dict.member symbol n.closures then
                n

            else
                { n | closures = Dict.insert symbol n.nextClosure n.closures, nextClosure = n.nextClosure + 1 }
        )
        numbers
        symbols


{-| Adds the rows of a part of the earlier build to `tables`, and returns the numbers with those of the closures that the part names. The numbers that `next`
gives out must not be below `nextClosure` of the result.
-}
addPartBeside : Parts.Part -> ( Numbers, Tables, Next ) -> ( Numbers, Tables, Next )
addPartBeside part ( numbers0, tables, next0 ) =
    let
        numbers : Numbers
        numbers =
            withClosures
                (closureSymbols part.strings (List.concatMap (\spec -> List.filterMap identity [ spec.source, spec.inline, spec.optimize, spec.closures, spec.emit ]) part.specs))
                numbers0

        next : Next
        next =
            { next0 | closure = max next0.closure numbers.nextClosure }
    in
    case addPart Tolerant (fileOf numbers part.rows part.strings part.names) part (Ok ( tables, next )) of
        Ok ( tables1, next1 ) ->
            ( { numbers | nextClosure = max numbers.nextClosure next1.closure }, tables1, next1 )

        Err _ ->
            ( numbers, tables, next )


{-| Does what `addPartBeside` does for some specializations of the part only: those at the positions `wanted` among its specializations. Only the types that
their rows are made of are read.
-}
addSpecsBeside : Parts.Part -> Set Int -> ( Numbers, Tables, Next ) -> ( Numbers, Tables, Next )
addSpecsBeside part wanted ( numbers0, tables, next0 ) =
    let
        specs : List ( Int, Parts.SpecRows )
        specs =
            List.filter (\( i, _ ) -> Set.member i wanted) (List.indexedMap Tuple.pair part.specs)

        items : List Stored
        items =
            List.concatMap (\( _, spec ) -> List.filterMap identity [ spec.source, spec.inline, spec.optimize, spec.closures, spec.emit ]) specs

        numbers : Numbers
        numbers =
            withClosures (closureSymbols part.strings items) numbers0

        next : Next
        next =
            { next0 | closure = max next0.closure numbers.nextClosure }
    in
    case addSpecs Tolerant (fileOfSome numbers part.rows part.strings part.names (List.concatMap .rows items)) specs (Ok ( tables, next )) of
        Ok ( tables1, next1 ) ->
            ( { numbers | nextClosure = max numbers.nextClosure next1.closure }, tables1, next1 )

        Err _ ->
            ( numbers, tables, next )


{-| Returns the facts for code generation of the specializations that are not the build's own, from their rows. The closures in their nodes are not
known, and are not asked for: the names of those that a row names are in the numbers (`Numbers.closures`).
-}
factsBeside : Given -> (Mono.SpecId -> Bool) -> Array (Maybe SpecFacts.Facts) -> Array (Maybe SpecFacts.Facts)
factsBeside loaded isOwn own =
    let
        at : Int -> Array (Maybe a) -> Maybe a
        at specId =
            Array.get specId >> Maybe.andThen identity
    in
    Array.initialize (max (Array.length own) (Array.length loaded.emit))
        (\specId ->
            if isOwn specId then
                at specId own

            else
                Maybe.map (\row -> Rows.factsFrom row (at specId loaded.chain) []) (at specId loaded.emit)
        )


{-| Arranges the rows as the steps read them. `count` is the number of specializations of the build, and `scope` says which of them the rows
are of.
-}
givenOf : GivenRows.Scope -> Int -> Tables -> Given
givenOf scope count rows =
    let
        all : Table a -> (a -> b) -> Array (Maybe b)
        all table f =
            Array.initialize count (\specId -> Maybe.map f (Dict.get specId table))
    in
    { source =
        { nodes = all rows.adds (\row -> { meets = row.meets, ctor = row.ctor })
        , homeTypes = Dict.foldl (\specId row acc -> Maybe.withDefault acc (Maybe.map (\home -> Dict.insert specId home acc) row.homeType)) Dict.empty rows.source
        , incomplete = Set.empty
        }
    , sources = all rows.source (\row -> { meets = row.meets, ctor = row.ctor })
    , rows =
        { verdicts = all rows.graph (.lambdas >> List.map (\lambda -> ( lambda.member, lambda.verdict )))
        , calls = Array.map (Maybe.andThen identity) (all rows.graph .calls)
        , summaries = all rows.inline .summary
        , constructors = Array.map (Maybe.andThen identity) (all rows.inline .constructor)
        , splits = all rows.optimize .split
        , signatures = Array.map (Maybe.andThen identity) (all rows.optimize .signature)
        , instances = all rows.closures .instances
        , arities =
            Array.initialize count
                (\specId ->
                    case Dict.get specId rows.optimize of
                        Just row ->
                            Just { closures = Maybe.withDefault [] (Maybe.map .closures (Dict.get specId rows.closures)), own = row.own }

                        Nothing ->
                            -- The index says the same of one whose part was not read. Its closures are not known then.
                            Maybe.map (\own -> { closures = [], own = own }) (Dict.get specId rows.shows)
                )
        , callees = all rows.optimize .callee
        , ctors = Array.map (Maybe.andThen (\row -> Maybe.map (\_ -> ()) row.constructor)) (all rows.chain identity)
        , scope = scope
        }
    , stamps =
        Dict.foldl (\specId row acc -> Maybe.withDefault acc (Maybe.map (\stamp -> Dict.insert specId stamp acc) row.stamp))
            (Dict.foldl (\specId row acc -> Maybe.withDefault acc (Maybe.map (\stamp -> Dict.insert specId stamp acc) row.stamp)) Dict.empty rows.chain)
            rows.closures
    , emit = all rows.emit identity
    , chain = all rows.chain identity
    , edges = all rows.edges identity
    , arities = all rows.arity identity
    }


{-| Returns the facts of the nodes for code generation. The numbers of the closures in a node are the one thing that no row has, so
they are taken from `own`, the facts that were made from the nodes.
-}
codeFacts : Given -> Array (Maybe SpecFacts.Facts) -> Array (Maybe SpecFacts.Facts)
codeFacts loaded own =
    let
        at : Int -> Array (Maybe a) -> Maybe a
        at specId =
            Array.get specId >> Maybe.andThen identity
    in
    Array.indexedMap
        (\specId ->
            Maybe.andThen (\facts -> Maybe.map (\row -> Rows.factsFrom row (at specId loaded.chain) facts.closures) (at specId loaded.emit))
        )
        own



-- ====== FILES ======


fileOf : Numbers -> List Row -> List String -> List Name -> File
fileOf numbers rows strings names =
    let
        texts : Array String
        texts =
            Array.fromList strings

        vals : Array Val
        vals =
            List.foldl (\row acc -> Array.push (valueOfRow numbers texts (\i -> Array.get i acc) row) acc) Array.empty rows

        rowsAt : Array Row
        rowsAt =
            Array.fromList rows

        specs : Array (Maybe Mono.SpecId)
        specs =
            Array.fromList (List.map (\name -> Dict.get name numbers.specs) names)
    in
    { rowAt = \i -> Array.get i rowsAt
    , valAt = \i -> Array.get i vals
    , strings = texts
    , specAt = \i -> Array.get i specs |> Maybe.andThen identity
    , numbers = numbers
    }


{-| Returns the same for a file of which only the rows at the positions `wanted` are needed, with those that these are made of at any depth.
-}
fileOfSome : Numbers -> List Row -> List String -> List Name -> List Int -> File
fileOfSome numbers rows strings names wanted =
    let
        texts : Array String
        texts =
            Array.fromList strings

        rowsAt : Array Row
        rowsAt =
            Array.fromList rows

        under : Int -> Set Int -> Set Int
        under i found =
            if Set.member i found then
                found

            else
                case Array.get i rowsAt of
                    Just (Codec.Row _ _ _ kids) ->
                        List.foldl under (Set.insert i found) kids

                    Nothing ->
                        found

        -- A row is made of earlier ones, so those come first.
        vals : Dict Int Val
        vals =
            Set.foldl
                (\i acc ->
                    case Array.get i rowsAt of
                        Just row ->
                            Dict.insert i (valueOfRow numbers texts (\k -> Dict.get k acc) row) acc

                        Nothing ->
                            acc
                )
                Dict.empty
                (List.foldl under Set.empty wanted)

        specs : Array (Maybe Mono.SpecId)
        specs =
            Array.fromList (List.map (\name -> Dict.get name numbers.specs) names)
    in
    { rowAt = \i -> Array.get i rowsAt
    , valAt = \i -> Dict.get i vals
    , strings = texts
    , specAt = \i -> Array.get i specs |> Maybe.andThen identity
    , numbers = numbers
    }


valueOfRow : Numbers -> Array String -> (Int -> Maybe Val) -> Row -> Val
valueOfRow numbers texts valAt row =
    if Codec.isOpenRow valAt row then
        VOpen

    else
        Codec.plainRow (\hash -> Dict.get hash numbers.members) 0 texts valAt row


{-| Reads some items of a file with only the rows that these need. The file is given by its tables, `rows` has the positions of the rows that the items
are made of, at any depth, in order, and `specAt` the numbers of the specializations.
-}
readSome : Numbers -> { rowAt : Int -> Maybe Row, strings : Array String, specAt : Int -> Maybe Mono.SpecId } -> List Int -> (Codec.Env -> BD.Decoder a) -> List ( key, Stored ) -> Result String (List ( key, a ))
readSome numbers tables rows decoder items =
    let
        vals : Dict Int Val
        vals =
            List.foldl
                (\i acc ->
                    case tables.rowAt i of
                        Just row ->
                            Dict.insert i (valueOfRow numbers tables.strings (\k -> Dict.get k acc) row) acc

                        Nothing ->
                            acc
                )
                Dict.empty
                rows

        file : File
        file =
            { rowAt = tables.rowAt, valAt = \i -> Dict.get i vals, strings = tables.strings, specAt = tables.specAt, numbers = numbers }
    in
    List.foldl
        (\( key, item ) ->
            Result.andThen
                (\( acc, next ) -> readItem file next decoder item |> Result.map (\( a, next1 ) -> ( ( key, a ) :: acc, next1 )))
        )
        (Ok ( [], { closure = numbers.nextClosure, var = numbers.nextVar } ))
        items
        |> Result.map Tuple.first


addPart : Reading -> File -> Parts.Part -> Result String ( Tables, Next ) -> Result String ( Tables, Next )
addPart reading file part start =
    addSpecs reading file (List.indexedMap Tuple.pair part.specs) start


{-| Adds the rows of some specializations of a part, each given with its position among the names of the part.
-}
addSpecs : Reading -> File -> List ( Int, Parts.SpecRows ) -> Result String ( Tables, Next ) -> Result String ( Tables, Next )
addSpecs reading file specs start =
    let
        step : ( Int, Parts.SpecRows ) -> Result String ( Tables, Next ) -> Result String ( Tables, Next )
        step ( i, spec ) =
            Result.andThen
                (\( tables, n0 ) ->
                    case file.specAt i of
                        Just specId ->
                            Ok ( withLists file specId spec tables, n0 )
                                |> add reading file specId Rows.sourceD spec.source .source (\table t -> { t | source = table })
                                |> add reading file specId Rows.inlineD spec.inline .inline (\table t -> { t | inline = table })
                                |> add reading file specId Rows.optimizeD spec.optimize .optimize (\table t -> { t | optimize = table })
                                |> add reading file specId Rows.closuresD spec.closures .closures (\table t -> { t | closures = table })
                                |> add reading file specId Rows.emitD spec.emit .emit (\table t -> { t | emit = table })
                                |> Result.mapError (\why -> why ++ " of " ++ spec.symbol)

                        Nothing ->
                            if reading == Tolerant then
                                Ok ( tables, n0 )

                            else
                                Err ("no specialization " ++ spec.symbol)
                )
    in
    List.foldl step start specs


{-| Adds what a part says of a specialization outside its rows. A copy or a reference that this build has no specialization for makes the rows unreadable.
-}
withLists : File -> Mono.SpecId -> Parts.SpecRows -> Tables -> Tables
withLists file specId spec tables =
    let
        copies : List Mono.SpecId
        copies =
            List.filterMap file.specAt spec.copies

        inlined : List Mono.SpecId
        inlined =
            List.filterMap file.specAt spec.inlined

        called : List Mono.SpecId
        called =
            List.filterMap file.specAt spec.called

        -- What the bodies name that the inliner and code generation copy from this one.
        follows : List Mono.SpecId
        follows =
            List.filterMap file.specAt (List.concatMap (Maybe.map .specs >> Maybe.withDefault []) [ spec.inline, spec.emit ])

        added : Tables
        added =
            { tables
                | offers = Dict.insert specId spec.offers tables.offers
                , inlined = Dict.insert specId inlined tables.inlined
                , follows =
                    if List.isEmpty follows then
                        tables.follows

                    else
                        Dict.insert specId follows tables.follows
                , called =
                    if List.isEmpty called then
                        tables.called

                    else
                        Dict.insert specId called tables.called
            }
    in
    if List.length copies /= List.length spec.copies then
        { added | damaged = Dict.insert specId "unknown specialization among the copies" added.damaged }

    else if List.length called /= List.length spec.called then
        { added | damaged = Dict.insert specId "unknown specialization among those kept through lambdas" added.damaged }

    else if List.length inlined /= List.length spec.inlined then
        { added | damaged = Dict.insert specId "unknown specialization among the references after the inliner" added.damaged }

    else if List.isEmpty copies then
        added

    else
        { added | copies = Dict.insert specId copies added.copies }


{-| Adds the rows that the index has of a part, given what reads its tables.
-}
addSegment : Reading -> File -> Parts.Segment -> Result String ( Tables, Next ) -> Result String ( Tables, Next )
addSegment reading file segment start =
    let
        step : ( Int, Parts.SpecRow ) -> Result String ( Tables, Next ) -> Result String ( Tables, Next )
        step ( i, spec ) =
            Result.andThen
                (\( tables, n0 ) ->
                    case file.specAt i of
                        Just specId ->
                            let
                                refs : List Mono.SpecId
                                refs =
                                    List.filterMap file.specAt spec.refs

                                needs : List Mono.SpecId
                                needs =
                                    List.filterMap file.specAt spec.needs
                            in
                            Ok
                                ( { tables
                                    | refs = Dict.insert specId refs tables.refs
                                    , edges =
                                        if spec.live then
                                            Dict.insert specId (List.filterMap file.specAt spec.edges) tables.edges

                                        else
                                            tables.edges
                                    , holds =
                                        if List.isEmpty spec.holds then
                                            tables.holds

                                        else
                                            Dict.insert specId (List.filterMap (\hash -> Dict.get hash file.numbers.members) spec.holds) tables.holds
                                    , shows =
                                        case spec.shows of
                                            0 ->
                                                tables.shows

                                            1 ->
                                                Dict.insert specId (Err "define") tables.shows

                                            2 ->
                                                Dict.insert specId (Err "node") tables.shows

                                            n ->
                                                Dict.insert specId (Ok (n - 3)) tables.shows
                                    , arity =
                                        if spec.arity > 0 then
                                            Dict.insert specId (spec.arity - 1) tables.arity

                                        else
                                            tables.arity
                                    , needs =
                                        if List.isEmpty needs then
                                            tables.needs

                                        else
                                            Dict.insert specId needs tables.needs
                                    , damaged =
                                        -- It keeps something in the program that this build has no name for.
                                        if reading == Tolerant && List.length refs + List.length needs /= List.length spec.refs + List.length spec.needs then
                                            Dict.insert specId "unknown specialization among the references" tables.damaged

                                        else
                                            tables.damaged
                                  }
                                , n0
                                )
                                |> add reading file specId Rows.sourceD spec.adds .adds (\table t -> { t | adds = table })
                                |> add reading file specId Rows.graphD spec.graph .graph (\table t -> { t | graph = table })
                                |> add reading file specId Rows.chainD spec.chain .chain (\table t -> { t | chain = table })
                                |> Result.mapError (\why -> why ++ " in the index, row " ++ String.fromInt i)

                        Nothing ->
                            if reading == Tolerant then
                                Ok ( tables, n0 )

                            else
                                Err ("no specialization for row " ++ String.fromInt i ++ " of the index")
                )
    in
    List.foldl step start (List.indexedMap Tuple.pair segment.specs)


add : Reading -> File -> Mono.SpecId -> (Codec.Env -> BD.Decoder a) -> Maybe Stored -> (Tables -> Table a) -> (Table a -> Tables -> Tables) -> Result String ( Tables, Next ) -> Result String ( Tables, Next )
add reading file specId decoder maybeItem get set acc =
    case ( maybeItem, acc ) of
        ( Just item, Ok ( tables, next ) ) ->
            case readItem file next decoder item of
                Ok ( row, next1 ) ->
                    Ok ( set (Dict.insert specId row (get tables)) tables, next1 )

                Err why ->
                    if reading == Tolerant then
                        Ok ( { tables | damaged = Dict.insert specId why tables.damaged }, next )

                    else
                        Err why

        _ ->
            acc


{-| Reads an item of a table that is not in a file yet. For tests.
-}
readBuilt : Numbers -> Codec.Tables -> (Codec.Env -> BD.Decoder a) -> Codec.Item -> Maybe a
readBuilt numbers tables decoder item =
    let
        file : File
        file =
            fileOf numbers (List.reverse tables.rows) (List.reverse tables.strings) []

        own : File
        own =
            { file
                | specAt = \i -> List.head (List.drop i item.specs)
                , strings = Array.append file.strings (Array.fromList (List.map String.fromInt item.uids))
                , numbers = { numbers | closures = Dict.fromList (List.map (\uid -> ( String.fromInt uid, uid )) item.uids) }
            }
    in
    readItem own
        { closure = numbers.nextClosure, var = numbers.nextVar }
        decoder
        { rows = item.rows
        , strings = item.strings
        , specs = List.indexedMap (\i _ -> i) item.specs
        , lambdas = List.indexedMap (\i _ -> Array.length file.strings + i) item.uids
        , vars = item.vars
        , blob = item.blob
        }
        |> Result.toMaybe
        |> Maybe.map Tuple.first


{-| Reads one item. Type variables get new numbers, which are the same within the item.
-}
readItem : File -> Next -> (Codec.Env -> BD.Decoder a) -> Stored -> Result String ( a, Next )
readItem file next decoder item =
    let
        valueOf : Int -> Maybe Val
        valueOf i =
            case file.valAt i of
                Just VOpen ->
                    file.rowAt i
                        |> Maybe.map (Codec.plainRow (\hash -> Dict.get hash file.numbers.members) next.var file.strings valueOf)

                found ->
                    found

        closureOf : Int -> String -> Int
        closureOf k symbol =
            case Dict.get symbol file.numbers.closures of
                Just uid ->
                    uid

                Nothing ->
                    next.closure + k

        closures : Array Int
        closures =
            Array.fromList (List.indexedMap (\k i -> closureOf k (Maybe.withDefault "" (Array.get i file.strings))) item.lambdas)

        specs : List Mono.SpecId
        specs =
            List.filterMap file.specAt item.specs

        strings : List String
        strings =
            List.filterMap (\i -> Array.get i file.strings) item.strings

        env : Codec.Env
        env =
            { vals = Array.fromList (List.map (valueOf >> Maybe.withDefault VBad) item.rows)
            , strings = Array.fromList strings
            , specs = Array.fromList specs
            , uidOf = \k -> Maybe.withDefault -1 (Array.get k closures)
            , rawOf = file.numbers.holders
            }
    in
    if List.length specs /= List.length item.specs then
        Err "unknown specialization in a row"

    else if List.length strings /= List.length item.strings then
        Err "missing string in a row"

    else
        case BD.decode (decoder env) item.blob of
            Just row ->
                Ok ( row, { closure = next.closure + Array.length closures, var = next.var + item.vars } )

            Nothing ->
                Err "damaged row"
