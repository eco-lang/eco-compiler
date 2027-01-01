module Compiler.Facts.Load exposing
    ( Numbers, numbersOf, Member(..), memberAt, membersAt, notFiled, waits, Given, Tables, rowsOf, readSome, Fixed, fixedOf, givenOf, codeFacts, readBuilt
    , Unit, pidAt, Beside, Listing, Held, Links, Next, beside, placeOf, labelAt, isLive, keptBy, holdsOf, linksBeside, linksIn, numberAt, addSpecsBeside, noTables, withClosures, factsBeside
    )

{-| Makes the rows of the specializations (`Compiler.Facts.Rows`) from the facts of an earlier build, with the numbers that this
build has for the names in them.

A row names specializations, members of lambda sets and closures by stable names or their hashes. This build must know each of
them but the closures. A row can name a closure that is not in the final program, for which no name was kept. It gets a number that
no other closure has.

@docs Numbers, numbersOf, Member, memberAt, membersAt, notFiled, waits, Given, Tables, rowsOf, readSome, Fixed, fixedOf, givenOf, codeFacts, readBuilt


# Beside a part of the program

A build that makes only a part of the program reads the rows of the others here. The earlier build can have had specializations that this
one has not, and a row can name one of those. Such a row is left out and written down in `Tables.damaged`: what it said is not known.

@docs Unit, pidAt, Beside, Listing, Held, Links, Next, beside, placeOf, labelAt, isLive, keptBy, holdsOf, linksBeside, linksIn, numberAt, addSpecsBeside, noTables, withClosures, factsBeside

-}

import Array exposing (Array)
import Bytes.Decode as BD
import Compiler.Facts.Files exposing (Facts)
import Compiler.Facts.Gather exposing (Gathered)
import Compiler.Facts.GivenRows as GivenRows
import Compiler.Facts.IndexFile as IndexFile exposing (Opened)
import Compiler.Facts.Parts as Parts exposing (Name, Stored)
import Compiler.Facts.Places as Places
import Compiler.Facts.Rows as Rows
import Compiler.Facts.UnitFile as UnitFile
import Compiler.GenerateMlir.SpecFacts as SpecFacts
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.MonoOpt.LambdaHome as LambdaHome
import Compiler.MonoOpt.MemberArity as MemberArity
import Compiler.MonoOpt.RepresentationChoice as RepresentationChoice
import Compiler.Monomorphize.Solver.SpecCodec as Codec exposing (Row, Val(..))
import Dict exposing (Dict)
import Set exposing (Set)


{-| The numbers of a build. `count` is the number of its specializations, `specOf` finds one by the hash of its symbol, `members` has the
members of lambda sets by their hashes, `unfiled` the hashes of those that the state file has and this build has not filed (`Member`), `closures` the closures by their symbols and `holders` the source lambdas by their
holder names. The numbers from `nextClosure` and `nextVar` on are free.
-}
type alias Numbers =
    { count : Int
    , specOf : Name -> Maybe Mono.SpecId
    , members : Dict Int Int
    , unfiled : Set Int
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

        specs : Dict Name Mono.SpecId
        specs =
            Dict.fromList (List.filterMap identity (Array.toList (Array.indexedMap symbolOf (Registry.globals gathered.registry))))

        inverse : Dict comparable String -> Dict String comparable
        inverse =
            Dict.foldl (\k v acc -> Dict.insert v k acc) Dict.empty
    in
    { count = Registry.size gathered.registry
    , specOf = \name -> Dict.get name specs
    , members = Dict.foldl (\member hash acc -> Dict.insert hash member acc) Dict.empty gathered.hashes
    , unfiled = Set.empty
    , closures = inverse gathered.closureSymbols
    , holders = inverse gathered.registry.lambdaPlaces
    , nextClosure = 1 + Maybe.withDefault 0 (List.maximum (Dict.keys gathered.closureSymbols))
    , nextVar = 1048576
    }


{-| What a build knows of a member of lambda sets, by its hash.

`Filed` has its number. `NotFiled` is a member that the state file has, of which this build has read nothing so far: it has no number, and
nothing can be said of it before it is filed. `NoMember` is one that the program does not have, so whatever names it is not what it was.

-}
type Member
    = Filed Int
    | NotFiled
    | NoMember


{-| Returns what the build knows of the member with this hash.
-}
memberAt : Numbers -> Int -> Member
memberAt numbers hash =
    case Dict.get hash numbers.members of
        Just member ->
            Filed member

        Nothing ->
            if Set.member hash numbers.unfiled then
                NotFiled

            else
                NoMember


{-| Returns the numbers of these members without those that the program does not have, or `Err` when one is not filed (`notFiled`).
-}
membersAt : Numbers -> List Int -> Result String (List Int)
membersAt numbers hashes =
    List.foldr
        (\hash ->
            Result.andThen
                (\acc ->
                    case memberAt numbers hash of
                        Filed member ->
                            Ok (member :: acc)

                        NoMember ->
                            Ok acc

                        NotFiled ->
                            Err notFiled
                )
        )
        (Ok [])
        hashes


{-| The reason for which a run that leaves work out gives up when it meets a member that is not filed. It must not take it for one that the program does
not have: then it would read too little, or make a part anew whose rows are right, without a word.
-}
notFiled : String
notFiled =
    "member-not-filed"


{-| Tells whether a row could not be read because of a member that is not filed.
-}
waits : Tables -> Bool
waits tables =
    List.member notFiled (Dict.values tables.damaged)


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


{-| What is needed to read the items of one file: its type rows, what each of them is (`VOpen` for one with a type variable that is numbered in the
item), its strings, and the specializations at the positions of its names. `plain` gives what a row is with the type variables from a number on, given
what the rows are that it names (`Codec.plainRow` with the strings of the file).
-}
type alias File =
    { rowAt : Int -> Maybe Row
    , valAt : Int -> Maybe Val
    , stringAt : Int -> Maybe String
    , plain : Int -> (Int -> Maybe Val) -> Row -> Val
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


{-| The rows as they were read, by SpecId. `adds`, `graph`, `chain`, `edges`, `holds`, `shows` and `arity` come from the index, the
others from the parts. Beside a part of the program the last four are empty: the columns of the index are asked (`Listing`, `linksBeside`). `follows` has for a specialization whose rows were read the specializations that its rows of the inliner and of code generation
name: whoever copies its body asks for these next. `edges` has for a specialization of the final program what `Parts.SpecRow.edges` has, `holds` the members of lambda sets that its row
of closures says something of, `shows` what global optimization sees of its arity, and `arity` the number of its parameters in the final program. `damaged` has the
specializations of which a row could not be read, with the reason, and is empty unless the rows were read beside a part of the program. `offers` has
the hashes of what others see of a specialization, `copies` those whose bodies the inliner copied into it, `inlined` those that its node refers to
after the inliner, and `called` those that it keeps in the program then through the lambdas it calls.
-}
type alias Tables =
    { damaged : Dict Mono.SpecId String
    , offers : Table Parts.Offers
    , copies : Table (List Mono.SpecId)
    , inlined : Table (List Mono.SpecId)
    , called : Table (List Mono.SpecId)
    , source : Table Rows.SourceRow
    , inline : Table Rows.InlineRow
    , optimize : Table Rows.OptimizeRow
    , closures : Table Rows.ClosuresRow
    , emit : Table Rows.EmitRow
    , adds : Table Rows.SourceRow
    , graph : Table Rows.GraphRow
    , chain : Table Rows.ChainRow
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
    List.foldl (\part -> addPart (fileOf numbers part.rows part.strings part.names) part) start facts.parts
        |> (\read ->
                List.foldl
                    (\rows ->
                        Result.andThen
                            (\acc ->
                                case IndexFile.decodeSegment rows of
                                    Just segment ->
                                        addSegment (fileOf numbers segment.rows segment.strings segment.names) segment (Ok acc)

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
    { damaged = Dict.empty, offers = Dict.empty, copies = Dict.empty, inlined = Dict.empty, called = Dict.empty, source = Dict.empty, inline = Dict.empty, optimize = Dict.empty, closures = Dict.empty, emit = Dict.empty, adds = Dict.empty, graph = Dict.empty, chain = Dict.empty, edges = Dict.empty, holds = Dict.empty, follows = Dict.empty, shows = Dict.empty, arity = Dict.empty }


-- ====== BESIDE A PART OF THE PROGRAM ======


{-| A part of the index of the earlier build: its label, its segment, the number of its first function in the program that the index describes
(`Compiler.Facts.Program`), and the numbers there of the other functions that it names, in the order of their local numbers, with -1 for one that no part of
the index has.
-}
type alias Unit =
    { label : String
    , opened : Opened
    , first : Int
    , others : Array Int
    }


{-| The number that the program of the index has for a local number of a part, or -1.
-}
pidAt : Unit -> Int -> Int
pidAt unit local =
    let
        own : Int
        own =
            IndexFile.countOf unit.opened
    in
    if local >= own then
        Maybe.withDefault -1 (Array.get (local - own) unit.others)

    else if local >= 0 then
        unit.first + local

    else
        -1


{-| What a build that makes a part of the program starts from, of the index of the earlier build.

  - `numbers` are the numbers of this build: those of the monomorphizer, and after them one for each specialization that a later step of the
    earlier build made and the monomorphizer of this build has not. `given` is where these begin.
  - `made` has what the registry of the earlier build said of each of these.
  - `listing` finds what the index says of a specialization by its number here.
  - `specIds` has the numbers here of the functions of the index in the order of the index, with -1 for one that this build has not.
  - `tables` has the rows of the index, and `next` the numbers that are free after reading them.

-}
type alias Beside =
    { numbers : Numbers
    , given : Int
    , made : List ( Mono.SpecId, Rows.MadeRow )
    , listing : Listing
    , specIds : Array Int
    , tables : Tables
    , next : Next
    }


{-| The index by the numbers of this build. `places` has for each specialization of this build the number that the program of the index has for it, or -1 when
the index does not have it, and `unitOf` for each of these numbers the position in `units` of the part.
-}
type alias Listing =
    { units : Array Held
    , unitOf : Array Int
    , places : Array Int
    }


{-| A part of the index with the numbers that this build has for its local numbers, or -1.
-}
type alias Held =
    { unit : Unit
    , ids : Array Int
    }


{-| Reads the index of the earlier build for the graph that the monomorphizer of this build returned, given the parts of the index as
`Compiler.Facts.Program` has them, the position of the part of each function, and the numbers of the functions by name. The numbers of closures are those of
that graph and go on from its `nextLambdaIndex`. The result is `Nothing` when the index has a row, a string or a type that cannot be read.
-}
beside : Mono.MonoGraph -> { program | units : Array Unit, unitOf : Array Int, ids : Dict Name Int } -> Maybe Beside
beside (Mono.MonoGraph g) program =
    let
        given : Int
        given =
            Registry.size g.registry

        -- The specializations of the monomorphizer that the index has, the last one first, each after its number there, and the others by name.
        ( placed, fresh ) =
            Array.foldl
                (\entry ( specId, ( found, others ) ) ->
                    ( specId + 1
                    , case entry of
                        Just _ ->
                            let
                                name : Name
                                name =
                                    Parts.nameOf (StableNames.symbolOf g.registry specId)
                            in
                            case Dict.get name program.ids of
                                Just pid ->
                                    ( ( pid, specId ) :: found, others )

                                Nothing ->
                                    ( found, Dict.insert name specId others )

                        Nothing ->
                            ( found, others )
                    )
                )
                ( 0, ( [], Dict.empty ) )
                (Registry.globals g.registry)
                |> Tuple.second

        specIds0 : Array Int
        specIds0 =
            List.foldr (\( pid, specId ) -> Array.set pid specId) (Array.repeat (Array.length program.unitOf) -1) placed

        numbers0 : Numbers
        numbers0 =
            { count = given
            , specOf = \_ -> Nothing
            , members = Dict.foldl (\member hash acc -> Dict.insert hash member acc) Dict.empty g.lssMemberHashes

            -- The monomorphizer files the whole state file before it returns the graph.
            , unfiled = Set.empty
            , closures = Dict.empty
            , holders = Dict.foldl (\k v acc -> Dict.insert v k acc) Dict.empty g.registry.lambdaPlaces
            , nextClosure = g.nextLambdaIndex
            , nextVar = 1048576
            }

        opened : Maybe (List ( Unit, Texts ))
        opened =
            Array.foldr (\unit acc -> Maybe.map2 (\texts rest -> ( unit, texts ) :: rest) (textsOf numbers0 unit) acc) (Just []) program.units
    in
    opened
        |> Maybe.andThen
            (\units ->
                -- The specializations that a later step made get a number here unless the monomorphizer has made one of that name.
                List.foldl (\( unit, texts ) -> Maybe.andThen (addMade given unit texts)) (Just { made = [], specIds = specIds0, numbers = numbers0, next = { closure = numbers0.nextClosure, var = numbers0.nextVar } }) units
                    |> Maybe.andThen
                        (\named ->
                            let
                                specIds : Array Int
                                specIds =
                                    named.specIds

                                held : List ( Held, Texts )
                                held =
                                    List.map
                                        (\( unit, texts ) ->
                                            ( { unit = unit, ids = Array.initialize (IndexFile.localsOf unit.opened) (\local -> Maybe.withDefault -1 (Array.get (pidAt unit local) specIds)) }
                                            , texts
                                            )
                                        )
                                        units
                            in
                            List.foldl (\( unit, texts ) -> Maybe.andThen (addUnit unit texts)) (Just ( named.numbers, noTables, named.next )) held
                                |> Maybe.map
                                    (\( numbers, tables, next ) ->
                                        { numbers =
                                            { numbers
                                                | specOf =
                                                    \name ->
                                                        case Dict.get name program.ids of
                                                            Just pid ->
                                                                numberAt pid specIds

                                                            Nothing ->
                                                                Dict.get name fresh
                                            }
                                        , given = given
                                        , made = List.reverse named.made
                                        , listing =
                                            { units = Array.fromList (List.map Tuple.first held)
                                            , unitOf = program.unitOf
                                            , places = placesIn numbers.count specIds
                                            }
                                        , specIds = specIds
                                        , tables = tables
                                        , next = next
                                        }
                                    )
                        )
            )


{-| The inverse of the numbers here of the functions of the index: the function of each of the `count` numbers, or -1.
-}
placesIn : Int -> Array Int -> Array Int
placesIn count specIds =
    Array.foldl
        (\specId ( pid, acc ) ->
            ( pid + 1
            , if specId < 0 then
                acc

              else
                Array.set specId pid acc
            )
        )
        ( 0, Array.repeat count -1 )
        specIds
        |> Tuple.second


{-| A number in an array that has -1 for none.
-}
numberAt : Int -> Array Int -> Maybe Int
numberAt i numbers =
    case Array.get i numbers of
        Just found ->
            if found < 0 then
                Nothing

            else
                Just found

        Nothing ->
            Nothing


{-| The strings and type rows of a segment, and what each type row is.
-}
type alias Texts =
    { strings : Array String
    , rows : Array Row
    , vals : Array Val
    }


textsOf : Numbers -> Unit -> Maybe Texts
textsOf numbers unit =
    IndexFile.tablesOf unit.opened
        |> Maybe.map (\{ strings, rows } -> { strings = strings, rows = rows, vals = valuesOf numbers strings (Array.toList rows) })


{-| What reads the items of a segment, given the numbers here of its local numbers.
-}
fileIn : Numbers -> Texts -> (Int -> Maybe Mono.SpecId) -> File
fileIn numbers texts specAt =
    { rowAt = \i -> Array.get i texts.rows
    , valAt = \i -> Array.get i texts.vals
    , stringAt = \i -> Array.get i texts.strings
    , plain = \firstVar valAt row -> Codec.plainRow (\hash -> Dict.get hash numbers.members) firstVar texts.strings valAt row
    , specAt = specAt
    , numbers = numbers
    }


type alias Named =
    { made : List ( Mono.SpecId, Rows.MadeRow )
    , specIds : Array Int
    , numbers : Numbers
    , next : Next
    }


{-| Gives a number to each specialization of a part that a later step of the earlier build made, from its `madeAs` row, if it has none yet. One whose row
names something that this build does not have gets none. `given` is the number of the specializations of the monomorphizer.
-}
addMade : Int -> Unit -> Texts -> Named -> Maybe Named
addMade given unit texts named =
    case IndexFile.madeOf unit.opened of
        Just [] ->
            Just named

        Just items ->
            let
                numbers : Numbers
                numbers =
                    withClosures (closuresNamed (\i -> Array.get i texts.strings) (List.map Tuple.second items)) named.numbers

                -- A row names what the monomorphizer has, never one that is numbered here.
                file : File
                file =
                    fileIn numbers
                        texts
                        (\local -> numberAt (pidAt unit local) named.specIds |> Maybe.andThen (\specId -> positiveBelow given specId))

                next : Next
                next =
                    named.next
            in
            Just
                (List.foldl
                    (\( position, item ) acc ->
                        if numberAt (unit.first + position) acc.specIds /= Nothing then
                            acc

                        else
                            case readItem file acc.next Rows.madeD item of
                                Ok ( row, next1 ) ->
                                    let
                                        before : Numbers
                                        before =
                                            acc.numbers
                                    in
                                    { made = ( before.count, row ) :: acc.made
                                    , specIds = Array.set (unit.first + position) before.count acc.specIds
                                    , numbers = { before | count = before.count + 1 }
                                    , next = next1
                                    }

                                Err _ ->
                                    acc
                    )
                    { named | numbers = numbers, next = { next | closure = max next.closure numbers.nextClosure } }
                    items
                )

        Nothing ->
            Nothing


positiveBelow : Int -> Int -> Maybe Int
positiveBelow limit n =
    if n < limit then
        Just n

    else
        Nothing


{-| Adds the rows that the index has of the functions of a part. A row that names something that this build does not have is left out and written down in
`Tables.damaged`, and so is a function that keeps something in the program that this build has not. The result is `Nothing` when a row cannot be read at all,
also when it is one of a function that this build has not.
-}
addUnit : Held -> Texts -> ( Numbers, Tables, Next ) -> Maybe ( Numbers, Tables, Next )
addUnit held texts ( numbers0, tables0, next0 ) =
    let
        opened : Opened
        opened =
            held.unit.opened

        rowOf : IndexFile.Kind -> Int -> Maybe (Maybe Stored)
        rowOf kind i =
            case IndexFile.rowAt kind opened i of
                Places.Present item ->
                    Just (Just item)

                Places.Absent ->
                    Just Nothing

                Places.Unreadable ->
                    Nothing

        -- The functions with their rows, the first one first.
        read : Int -> List ( Int, List (Maybe Stored) ) -> Maybe (List ( Int, List (Maybe Stored) ))
        read i acc =
            if i < 0 then
                Just acc

            else
                case Maybe.map3 (\adds graph chain -> [ adds, graph, chain ]) (rowOf IndexFile.Adds i) (rowOf IndexFile.Graph i) (rowOf IndexFile.Chain i) of
                    Just rows ->
                        read (i - 1) (( i, rows ) :: acc)

                    Nothing ->
                        Nothing

        specAt : Int -> Maybe Mono.SpecId
        specAt local =
            numberAt local held.ids

        step : File -> ( Int, List (Maybe Stored) ) -> ( Tables, Next ) -> ( Tables, Next )
        step file ( i, rows ) (( tables, next ) as acc) =
            case ( specAt i, rows ) of
                ( Just specId, [ adds, graph, chain ] ) ->
                    ( if List.all (\local -> specAt local /= Nothing) (IndexFile.refsAt opened i) && List.all (\local -> specAt local /= Nothing) (IndexFile.needsAt opened i) then
                        tables

                      else
                        -- It keeps something in the program that this build has no name for.
                        { tables | damaged = Dict.insert specId "unknown specialization among the references" tables.damaged }
                    , next
                    )
                        |> addItem file specId Rows.sourceD adds .adds (\table t -> { t | adds = table })
                        |> addItem file specId Rows.graphD graph .graph (\table t -> { t | graph = table })
                        |> addItem file specId Rows.chainD chain .chain (\table t -> { t | chain = table })

                _ ->
                    acc
    in
    read (IndexFile.countOf opened - 1) []
        |> Maybe.map
            (\specs ->
                let
                    numbers : Numbers
                    numbers =
                        withClosures (closuresNamed (\i -> Array.get i texts.strings) (List.concatMap (Tuple.second >> List.filterMap identity) specs)) numbers0

                    ( tables1, next1 ) =
                        List.foldl (step (fileIn numbers texts specAt)) ( tables0, { next0 | closure = max next0.closure numbers.nextClosure } ) specs
                in
                ( { numbers | nextClosure = max numbers.nextClosure next1.closure }, tables1, next1 )
            )


{-| Adds a row that is there. One that names something that this build has not is written down in `Tables.damaged`.
-}
addItem : File -> Mono.SpecId -> (Codec.Env -> BD.Decoder a) -> Maybe Stored -> (Tables -> Table a) -> (Table a -> Tables -> Tables) -> ( Tables, Next ) -> ( Tables, Next )
addItem file specId decoder maybeItem get set (( tables, next ) as acc) =
    case maybeItem of
        Nothing ->
            acc

        Just item ->
            case readItem file next decoder item of
                Ok ( row, next1 ) ->
                    ( set (Dict.insert specId row (get tables)) tables, next1 )

                Err why ->
                    ( { tables | damaged = Dict.insert specId why tables.damaged }, next )


{-| Returns the part of the index that has a specialization and its position there, or `Nothing` when the index does not have it.
-}
placeOf : Listing -> Mono.SpecId -> Maybe ( Held, Int )
placeOf listing specId =
    case numberAt specId listing.places of
        Just pid ->
            Array.get pid listing.unitOf
                |> Maybe.andThen (\at -> Array.get at listing.units)
                |> Maybe.map (\held -> ( held, pid - held.unit.first ))

        Nothing ->
            Nothing


{-| The label of the part that has a specialization, or an empty text when the index does not have it.
-}
labelAt : Listing -> Mono.SpecId -> String
labelAt listing specId =
    case placeOf listing specId of
        Just ( held, _ ) ->
            held.unit.label

        Nothing ->
            ""


{-| Tells whether the final program of the earlier build had a specialization.
-}
isLive : Listing -> Mono.SpecId -> Bool
isLive listing specId =
    case placeOf listing specId of
        Just ( held, i ) ->
            IndexFile.isFlagged IndexFile.Live held.unit.opened i

        Nothing ->
            False


{-| The specializations that a specialization kept in the final program of the earlier build: those that its node referred to and the others.
-}
keptBy : Listing -> Mono.SpecId -> List Mono.SpecId
keptBy listing specId =
    case placeOf listing specId of
        Just ( held, i ) ->
            here held (IndexFile.refsAt held.unit.opened i) ++ here held (IndexFile.needsAt held.unit.opened i)

        Nothing ->
            []


{-| The numbers here of local numbers of a part, without those that have none.
-}
here : Held -> List Int -> List Mono.SpecId
here held locals =
    List.filterMap (\local -> numberAt local held.ids) locals


{-| The members of lambda sets that the row of closures of a specialization says something of, by the numbers of this build (`membersAt`).
-}
holdsOf : Numbers -> Listing -> Mono.SpecId -> Result String (List Int)
holdsOf numbers listing specId =
    case placeOf listing specId of
        Just ( held, i ) ->
            membersAt numbers (IndexFile.holdsAt held.unit.opened i)

        Nothing ->
            Ok []


{-| What the index says of a specialization in its columns. `edges` has for one of the final program what `Parts.SpecRow.edges` has, `shows` is what global
optimization sees of its arity, and `arity` the number of its parameters in the final program.
-}
type alias Links =
    { edges : Mono.SpecId -> Maybe (List Mono.SpecId)
    , shows : Mono.SpecId -> Maybe (Result String Int)
    , arity : Mono.SpecId -> Maybe Int
    }


{-| Reads these from the columns of the index.
-}
linksBeside : Listing -> Links
linksBeside listing =
    { edges =
        \specId ->
            case placeOf listing specId of
                Just ( held, i ) ->
                    if IndexFile.isFlagged IndexFile.Live held.unit.opened i then
                        Just (here held (IndexFile.edgesAt held.unit.opened i))

                    else
                        Nothing

                Nothing ->
                    Nothing
    , shows = \specId -> placeOf listing specId |> Maybe.andThen (\( held, i ) -> showsFrom (IndexFile.showsAt held.unit.opened i))
    , arity = \specId -> placeOf listing specId |> Maybe.andThen (\( held, i ) -> arityFrom (IndexFile.arityAt held.unit.opened i))
    }


{-| Reads these from the tables of a whole program (`rowsOf`).
-}
linksIn : Tables -> Links
linksIn tables =
    { edges = \specId -> Dict.get specId tables.edges
    , shows = \specId -> Dict.get specId tables.shows
    , arity = \specId -> Dict.get specId tables.arity
    }


{-| Returns the symbols of the closures that these items of a file name, given what reads a string of the file by its number. A closure that is not in the
final program has an empty name and is not among them.
-}
closuresNamed : (Int -> Maybe String) -> List Stored -> List String
closuresNamed stringAt items =
    List.foldl
        (\item acc -> List.foldl (\i -> Set.insert (Maybe.withDefault "" (stringAt i))) acc item.lambdas)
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


{-| Adds the rows of some specializations of a part of the earlier build to the tables, and returns the numbers with those of the closures that the rows
name. The specializations are those at the positions `wanted` among those of the part, in the order of the positions. They are read from the file of the part
as it was opened, and nothing else of the file: the record and the lists of each, its rows of the five kinds that the steps read, and the strings and the types
that these rows are made of. The numbers that `Next` gives out are not below `nextClosure` of the result.

What cannot be read is written down in `Tables.damaged` for the specialization, as a row is that names something that this build does not have: a
function whose record or lists do not fit (`unreadable lists`), and a row that does not fit (`unreadable row`), which is never taken for a function
that has no such row. A function whose name this build has no number for is passed over.
-}
addSpecsBeside : UnitFile.File -> Set Int -> ( Numbers, Tables, Next ) -> ( Numbers, Tables, Next )
addSpecsBeside opened wanted ( numbers0, tables0, next0 ) =
    let
        -- The rows of a function are not looked at when its lists cannot be read.
        read : List ( Int, Maybe UnitFile.Function, List UnitFile.RowRead )
        read =
            List.map
                (\position ->
                    case UnitFile.functionAt opened position of
                        Just function ->
                            ( position, Just function, List.map (UnitFile.rowAt opened position) [ UnitFile.Source, UnitFile.Inline, UnitFile.Optimize, UnitFile.Closures, UnitFile.Emit ] )

                        Nothing ->
                            ( position, Nothing, [] )
                )
                (Set.toList wanted)

        items : List Stored
        items =
            List.concatMap (\( _, _, rows ) -> List.filterMap present rows) read

        -- The strings that the items name, each read once.
        texts : Dict Int String
        texts =
            let
                remember : Int -> Dict Int String -> Dict Int String
                remember i acc =
                    if Dict.member i acc then
                        acc

                    else
                        case UnitFile.stringAt opened i of
                            Just text ->
                                Dict.insert i text acc

                            Nothing ->
                                acc
            in
            List.foldl (\item acc -> List.foldl remember (List.foldl remember acc item.lambdas) item.strings) Dict.empty items

        stringAt : Int -> Maybe String
        stringAt i =
            case Dict.get i texts of
                Nothing ->
                    UnitFile.stringAt opened i

                found ->
                    found

        numbers : Numbers
        numbers =
            withClosures (closuresNamed stringAt items) numbers0

        next : Next
        next =
            { next0 | closure = max next0.closure numbers.nextClosure }

        file : File
        file =
            fileOfOpened numbers opened stringAt (List.concatMap .rows items)

        step : ( Int, Maybe UnitFile.Function, List UnitFile.RowRead ) -> ( Tables, Next ) -> ( Tables, Next )
        step ( position, maybeFunction, rows ) (( tables, n ) as acc) =
            case file.specAt position of
                Nothing ->
                    acc

                Just specId ->
                    case ( maybeFunction, rows ) of
                        ( Just function, [ source, inline, optimize, closures, emit ] ) ->
                            ( withLists file specId { offers = function.offers, copies = function.copies, inlined = function.inlined, called = function.called, inline = present inline, emit = present emit } tables, n )
                                |> addRead file specId Rows.sourceD source .source (\table t -> { t | source = table })
                                |> addRead file specId Rows.inlineD inline .inline (\table t -> { t | inline = table })
                                |> addRead file specId Rows.optimizeD optimize .optimize (\table t -> { t | optimize = table })
                                |> addRead file specId Rows.closuresD closures .closures (\table t -> { t | closures = table })
                                |> addRead file specId Rows.emitD emit .emit (\table t -> { t | emit = table })

                        _ ->
                            ( { tables | damaged = Dict.insert specId "unreadable lists" tables.damaged }, n )

        ( tables1, next1 ) =
            List.foldl step ( tables0, next ) read
    in
    ( { numbers | nextClosure = max numbers.nextClosure next1.closure }, tables1, next1 )


{-| The row that was read, if there is one and it could be read.
-}
present : UnitFile.RowRead -> Maybe Stored
present read =
    case read of
        UnitFile.Present item ->
            Just item

        _ ->
            Nothing


{-| Adds a row as it was read from the file of a part. One that cannot be read, in the file or with the numbers of this build, is written down in
`Tables.damaged`.
-}
addRead : File -> Mono.SpecId -> (Codec.Env -> BD.Decoder a) -> UnitFile.RowRead -> (Tables -> Table a) -> (Table a -> Tables -> Tables) -> ( Tables, Next ) -> ( Tables, Next )
addRead file specId decoder read get set (( tables, next ) as acc) =
    case read of
        UnitFile.Absent ->
            acc

        UnitFile.Unreadable ->
            ( { tables | damaged = Dict.insert specId "unreadable row" tables.damaged }, next )

        UnitFile.Present item ->
            case readItem file next decoder item of
                Ok ( row, next1 ) ->
                    ( set (Dict.insert specId row (get tables)) tables, next1 )

                Err why ->
                    ( { tables | damaged = Dict.insert specId why tables.damaged }, next )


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


{-| What the index says of each specialization, arranged as the steps read it (`Given`). No row that is read later changes it, so a build that makes a part of
the program arranges it once for all its rounds. `count` is the number of specializations of the build. `none` has nothing for each of them.
-}
type alias Fixed =
    { count : Int
    , nodes : Array (Maybe RepresentationChoice.Facts)
    , verdicts : Array (Maybe (List ( Int, LambdaHome.Verdict )))
    , calls : Array (Maybe (List Mono.SpecId))
    , ctors : Array (Maybe ())
    , stamps : Dict Mono.SpecId Mono.CallbackStamp
    , chain : Array (Maybe Rows.ChainRow)
    , edges : Array (Maybe (List Mono.SpecId))
    , shows : Array (Maybe MemberArity.Facts)
    , arities : Array (Maybe Int)
    }


{-| Arranges what the index says, from its rows and from its columns (`linksIn`, `linksBeside`).
-}
fixedOf : Int -> Links -> Tables -> Fixed
fixedOf count links rows =
    { count = count
    , nodes = over (Array.repeat count Nothing) rows.adds (\row -> Just { meets = row.meets, ctor = row.ctor })
    , verdicts = over (Array.repeat count Nothing) rows.graph (.lambdas >> List.map (\lambda -> ( lambda.member, lambda.verdict )) >> Just)
    , calls = over (Array.repeat count Nothing) rows.graph .calls
    , ctors = over (Array.repeat count Nothing) rows.chain (.constructor >> Maybe.map (\_ -> ()))
    , stamps = stampsOf rows.chain Dict.empty
    , chain = over (Array.repeat count Nothing) rows.chain Just
    , edges = Array.initialize count links.edges

    -- Of one whose part was not read the closures are not known.
    , shows = Array.initialize count (links.shows >> Maybe.map (\own -> { closures = [], own = own }))
    , arities = Array.initialize count links.arity
    }


{-| Puts what `f` makes of each row of a table in its place in an array.
-}
over : Array (Maybe b) -> Table a -> (a -> Maybe b) -> Array (Maybe b)
over base table f =
    Dict.foldl (\specId row -> Array.set specId (f row)) base table


stampsOf : Table { a | stamp : Maybe Mono.CallbackStamp } -> Dict Mono.SpecId Mono.CallbackStamp -> Dict Mono.SpecId Mono.CallbackStamp
stampsOf table before =
    Dict.foldl
        (\specId row acc ->
            case row.stamp of
                Just stamp ->
                    Dict.insert specId stamp acc

                Nothing ->
                    acc
        )
        before
        table


{-| Arranges the rows as the steps read them: those of the index as `fixed` has them, and those that were read from the parts. `scope` says which of the
specializations the rows are of.
-}
givenOf : GivenRows.Scope -> Fixed -> Tables -> Given
givenOf scope fixed rows =
    let
        all : Table a -> (a -> Maybe b) -> Array (Maybe b)
        all =
            over (Array.repeat fixed.count Nothing)
    in
    { source =
        { nodes = fixed.nodes
        , homeTypes = Dict.foldl (\specId row acc -> Maybe.withDefault acc (Maybe.map (\home -> Dict.insert specId home acc) row.homeType)) Dict.empty rows.source
        , incomplete = Set.empty
        }
    , sources = all rows.source (\row -> Just { meets = row.meets, ctor = row.ctor })
    , rows =
        { verdicts = fixed.verdicts
        , calls = fixed.calls
        , summaries = all rows.inline (.summary >> Just)
        , constructors = all rows.inline .constructor
        , splits = all rows.optimize (.split >> Just)
        , signatures = all rows.optimize .signature
        , instances = all rows.closures (.instances >> Just)
        , arities =
            Dict.foldl
                (\specId row -> Array.set specId (Just { closures = Maybe.withDefault [] (Maybe.map .closures (Dict.get specId rows.closures)), own = row.own }))
                fixed.shows
                rows.optimize
        , callees = all rows.optimize (.callee >> Just)
        , ctors = fixed.ctors
        , scope = scope
        }
    , stamps = stampsOf rows.closures fixed.stamps
    , emit = all rows.emit Just
    , chain = fixed.chain
    , edges = fixed.edges
    , arities = fixed.arities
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
            valuesOf numbers texts rows

        rowsAt : Array Row
        rowsAt =
            Array.fromList rows

        specs : Array (Maybe Mono.SpecId)
        specs =
            Array.fromList (List.map numbers.specOf names)
    in
    { rowAt = \i -> Array.get i rowsAt
    , valAt = \i -> Array.get i vals
    , stringAt = \i -> Array.get i texts
    , plain = \firstVar valAt row -> Codec.plainRow (\hash -> Dict.get hash numbers.members) firstVar texts valAt row
    , specAt = \i -> Array.get i specs |> Maybe.andThen identity
    , numbers = numbers
    }


{-| Returns what each type row of a file is. A row is made of rows before it.
-}
valuesOf : Numbers -> Array String -> List Row -> Array Val
valuesOf numbers texts rows =
    List.foldl (\row acc -> Array.push (valueOfRow numbers texts (\i -> Array.get i acc) row) acc) Array.empty rows


{-| Returns what reads the items of the file of a part as it was opened, of which only the type rows at the positions `wanted` are needed, with those that these are
made of at any depth. No other type row is read. `stringAt` reads a string of the file.
-}
fileOfOpened : Numbers -> UnitFile.File -> (Int -> Maybe String) -> List Int -> File
fileOfOpened numbers opened stringAt wanted =
    let
        memberOf : Int -> Maybe Int
        memberOf hash =
            Dict.get hash numbers.members

        -- A row names only rows before it (`UnitFile.typeRowAt`), so this ends.
        under : Int -> Dict Int Row -> Dict Int Row
        under i found =
            if Dict.member i found then
                found

            else
                case UnitFile.typeRowAt opened i of
                    Just ((Codec.Row _ _ _ kids) as row) ->
                        List.foldl under (Dict.insert i row found) kids

                    Nothing ->
                        found

        rows : Dict Int Row
        rows =
            List.foldl under Dict.empty wanted

        -- A row is made of earlier ones, so those come first.
        vals : Dict Int Val
        vals =
            Dict.foldl
                (\i row acc ->
                    Dict.insert i
                        (if Codec.isOpenRow (\k -> Dict.get k acc) row then
                            VOpen

                         else
                            plainWith memberOf 0 stringAt (\k -> Dict.get k acc) row
                        )
                        acc
                )
                Dict.empty
                rows
    in
    { rowAt = \i -> Dict.get i rows
    , valAt = \i -> Dict.get i vals
    , stringAt = stringAt
    , plain = \firstVar valAt row -> plainWith memberOf firstVar stringAt valAt row
    , specAt = \i -> UnitFile.nameAt opened i |> Maybe.andThen numbers.specOf
    , numbers = numbers
    }


{-| What a row is (`Codec.plainRow`), with its strings read one by one. Only a record and a custom type are made of strings, and such a row gets its
own strings, numbered from 0. One of them that cannot be read makes the row `VBad`.
-}
plainWith : (Int -> Maybe Int) -> Int -> (Int -> Maybe String) -> (Int -> Maybe Val) -> Row -> Val
plainWith memberOf firstVar stringAt valAt ((Codec.Row tag nums strings kids) as row) =
    if tag == 10 || tag == 11 then
        let
            texts : List String
            texts =
                List.filterMap stringAt strings
        in
        if List.length texts == List.length strings then
            Codec.plainRow memberOf firstVar (Array.fromList texts) valAt (Codec.Row tag nums (List.range 0 (List.length texts - 1)) kids)

        else
            VBad

    else
        Codec.plainRow memberOf firstVar Array.empty valAt row


valueOfRow : Numbers -> Array String -> (Int -> Maybe Val) -> Row -> Val
valueOfRow numbers texts valAt row =
    if Codec.isOpenRow valAt row then
        VOpen

    else
        Codec.plainRow (\hash -> Dict.get hash numbers.members) 0 texts valAt row


{-| Reads some items of a file with only the rows that these need. The file is given by its tables, `rows` has the positions of the rows that the items
are made of, at any depth, in order, and `specAt` the numbers of the specializations.
-}
readSome : Numbers -> { rowAt : Int -> Maybe Row, stringAt : Int -> Maybe String, specAt : Int -> Maybe Mono.SpecId } -> List Int -> (Codec.Env -> BD.Decoder a) -> List ( key, Stored ) -> Result String (List ( key, a ))
readSome numbers tables rows decoder items =
    let
        memberOf : Int -> Maybe Int
        memberOf hash =
            Dict.get hash numbers.members

        vals : Dict Int Val
        vals =
            List.foldl
                (\i acc ->
                    case tables.rowAt i of
                        Just row ->
                            Dict.insert i
                                (if Codec.isOpenRow (\k -> Dict.get k acc) row then
                                    VOpen

                                 else
                                    plainWith memberOf 0 tables.stringAt (\k -> Dict.get k acc) row
                                )
                                acc

                        Nothing ->
                            acc
                )
                Dict.empty
                rows

        file : File
        file =
            { rowAt = tables.rowAt
            , valAt = \i -> Dict.get i vals
            , stringAt = tables.stringAt
            , plain = \firstVar valAt row -> plainWith memberOf firstVar tables.stringAt valAt row
            , specAt = tables.specAt
            , numbers = numbers
            }
    in
    List.foldl
        (\( key, item ) ->
            Result.andThen
                (\( acc, next ) -> readItem file next decoder item |> Result.map (\( a, next1 ) -> ( ( key, a ) :: acc, next1 )))
        )
        (Ok ( [], { closure = numbers.nextClosure, var = numbers.nextVar } ))
        items
        |> Result.map Tuple.first


{-| Adds the rows of a part.
-}
addPart : File -> Parts.Part -> Result String ( Tables, Next ) -> Result String ( Tables, Next )
addPart file part start =
    let
        step : ( Int, Parts.SpecRows ) -> Result String ( Tables, Next ) -> Result String ( Tables, Next )
        step ( i, spec ) =
            Result.andThen
                (\( tables, n0 ) ->
                    case file.specAt i of
                        Just specId ->
                            Ok ( withLists file specId spec tables, n0 )
                                |> add file specId Rows.sourceD spec.source .source (\table t -> { t | source = table })
                                |> add file specId Rows.inlineD spec.inline .inline (\table t -> { t | inline = table })
                                |> add file specId Rows.optimizeD spec.optimize .optimize (\table t -> { t | optimize = table })
                                |> add file specId Rows.closuresD spec.closures .closures (\table t -> { t | closures = table })
                                |> add file specId Rows.emitD spec.emit .emit (\table t -> { t | emit = table })
                                |> Result.mapError (\why -> why ++ " of " ++ spec.symbol)

                        Nothing ->
                            Err ("no specialization " ++ spec.symbol)
                )
    in
    List.foldl step start (List.indexedMap Tuple.pair part.specs)


{-| Adds what a part says of a specialization outside its rows. A copy or a reference that this build has no specialization for makes the rows unreadable.
-}
withLists : File -> Mono.SpecId -> { a | offers : Parts.Offers, copies : List Int, inlined : List Int, called : List Int, inline : Maybe Stored, emit : Maybe Stored } -> Tables -> Tables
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
addSegment : File -> Parts.Segment -> Result String ( Tables, Next ) -> Result String ( Tables, Next )
addSegment file segment start =
    let
        step : ( Int, Parts.SpecRow ) -> Result String ( Tables, Next ) -> Result String ( Tables, Next )
        step ( i, spec ) =
            Result.andThen
                (\( tables, n0 ) ->
                    case Maybe.map (\specId -> ( specId, membersAt file.numbers spec.holds )) (file.specAt i) of
                        Just ( _, Err why ) ->
                            Err why

                        Just ( specId, Ok held ) ->
                            Ok
                                ( { tables
                                    | edges =
                                        if spec.live then
                                            Dict.insert specId (List.filterMap file.specAt spec.edges) tables.edges

                                        else
                                            tables.edges
                                    , holds =
                                        if List.isEmpty spec.holds then
                                            tables.holds

                                        else
                                            Dict.insert specId held tables.holds
                                    , shows =
                                        case showsFrom spec.shows of
                                            Just own ->
                                                Dict.insert specId own tables.shows

                                            Nothing ->
                                                tables.shows
                                    , arity =
                                        case arityFrom spec.arity of
                                            Just own ->
                                                Dict.insert specId own tables.arity

                                            Nothing ->
                                                tables.arity
                                  }
                                , n0
                                )
                                |> add file specId Rows.sourceD spec.adds .adds (\table t -> { t | adds = table })
                                |> add file specId Rows.graphD spec.graph .graph (\table t -> { t | graph = table })
                                |> add file specId Rows.chainD spec.chain .chain (\table t -> { t | chain = table })
                                |> Result.mapError (\why -> why ++ " in the index, row " ++ String.fromInt i)

                        Nothing ->
                            Err ("no specialization for row " ++ String.fromInt i ++ " of the index")
                )
    in
    List.foldl step start (List.indexedMap Tuple.pair segment.specs)


{-| What global optimization sees of the arity of a specialization, from the number that the index has for it (`Parts.SpecRow.shows`).
-}
showsFrom : Int -> Maybe (Result String Int)
showsFrom shows =
    case shows of
        0 ->
            Nothing

        1 ->
            Just (Err "define")

        2 ->
            Just (Err "node")

        n ->
            Just (Ok (n - 3))


{-| The number of the parameters of a specialization in the final program, from the number that the index has for it (`Parts.SpecRow.arity`).
-}
arityFrom : Int -> Maybe Int
arityFrom arity =
    if arity > 0 then
        Just (arity - 1)

    else
        Nothing


add : File -> Mono.SpecId -> (Codec.Env -> BD.Decoder a) -> Maybe Stored -> (Tables -> Table a) -> (Table a -> Tables -> Tables) -> Result String ( Tables, Next ) -> Result String ( Tables, Next )
add file specId decoder maybeItem get set acc =
    case ( maybeItem, acc ) of
        ( Just item, Ok ( tables, next ) ) ->
            readItem file next decoder item |> Result.map (\( row, next1 ) -> ( set (Dict.insert specId row (get tables)) tables, next1 ))

        _ ->
            acc


{-| Reads an item of a table that is not in a file yet, or says why it cannot be read. For tests.
-}
readBuilt : Numbers -> Codec.Tables -> (Codec.Env -> BD.Decoder a) -> Codec.Item -> Result String a
readBuilt numbers tables decoder item =
    let
        file : File
        file =
            fileOf numbers (List.reverse tables.rows) (List.reverse tables.strings) []

        -- The closures of the item get names here, which come after the strings of the tables.
        strings : Array String
        strings =
            Array.append (Array.fromList (List.reverse tables.strings)) (Array.fromList (List.map String.fromInt item.uids))

        own : File
        own =
            { file
                | specAt = \i -> List.head (List.drop i item.specs)
                , stringAt = \i -> Array.get i strings
                , numbers = { numbers | closures = Dict.fromList (List.map (\uid -> ( String.fromInt uid, uid )) item.uids) }
            }
    in
    readItem own
        { closure = numbers.nextClosure, var = numbers.nextVar }
        decoder
        { rows = item.rows
        , strings = item.strings
        , specs = List.indexedMap (\i _ -> i) item.specs
        , lambdas = List.indexedMap (\i _ -> List.length tables.strings + i) item.uids
        , vars = item.vars
        , blob = item.blob
        }
        |> Result.map Tuple.first


{-| Reads one item. Type variables get new numbers, which are the same within the item.
-}
readItem : File -> Next -> (Codec.Env -> BD.Decoder a) -> Stored -> Result String ( a, Next )
readItem file next decoder item =
    let
        -- A row is made of rows before it. One that names itself or a later row is not followed there, or this would not end.
        valueOf : Int -> Maybe Val
        valueOf i =
            case file.valAt i of
                Just VOpen ->
                    file.rowAt i
                        |> Maybe.map
                            (file.plain next.var
                                (\kid ->
                                    if kid < i then
                                        valueOf kid

                                    else
                                        Just VBad
                                )
                            )

                found ->
                    found

        -- Whether a row, or one that it is made of, names a member that is not filed.
        namesUnfiled : Int -> Bool
        namesUnfiled i =
            case file.rowAt i of
                Just ((Codec.Row _ _ _ kids) as row) ->
                    Maybe.map (memberAt file.numbers) (Codec.memberHashOf row) == Just NotFiled || List.any (\kid -> kid < i && namesUnfiled kid) kids

                Nothing ->
                    False

        closureOf : Int -> String -> Int
        closureOf k symbol =
            case Dict.get symbol file.numbers.closures of
                Just uid ->
                    uid

                Nothing ->
                    next.closure + k

        lambdas : List String
        lambdas =
            List.filterMap file.stringAt item.lambdas

        closures : Array Int
        closures =
            Array.fromList (List.indexedMap closureOf lambdas)

        specs : List Mono.SpecId
        specs =
            List.filterMap file.specAt item.specs

        strings : List String
        strings =
            List.filterMap file.stringAt item.strings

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

    else if List.length strings /= List.length item.strings || List.length lambdas /= List.length item.lambdas then
        Err "missing string in a row"

    else
        case BD.decode (decoder env) item.blob of
            Just row ->
                Ok ( row, { closure = next.closure + Array.length closures, var = next.var + item.vars } )

            Nothing ->
                if List.any namesUnfiled item.rows then
                    Err notFiled

                else
                    Err "damaged row"
