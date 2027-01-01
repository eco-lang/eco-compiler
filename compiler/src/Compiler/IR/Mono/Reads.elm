module Compiler.IR.Mono.Reads exposing
    ( Read(..), Miss, missed, Asked(..), both
    , SpecTable, ofSpec, derive, noneLoaded, fromAnswers, notLoadedSpec
    , SpecSet, has
    , MemberTable, ofMember, deriveMembers, deriveMembersWhenAsked
    , GlobalTable, ofGlobal, ofAccessor
    , LambdaTable, ofLambda
    , Asks, noAsks, withAsks, countAsks, onlyAsked, lambdasOnlyAsked, inSlice, lambdaInSlice
    , Loaded, loadedOf, partOf, wholeOnly, everything, onlySpecs
    , nodesOf, tablesOf, missedOf, settled, settledWith, withMissed, fromMixed
    , fromAll, fromSome, fromRegistry, candidatesOf, setFromAll, setFromRegistry, loadedOnly, setLoadedOnly, setNoneLoaded, countAll, wholeRows, completeRows
    , membersFromAll, membersMade, membersLoadedOnly, membersExcept, membersNoneLoaded, globalsFromAll, globalsLoadedOnly, globalKey, lambdasFromAll, lambdasLoadedOnly
    , Notes, noNotes, note
    , Noted, noted, known, withMiss, map, andNotes, keepWhole, toLoad, Outcome(..), outcome, everythingLoaded, wholeAnswer, askedText
    )

{-| The tables through which a pass that works on one specialization reads another one.

A build may run a pass on a part of the program only. Then a table can lack the entry of a
specialization for two reasons: the program has no such thing, or this build has not loaded it. To take
the second for the first gives wrong code without an error. So a lookup here has three answers (`Read`),
and there is none that gives a `Maybe` or a default.

**What a pass does with `NotLoaded`.** The answer holds a `Miss`, the name of what was asked for. The
pass writes it down in its `Notes` (`note`) and goes on as it can, to find out what else it needs. What it
returns is a `Noted`: a result with the notes. `outcome` gives the result out only when there are none.
Otherwise it gives the list of what to load before the pass runs on that specialization again. So no
result that was made with a guess is used.

A function within a pass that asks and gives something back returns a `Noted` too, and not a pair of a result and notes. Who
calls it can only get at the result with the notes in hand (`andNotes`), or within another `Noted` (`map`).

**Who makes a table says what is loaded.** `Nothing` in the nodes of a program means that the program has no such
specialization, or that it is not loaded. So every maker of a table takes a `Loaded`. The graph has it (`loadedOf`), from where the graph was
put together. A pass or a maker of tables hands on the one it was given. It never says itself that all is loaded: `everything` is for tests.
The registry is another matter. Every build knows of every specialization that there is one, its global and its symbol, so tables made from these alone take none (`fromRegistry`). Its type can be
missing (`Registry.Unfiled`): what is made from types says so (`candidatesOf`).

**Two rules for the code that asks**, which `test/scripts/check-whole-program-reads.py` checks where it can:

  - A `case` on a `Read` names all three answers. It has no `_` branch, and it uses the `Miss`.
  - A function that asks returns what it noted on every path, also when it has no result. One that returns
    `Maybe ( a, state )` loses the notes on `Nothing`. It returns `( Maybe a, state )` instead, or a `Read`.

**Code generation does not take notes.** The slice of an output unit (`Compiler.GenerateMlir.Slices`) asks for everything that
the code of the unit is made from, and notes what is not loaded. A unit is only generated when nothing is missing. So
`inSlice` and `lambdaInSlice`, by which code generation reads, crash on what is not loaded: the slice should have asked for it.
`onlyAsked` makes the table that answers a unit nothing but what its slice asked for, which shows that this holds.

The functions of the three groups that start with `Loaded`, `fromAll` and `membersFromAll` are for the steps that go over the
whole program, and so are `everythingLoaded` and `wholeAnswer`, which crash on what is not loaded. A build that skips
work must never come to these two. The script has the lists of the modules that may use them.

**A build that runs the passes on a part of the program** puts its graph together with `nodesOf`. The steps that run a pass on each
node give its result to `settled`. When something was not loaded for a node, they keep it as it was and write down in the graph what was
missing (`withMissed`, `Compiler.MonoOpt.EachNode`). Who runs the passes looks there after each step (`missedOf`), loads what is named, and starts again. With a
graph of the whole program `settled` crashes as `everythingLoaded` does.

@docs Read, Miss, missed, Asked, both
@docs SpecTable, ofSpec, derive, noneLoaded, fromAnswers, notLoadedSpec
@docs SpecSet, has
@docs MemberTable, ofMember, deriveMembers, deriveMembersWhenAsked
@docs GlobalTable, ofGlobal, ofAccessor
@docs LambdaTable, ofLambda
@docs Asks, noAsks, withAsks, countAsks, onlyAsked, lambdasOnlyAsked, inSlice, lambdaInSlice
@docs Loaded, loadedOf, partOf, wholeOnly, everything, onlySpecs
@docs nodesOf, tablesOf, missedOf, settled, settledWith, withMissed, fromMixed
@docs fromAll, fromSome, fromRegistry, candidatesOf, setFromAll, setFromRegistry, loadedOnly, setLoadedOnly, setNoneLoaded, countAll, wholeRows, completeRows
@docs membersFromAll, membersMade, membersLoadedOnly, membersExcept, membersNoneLoaded, globalsFromAll, globalsLoadedOnly, globalKey, lambdasFromAll, lambdasLoadedOnly
@docs Notes, noNotes, note
@docs Noted, noted, known, withMiss, map, andNotes, keepWhole, toLoad, Outcome, outcome, everythingLoaded, wholeAnswer, askedText

-}

import Array exposing (Array)
import Compiler.Core.Name exposing (Name)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono exposing (Global(..), MonoGraph(..), MonoType, SpecId, SpecializationRegistry)
import Compiler.IR.Mono.Loaded as Loaded
import Compiler.IR.Mono.Registry as Registry
import Data.BitSet as BitSet exposing (BitSet)
import Dict exposing (Dict)
import Set exposing (Set)
import System.Crash



-- ====== ANSWERS ======


{-| The answer to a question about another specialization: what was asked for, or that the program has
no such thing, or that it may have it and this build has not loaded it.
-}
type Read a
    = Known a
    | Absent
    | NotLoaded Miss


{-| What was asked for and is not loaded. Only a lookup makes one.
-}
type Miss
    = Miss Asked (List Asked)


{-| One thing to load: the name of the table that was asked, and the specialization, the member of a lambda
set (`Compiler.IR.Mono.LSet`), the global (by its `globalKey`) or the closure (by the number in its
`Compiler.IR.Mono.LambdaId`) that it was asked for.
-}
type Asked
    = OfSpec String SpecId
    | OfMember String Int
    | OfGlobal String ( String, String )
    | OfLambda String Int


{-| Returns what to load.
-}
missed : Miss -> List Asked
missed (Miss first others) =
    first :: others


{-| Returns the miss of everything that either is about, for an answer that needs both.
-}
both : Miss -> Miss -> Miss
both (Miss first others) other =
    Miss first (others ++ missed other)



-- ====== TABLES ======


{-| Something about each specialization that has it, by SpecId. The first field is the table's name.

`rows` holds the answers themselves, so that a lookup makes nothing. The last field says what a SpecId
beyond them stands for: with `True`, that there is no such specialization.

`OnlyAsked` is the table within it as the unit with that label may read it: only the specializations in the set, which are
those that its slice asked for.

-}
type SpecTable a
    = SpecTable String (Array (Read a)) Bool
    | OnlyAsked String (Set Int) (SpecTable a)


{-| Returns what the table has for a specialization.
-}
ofSpec : SpecId -> SpecTable a -> Read a
ofSpec specId table =
    case table of
        SpecTable name rows complete ->
            case Array.get specId rows of
                Just answer ->
                    answer

                Nothing ->
                    if complete then
                        Absent

                    else
                        NotLoaded (Miss (OfSpec name specId) [])

        OnlyAsked _ asked inner ->
            if Set.member specId asked then
                ofSpec specId inner

            else
                NotLoaded (Miss (OfSpec (nameOf inner) specId) [])


nameOf : SpecTable a -> String
nameOf table =
    case table of
        SpecTable name _ _ ->
            name

        OnlyAsked _ _ inner ->
            nameOf inner


{-| Returns the table with the name `name` of a build that has loaded nothing of it.
-}
noneLoaded : String -> SpecTable a
noneLoaded name =
    SpecTable name Array.empty False


{-| Returns the table with the name `name` that has these answers, by SpecId, for a program that has no other specialization. It is for a build
that knows of each specialization by itself whether what the table has of it is loaded.
-}
fromAnswers : String -> Array (Read a) -> SpecTable a
fromAnswers name answers =
    SpecTable name answers True


{-| The answer of the table with the name `name` for a specialization that is not loaded.
-}
notLoadedSpec : String -> SpecId -> Read a
notLoadedSpec name specId =
    NotLoaded (Miss (OfSpec name specId) [])


{-| Returns the table of what `f` makes of each entry. `f` may ask other tables. When they have not
loaded something, it returns that `NotLoaded`, and who asks the new table is then told what is
missing there. What is absent or not loaded stays so.
-}
derive : (SpecId -> a -> Read b) -> SpecTable a -> SpecTable b
derive f table =
    case table of
        SpecTable name rows complete ->
            SpecTable name
                (Array.indexedMap
                    (\specId answer ->
                        case answer of
                            Known a ->
                                f specId a

                            Absent ->
                                Absent

                            NotLoaded miss ->
                                NotLoaded miss
                    )
                    rows
                )
                complete

        OnlyAsked unit asked inner ->
            OnlyAsked unit asked (derive f inner)


{-| A set of specializations. Of a specialization that is in all the sets of the last field it is known whether it is in the
set.
-}
type SpecSet
    = SpecSet String BitSet (List BitSet)


{-| Returns whether a specialization is in the set: `Known ()` or `Absent`.
-}
has : SpecId -> SpecSet -> Read ()
has specId (SpecSet name members loaded) =
    if not (List.all (BitSet.member specId) loaded) then
        NotLoaded (Miss (OfSpec name specId) [])

    else if BitSet.member specId members then
        Known ()

    else
        Absent


{-| Something about each member of a lambda set that has it, by member. A member stands for one source function
wherever it is compiled, so a row is about the whole program, also when it is made from closures: a part of the
program can only give a part of it.

The last field is the name to load a member under that has no row, and `Nothing` when the program has nothing for
such a member.

`MembersWhenAsked` is a table that finds its answer for a member when it is asked (`deriveMembersWhenAsked`). Two such tables cannot be compared.

-}
type MemberTable a
    = MemberTable (Dict Int (Read a)) (Maybe String)
    | MembersWhenAsked (Int -> Read a)


{-| Returns what the table has for a member.
-}
ofMember : Int -> MemberTable a -> Read a
ofMember member table =
    case table of
        MemberTable rows rest ->
            case Dict.get member rows of
                Just answer ->
                    answer

                Nothing ->
                    case rest of
                        Nothing ->
                            Absent

                        Just name ->
                            NotLoaded (Miss (OfMember name member) [])

        MembersWhenAsked answer ->
            answer member


{-| Whether the table has a row for the member. One that answers when it is asked has one for every member.
-}
hasMember : Int -> MemberTable a -> Bool
hasMember member table =
    case table of
        MemberTable rows _ ->
            Dict.member member rows

        MembersWhenAsked _ ->
            True


{-| The name to load a member under that has no row, if the table has one.
-}
restOfMembers : MemberTable a -> Maybe String
restOfMembers table =
    case table of
        MemberTable _ rest ->
            rest

        MembersWhenAsked _ ->
            Nothing


{-| Returns the table of what `f` makes of the answers of two tables, for each member that one of them has a row
for. For any other member it answers what is not loaded in the first of the two that has not loaded everything.
-}
deriveMembers : (Int -> Read a -> Read b -> Read c) -> MemberTable a -> MemberTable b -> MemberTable c
deriveMembers f a b =
    case ( a, b ) of
        ( MemberTable rowsA restA, MemberTable rowsB restB ) ->
            let
                row : Int -> Dict Int (Read c) -> Dict Int (Read c)
                row member =
                    Dict.insert member (f member (ofMember member a) (ofMember member b))
            in
            MemberTable
                (Dict.merge
                    (\member _ -> row member)
                    (\member _ _ -> row member)
                    (\member _ -> row member)
                    rowsA
                    rowsB
                    Dict.empty
                )
                (case restA of
                    Just _ ->
                        restA

                    Nothing ->
                        restB
                )

        _ ->
            deriveMembersWhenAsked f a b


{-| Returns a table that answers for every member what the table of `deriveMembers` answers, and finds the answer when the member is asked for. This is
for a table of which few members are asked: the other makes an answer for every member that has a row.
-}
deriveMembersWhenAsked : (Int -> Read a -> Read b -> Read c) -> MemberTable a -> MemberTable b -> MemberTable c
deriveMembersWhenAsked f a b =
    MembersWhenAsked
        (\member ->
            if hasMember member a || hasMember member b then
                f member (ofMember member a) (ofMember member b)

            else
                case restOfMembers a of
                    Just name ->
                        NotLoaded (Miss (OfMember name member) [])

                    Nothing ->
                        case restOfMembers b of
                            Just name ->
                                NotLoaded (Miss (OfMember name member) [])

                            Nothing ->
                                Absent
        )


{-| Something about each global that has it. A row is about all the specializations of the global in the whole
program. The last field is as that of `MemberTable`.
-}
type GlobalTable a
    = GlobalTable (Dict ( String, String ) (Read a)) (Maybe String)


{-| Returns what the table has for the global with this name in this module.
-}
ofGlobal : ModuleName.Canonical -> Name -> GlobalTable a -> Read a
ofGlobal home name =
    ofKey (globalKey (Global home name))


{-| Returns what the table has for the function that reads this field of a record, which belongs to no module.
-}
ofAccessor : Name -> GlobalTable a -> Read a
ofAccessor field =
    ofKey (globalKey (Accessor field))


ofKey : ( String, String ) -> GlobalTable a -> Read a
ofKey key (GlobalTable rows rest) =
    case Dict.get key rows of
        Just answer ->
            answer

        Nothing ->
            case rest of
                Nothing ->
                    Absent

                Just table ->
                    NotLoaded (Miss (OfGlobal table key) [])


{-| Returns the key of a global in the tables: its module, as `ModuleName.toComparableCanonical` writes it, and its name. For
the function that reads a field, the first is empty.
-}
globalKey : Global -> ( String, String )
globalKey global =
    case global of
        Global home name ->
            ( ModuleName.toComparableCanonical home, name )

        Accessor field ->
            ( "", field )


{-| Something about each closure that has it, by the number in its `Compiler.IR.Mono.LambdaId`. That is one closure of one
specialization, so an entry is made from that specialization alone. `Nothing` in the last field says that all closures of the
program are loaded.
-}
type LambdaTable a
    = LambdaTable (Dict Int a) (Maybe Part)


{-| The closures of a table that are loaded, and the name to load the others under. `unit` is the label of the output unit
whose slice asked for them, or empty.
-}
type alias Part =
    { name : String
    , unit : String
    , loaded : Set Int
    }


{-| Returns what the table has for the closure with this number.
-}
ofLambda : Int -> LambdaTable a -> Read a
ofLambda uid (LambdaTable rows part) =
    let
        loadedRow : () -> Read a
        loadedRow () =
            case Dict.get uid rows of
                Just a ->
                    Known a

                Nothing ->
                    Absent
    in
    case part of
        Nothing ->
            loadedRow ()

        Just { name, loaded } ->
            if Set.member uid loaded then
                loadedRow ()

            else
                NotLoaded (Miss (OfLambda name uid) [])



-- ====== WHAT A SLICE ASKED FOR ======


{-| What the slice of an output unit has asked for, by the name of the table.
-}
type Asks
    = Asks (Dict String (Set Int))


{-| Nothing asked for.
-}
noAsks : Asks
noAsks =
    Asks Dict.empty


{-| Adds what is to be loaded, as `toLoad` gives it. Crashes on a member or a global, which no slice asks for.
-}
withAsks : List Asked -> Asks -> Asks
withAsks more (Asks byTable) =
    let
        add : Asked -> Dict String (Set Int) -> Dict String (Set Int)
        add asked acc =
            case asked of
                OfSpec table specId ->
                    insert table specId acc

                OfLambda table uid ->
                    insert table uid acc

                OfMember _ _ ->
                    System.Crash.crash ("Reads.withAsks: " ++ askedText asked)

                OfGlobal _ _ ->
                    System.Crash.crash ("Reads.withAsks: " ++ askedText asked)

        insert : String -> Int -> Dict String (Set Int) -> Dict String (Set Int)
        insert table key acc =
            Dict.insert table (Set.insert key (Maybe.withDefault Set.empty (Dict.get table acc))) acc
    in
    Asks (List.foldl add byTable more)


{-| Returns how many entries were asked for, over all tables.
-}
countAsks : Asks -> Int
countAsks (Asks byTable) =
    Dict.foldl (\_ keys total -> Set.size keys + total) 0 byTable


{-| Returns the table as the unit with the label `unit` may read it when its slice has asked for `asks`: anything else is not
loaded.
-}
onlyAsked : String -> Asks -> SpecTable a -> SpecTable a
onlyAsked unit (Asks byTable) table =
    OnlyAsked unit (Maybe.withDefault Set.empty (Dict.get (nameOf table) byTable)) table


{-| Does for a table of closures with the name `name` what `onlyAsked` does.
-}
lambdasOnlyAsked : String -> String -> Asks -> LambdaTable a -> LambdaTable a
lambdasOnlyAsked name unit (Asks byTable) (LambdaTable rows _) =
    LambdaTable rows (Just { name = name, unit = unit, loaded = Maybe.withDefault Set.empty (Dict.get name byTable) })


{-| Returns what the table has for a specialization that the slice of the unit in work has asked for: `Nothing` means that the
program has no such thing. It is for code generation only, which reads nothing else. Crashes on what is not loaded, since the
slice then does not cover the read, and a change there would not change the key of the unit.
-}
inSlice : SpecId -> SpecTable a -> Maybe a
inSlice specId table =
    case ofSpec specId table of
        Known a ->
            Just a

        Absent ->
            Nothing

        NotLoaded miss ->
            case table of
                OnlyAsked unit _ _ ->
                    notInSlice unit miss

                SpecTable _ _ _ ->
                    notInSlice "" miss


{-| Does for a closure what `inSlice` does.
-}
lambdaInSlice : Int -> LambdaTable a -> Maybe a
lambdaInSlice uid ((LambdaTable _ part) as table) =
    case ofLambda uid table of
        Known a ->
            Just a

        Absent ->
            Nothing

        NotLoaded miss ->
            notInSlice (Maybe.withDefault "" (Maybe.map .unit part)) miss


notInSlice : String -> Miss -> a
notInSlice unit miss =
    System.Crash.crash
        ("slice guard: the code of the unit "
            ++ (if unit == "" then
                    "in work"

                else
                    unit
               )
            ++ " reads the "
            ++ String.join ", " (List.map askedText (missed miss))
            ++ ", which its slice did not ask for (CGEN_124)"
        )



-- ====== WHOLE-PROGRAM STEPS ======


{-| Which specializations of a program are loaded.
-}
type Loaded
    = Loaded Int (Maybe BitSet)


{-| Returns what is loaded of a graph.
-}
loadedOf : MonoGraph -> Loaded
loadedOf (MonoGraph { nodes, loaded }) =
    Loaded (Array.length nodes) (Loaded.loadedSpecs loaded)


{-| Returns the graph as a build has it that has loaded only these specializations, of those that the graph has loaded.
-}
partOf : BitSet -> MonoGraph -> MonoGraph
partOf specs (MonoGraph g) =
    let
        isIn : SpecId -> Bool
        isIn specId =
            BitSet.member specId specs && Loaded.isLoaded specId g.loaded

        both_ : BitSet
        both_ =
            List.foldl
                (\specId acc ->
                    if isIn specId then
                        BitSet.insertGrowing specId acc

                    else
                        acc
                )
                BitSet.empty
                (List.range 0 (Array.length g.nodes - 1))
    in
    MonoGraph
        { g
            | loaded = Loaded.only both_
            , nodes =
                Array.indexedMap
                    (\specId node ->
                        if BitSet.member specId both_ then
                            node

                        else
                            Nothing
                    )
                    g.nodes
        }


{-| Returns the graph as a build has it that has made the whole program in the monomorphizer and has loaded the nodes of these
specializations only, of those that the graph has loaded. What the graph says of the whole program stays: the registry, the constructors, the members
of the lambda sets and what is known of the lambdas (`tablesOf`).
-}
nodesOf : BitSet -> MonoGraph -> MonoGraph
nodesOf specs (MonoGraph g) =
    let
        both_ : BitSet
        both_ =
            List.foldl
                (\specId acc ->
                    if BitSet.member specId specs && Loaded.isLoaded specId g.loaded then
                        BitSet.insertGrowing specId acc

                    else
                        acc
                )
                BitSet.empty
                (List.range 0 (Array.length g.nodes - 1))
    in
    MonoGraph
        { g
            | loaded =
                if Loaded.tablesWhole g.loaded then
                    Loaded.nodesOnly both_

                else
                    Loaded.only both_
            , nodes =
                Array.indexedMap
                    (\specId node ->
                        if BitSet.member specId both_ then
                            node

                        else
                            Nothing
                    )
                    g.nodes
        }


{-| Returns what is loaded of the tables that came with the graph from the monomorphizer and say something of the whole program, such as
what a member of a lambda set stands for. A graph can have all of these and the nodes of a part of the program only (`nodesOf`).
-}
tablesOf : MonoGraph -> Loaded
tablesOf ((MonoGraph { nodes, loaded }) as graph) =
    if Loaded.tablesWhole loaded then
        Loaded (Array.length nodes) Nothing

    else
        loadedOf graph


{-| Returns what the passes asked for of a graph with a part of the program and did not get, each once.
-}
missedOf : MonoGraph -> List Asked
missedOf (MonoGraph { loaded }) =
    List.map
        (\asked ->
            case asked of
                Loaded.MissedSpec table specId ->
                    OfSpec table specId

                Loaded.MissedMember table member ->
                    OfMember table member

                Loaded.MissedGlobal table global ->
                    OfGlobal table global

                Loaded.MissedLambda table uid ->
                    OfLambda table uid
        )
        (Loaded.missed loaded)
        |> List.foldl (\asked acc -> Dict.insert (askedText asked) asked acc) Dict.empty
        |> Dict.values


{-| Gives the result of a pass on one specialization out, for the steps that run a pass on each node of a graph in turn: the result, or what
was not loaded for it. A result that something was missing for is not to be used: the step keeps what it had before, and writes down what was missing
(`withMissed`).

With a graph of the whole program nothing can be missing, and this crashes as `everythingLoaded` does.

-}
settled : MonoGraph -> Noted a -> Result (List Asked) a
settled (MonoGraph g) =
    settledWith g.loaded


{-| Does what `settled` does, given what the graph says is loaded of it.
-}
settledWith : Loaded.Loaded -> Noted a -> Result (List Asked) a
settledWith loaded ((Noted _ a) as result) =
    case toLoad result of
        [] ->
            Ok a

        missing ->
            if Loaded.loadedSpecs loaded == Nothing then
                System.Crash.crash ("Reads.settled: not loaded: " ++ String.join ", " (List.map askedText missing))

            else
                Err missing


{-| Writes down in a graph with a part of the program what a pass asked for and did not get (`missedOf`).
-}
withMissed : List Asked -> MonoGraph -> MonoGraph
withMissed missing (MonoGraph g) =
    if List.isEmpty missing then
        MonoGraph g

    else
        MonoGraph
            { g
                | loaded =
                    Loaded.withMissed
                        (List.map
                            (\asked ->
                                case asked of
                                    OfSpec table specId ->
                                        Loaded.MissedSpec table specId

                                    OfMember table member ->
                                        Loaded.MissedMember table member

                                    OfGlobal table global ->
                                        Loaded.MissedGlobal table global

                                    OfLambda table uid ->
                                        Loaded.MissedLambda table uid
                            )
                            missing
                        )
                        g.loaded
            }


{-| All the specializations of a program are loaded. `count` is their number, with those that have no node.
-}
everything : Int -> Loaded
everything count =
    Loaded count Nothing


{-| Of the `count` specializations of a program only those in the set are loaded.
-}
onlySpecs : Int -> BitSet -> Loaded
onlySpecs count specs =
    Loaded count (Just specs)


{-| Returns what is loaded of a table whose every row is made from all specializations, such as which functions are recursive:
everything or nothing.
-}
wholeOnly : Loaded -> Loaded
wholeOnly (Loaded count some) =
    Loaded count (Maybe.map (\_ -> BitSet.empty) some)


{-| Returns the table with the name `name` of `rows`, by SpecId. `Nothing` there means that the program has no such thing if the
specialization is loaded, and else that it is not loaded, which is also so when `rows` ends before the last specialization.
-}
fromAll : Loaded -> String -> Array (Maybe a) -> SpecTable a
fromAll (Loaded count some) name rows =
    let
        notLoaded : SpecId -> Read a
        notLoaded specId =
            NotLoaded (Miss (OfSpec name specId) [])

        ofRow : Maybe a -> Read a
        ofRow row =
            case row of
                Just a ->
                    Known a

                Nothing ->
                    Absent

        answers : Array (Read a)
        answers =
            case some of
                Nothing ->
                    Array.map ofRow rows

                Just specs ->
                    Array.indexedMap
                        (\specId row ->
                            if BitSet.member specId specs then
                                ofRow row

                            else
                                notLoaded specId
                        )
                        rows

        given : Int
        given =
            Array.length rows
    in
    SpecTable name
        (if given < count then
            Array.append answers (Array.initialize (count - given) (\i -> notLoaded (given + i)))

         else
            answers
        )
        (some == Nothing)


{-| Returns the table with the name `name` of `rows`, by SpecId, for a build that has the nodes of a part of the program and rows of an earlier build
for others. `loaded` is what is loaded of the graph.

A specialization is the build's own when it is in `own` or has a number from `from` on. Its row is made from its node, so `Nothing` means what
it does for `fromAll`. One with a number from `given` on was made by a step after the monomorphizer: without a node it is not in the program at
this step, whatever the earlier build had. Of any other specialization the row is that of the earlier build if it is in `read`, where `Nothing` means that
the earlier build had no such thing, and else it is not loaded.

-}
fromMixed : Loaded -> { own : BitSet, given : Int, from : Int, read : BitSet } -> String -> Array (Maybe a) -> SpecTable a
fromMixed (Loaded count some) mixed name rows =
    let
        notLoaded : SpecId -> Read a
        notLoaded specId =
            NotLoaded (Miss (OfSpec name specId) [])

        ofRow : Maybe a -> Read a
        ofRow row =
            case row of
                Just a ->
                    Known a

                Nothing ->
                    Absent

        hasNode : SpecId -> Bool
        hasNode specId =
            case some of
                Nothing ->
                    True

                Just specs ->
                    BitSet.member specId specs

        answer : SpecId -> Maybe a -> Read a
        answer specId row =
            if specId >= mixed.from || BitSet.member specId mixed.own then
                if hasNode specId || specId >= mixed.given then
                    ofRow row

                else
                    notLoaded specId

            else if BitSet.member specId mixed.read then
                ofRow row

            else
                notLoaded specId

        given : Int
        given =
            Array.length rows
    in
    SpecTable name
        (if given < count then
            Array.append (Array.indexedMap answer rows) (Array.initialize (count - given) (\i -> answer (given + i) Nothing))

         else
            Array.indexedMap answer rows
        )
        False


{-| Returns the table with the name `name` of `rows`, by SpecId, that were made from what a registry says of every specialization: that there is one, its global
(`Registry.globals`) and its symbol, but not its type (`Registry.Unfiled`). A build knows this of all of them, also when it has not loaded all nodes. So a missing row means that there is no such specialization, or that the registry says no such thing of it.
-}
fromRegistry : SpecializationRegistry -> String -> Array (Maybe a) -> SpecTable a
fromRegistry registry =
    fromAll (everything registry.nextId)


{-| Returns the table with the name `name` of what `one` makes of each specialization of a global, the one with the greatest SpecId first. When this build
has not read the type of some of them, the answer names all of these.
-}
candidatesOf : String -> (SpecId -> MonoType -> a) -> SpecializationRegistry -> GlobalTable (List a)
candidatesOf name one registry =
    let
        put : Global -> (Read (List a) -> Read (List a)) -> Dict ( String, String ) (Read (List a)) -> Dict ( String, String ) (Read (List a))
        put global f =
            Dict.update (globalKey global) (Maybe.withDefault Absent >> f >> Just)

        add : SpecId -> Registry.Entry -> Dict ( String, String ) (Read (List a)) -> Dict ( String, String ) (Read (List a))
        add specId entry acc =
            case entry of
                Registry.Filed global monoType ->
                    put global
                        (\found ->
                            case found of
                                Known others ->
                                    Known (one specId monoType :: others)

                                Absent ->
                                    Known [ one specId monoType ]

                                NotLoaded miss ->
                                    NotLoaded miss
                        )
                        acc

                Registry.Unfiled global ->
                    put global
                        (\found ->
                            case found of
                                NotLoaded (Miss first others) ->
                                    NotLoaded (Miss (OfSpec name specId) (first :: others))

                                _ ->
                                    NotLoaded (Miss (OfSpec name specId) [])
                        )
                        acc

                Registry.NoSpec ->
                    acc
    in
    GlobalTable
        (List.foldl (\specId acc -> add specId (Registry.entryAt specId registry) acc) Dict.empty (List.range 0 (Registry.size registry - 1)))
        Nothing


{-| Does for a set what `fromRegistry` does.
-}
setFromRegistry : SpecializationRegistry -> String -> BitSet -> SpecSet
setFromRegistry registry =
    setFromAll (everything registry.nextId)


{-| Returns the table with the name `name` of what `row` gives for each SpecId of the program. `Nothing` means what it does for
`fromAll`.
-}
fromSome : Loaded -> String -> (SpecId -> Maybe a) -> SpecTable a
fromSome ((Loaded count _) as loaded) name row =
    fromAll loaded name (Array.initialize count row)


{-| Returns the set with the name `name` and these members. Of a specialization that is not loaded it is not known whether it is
in the set.
-}
setFromAll : Loaded -> String -> BitSet -> SpecSet
setFromAll (Loaded _ some) name members =
    SpecSet name members (Maybe.withDefault [] (Maybe.map List.singleton some))


{-| Returns the table as a build has it that has loaded only the specializations `loaded`.
-}
loadedOnly : BitSet -> SpecTable a -> SpecTable a
loadedOnly loaded table =
    case table of
        SpecTable name rows _ ->
            SpecTable name
                (Array.indexedMap
                    (\specId answer ->
                        if BitSet.member specId loaded then
                            answer

                        else
                            NotLoaded (Miss (OfSpec name specId) [])
                    )
                    rows
                )
                False

        OnlyAsked unit asked inner ->
            OnlyAsked unit asked (loadedOnly loaded inner)


{-| Returns the set with the name `name` of a build that has loaded nothing of it.
-}
setNoneLoaded : String -> SpecSet
setNoneLoaded name =
    SpecSet name BitSet.empty [ BitSet.empty ]


{-| Returns the set as a build has it that has loaded only the specializations `loaded`, and of those only what the set has loaded.
-}
setLoadedOnly : BitSet -> SpecSet -> SpecSet
setLoadedOnly loaded (SpecSet name members before) =
    SpecSet name members (loaded :: before)


{-| Returns how many entries the table has. Crashes when one is not loaded (`wholeRows`).
-}
countAll : SpecTable a -> Int
countAll =
    wholeRows >> List.length


{-| Returns each specialization that has an entry with it, by SpecId. Crashes when one is not loaded. It is for a decision
that needs the rows of the whole program. A build that skips work makes it from a row for each specialization too, but
takes most of them from an earlier build.
-}
wholeRows : SpecTable a -> List ( SpecId, a )
wholeRows table =
    case completeRows table of
        Ok rows ->
            rows

        Err missing ->
            System.Crash.crash ("Reads.wholeRows: not loaded: " ++ missing)


{-| Returns what `wholeRows` does, or as text what is not loaded. A table with nothing loaded has no rows to give, and neither has
one that a unit may read for its slice alone.
-}
completeRows : SpecTable a -> Result String (List ( SpecId, a ))
completeRows table =
    case table of
        SpecTable name _ False ->
            Err ("some of the table " ++ name)

        SpecTable _ rows True ->
            Array.foldr
                (\answer ( specId, acc ) ->
                    ( specId - 1
                    , case ( acc, answer ) of
                        ( Err _, _ ) ->
                            acc

                        ( Ok found, Known a ) ->
                            Ok (( specId, a ) :: found)

                        ( Ok _, Absent ) ->
                            acc

                        ( Ok _, NotLoaded miss ) ->
                            Err (String.join ", " (List.map askedText (missed miss)))
                    )
                )
                ( Array.length rows - 1, Ok [] )
                rows
                |> Tuple.second

        OnlyAsked unit _ inner ->
            Err ("the unit " ++ unit ++ " may not read all of the table " ++ nameOf inner)


{-| Returns the table of `rows`, which must have every member for which the program has such a thing. When a part of the program
is not loaded, nothing of the table is: any member can have more there.
-}
membersFromAll : Loaded -> String -> Dict Int a -> MemberTable a
membersFromAll loaded name rows =
    membersMade loaded name (\() -> rows)


{-| Returns the same for rows that are made by a walk over the whole program. The walk is not made when only a part is loaded.
-}
membersMade : Loaded -> String -> (() -> Dict Int a) -> MemberTable a
membersMade (Loaded _ some) name rows =
    case some of
        Nothing ->
            MemberTable (Dict.map (\_ -> Known) (rows ())) Nothing

        Just _ ->
            membersNoneLoaded name


{-| Returns the table as a build has it that has loaded only the members `loaded`. The others are to be loaded
under `name`.
-}
membersLoadedOnly : String -> Set Int -> MemberTable a -> MemberTable a
membersLoadedOnly name loaded table =
    MemberTable (Set.foldl (\member -> Dict.insert member (ofMember member table)) Dict.empty loaded) (Just name)


{-| Returns the table as a build has it that has loaded everything of it but what the program says of the members `missing`. These are to be
loaded under `name`.
-}
membersExcept : String -> Set Int -> MemberTable a -> MemberTable a
membersExcept name missing table =
    case table of
        MemberTable rows rest ->
            MemberTable (Set.foldl (\member -> Dict.insert member (NotLoaded (Miss (OfMember name member) []))) rows missing) rest

        MembersWhenAsked answer ->
            MembersWhenAsked
                (\member ->
                    if Set.member member missing then
                        NotLoaded (Miss (OfMember name member) [])

                    else
                        answer member
                )


{-| Returns the table with the name `name` of a build that has loaded nothing of it.
-}
membersNoneLoaded : String -> MemberTable a
membersNoneLoaded name =
    MemberTable Dict.empty (Just name)


{-| Returns the table of `rows`, which must have every global for which the program has such a thing, by its `globalKey`. When a
part of the program is not loaded, nothing of the table is.
-}
globalsFromAll : Loaded -> String -> Dict ( String, String ) a -> GlobalTable a
globalsFromAll (Loaded _ some) name rows =
    case some of
        Nothing ->
            GlobalTable (Dict.map (\_ -> Known) rows) Nothing

        Just _ ->
            GlobalTable Dict.empty (Just name)


{-| Returns the table as a build has it that has loaded only the globals `loaded`. The others are to be loaded
under `name`.
-}
globalsLoadedOnly : String -> Set ( String, String ) -> GlobalTable a -> GlobalTable a
globalsLoadedOnly name loaded table =
    GlobalTable (Set.foldl (\key -> Dict.insert key (ofKey key table)) Dict.empty loaded) (Just name)


{-| Returns the table of `rows`, which must have every closure of what is loaded for which the program has such a thing. When a part
of the program is not loaded, only the closures that have a row are.
-}
lambdasFromAll : Loaded -> String -> Dict Int a -> LambdaTable a
lambdasFromAll (Loaded _ some) name rows =
    LambdaTable rows (Maybe.map (\_ -> { name = name, unit = "", loaded = Set.fromList (Dict.keys rows) }) some)


{-| Returns the table as a build has it that has loaded only the closures `loaded`. The others are to be loaded under `name`.
-}
lambdasLoadedOnly : String -> Set Int -> LambdaTable a -> LambdaTable a
lambdasLoadedOnly name loaded (LambdaTable rows part) =
    LambdaTable rows
        (Just
            { name = name
            , unit = ""
            , loaded =
                case part of
                    Nothing ->
                        loaded

                    Just before ->
                        Set.intersect before.loaded loaded
            }
        )



-- ====== NOTES ======


{-| What a pass has asked for and not got.
-}
type Notes
    = Notes (List Miss)


{-| No notes.
-}
noNotes : Notes
noNotes =
    Notes []


{-| Writes a miss down.
-}
note : Miss -> Notes -> Notes
note miss (Notes misses) =
    Notes (miss :: misses)


{-| The result of a pass on one specialization, with what it asked for and did not get.
-}
type Noted a
    = Noted Notes a


{-| Returns a result with the notes that were made on the way to it.
-}
noted : Notes -> a -> Noted a
noted =
    Noted


{-| Returns a result on the way to which nothing was missing.
-}
known : a -> Noted a
known =
    Noted noNotes


{-| Writes down something more that is not loaded.
-}
withMiss : Miss -> Noted a -> Noted a
withMiss miss (Noted notes a) =
    Noted (note miss notes) a


{-| Applies a function to the result.
-}
map : (a -> b) -> Noted a -> Noted b
map f (Noted notes a) =
    Noted notes (f a)


{-| Gives `use` a result, and its notes together with those there were before. What `use` makes of the result is only right
together with these notes.
-}
andNotes : Notes -> (a -> Notes -> b) -> Noted a -> b
andNotes (Notes before) use (Noted (Notes misses) a) =
    use a (Notes (misses ++ before))


{-| Keeps a result under a key, for others that ask for the same, unless something was not loaded for it.
-}
keepWhole : comparable -> Noted a -> Dict comparable a -> Dict comparable a
keepWhole key (Noted (Notes misses) a) kept =
    if List.isEmpty misses then
        Dict.insert key a kept

    else
        kept


{-| The result of a pass that needed no guess, or what to load before the pass runs again.
-}
type Outcome a
    = Whole a
    | ToLoad (List Asked)


{-| Gives a result out if it was made without a guess. When something was not loaded, nothing gets the result.

A pass that also hands a state on to the next specialization has it in the result. So who runs the
pass keeps the state from before when this one is not to be used.

-}
outcome : Noted a -> Outcome a
outcome ((Noted _ a) as result) =
    case toLoad result of
        [] ->
            Whole a

        missing ->
            ToLoad missing


{-| Returns what was not loaded for a result, each once and in order.
-}
toLoad : Noted a -> List Asked
toLoad (Noted (Notes misses) _) =
    let
        -- What is asked for, by something that can be compared.
        key : Asked -> ( Int, String, ( Int, ( String, String ) ) )
        key asked =
            case asked of
                OfSpec table specId ->
                    ( 0, table, ( specId, ( "", "" ) ) )

                OfMember table member ->
                    ( 1, table, ( member, ( "", "" ) ) )

                OfGlobal table global ->
                    ( 2, table, ( 0, global ) )

                OfLambda table uid ->
                    ( 3, table, ( uid, ( "", "" ) ) )
    in
    List.concatMap missed misses
        |> List.foldl (\asked -> Dict.insert (key asked) asked) Dict.empty
        |> Dict.values


{-| Returns the result of a pass whose tables were all made with `everything`. Nothing can be
missing then. Crashes when something is, since the tables are not what they are said to be.

It is only for the steps that run a pass on the whole program. A build that skips work must use `outcome`.

-}
everythingLoaded : Noted a -> a
everythingLoaded result =
    case outcome result of
        Whole a ->
            a

        ToLoad missing ->
            System.Crash.crash ("Reads.everythingLoaded: not loaded: " ++ String.join ", " (List.map askedText missing))


{-| Returns the answer of a table that has everything, for a count over the whole program: `Nothing` means that the
program has no such thing. Crashes when something is not loaded, as `everythingLoaded` does.
-}
wholeAnswer : Read a -> Maybe a
wholeAnswer answer =
    case answer of
        Known a ->
            Just a

        Absent ->
            Nothing

        NotLoaded miss ->
            System.Crash.crash ("Reads.wholeAnswer: not loaded: " ++ String.join ", " (List.map askedText (missed miss)))


{-| Returns what is to be loaded as text.
-}
askedText : Asked -> String
askedText asked =
    case asked of
        OfSpec table specId ->
            table ++ " of specialization " ++ String.fromInt specId

        OfMember table member ->
            table ++ " of member " ++ String.fromInt member

        OfGlobal table ( home, name ) ->
            table ++ " of " ++ home ++ " " ++ name

        OfLambda table uid ->
            table ++ " of closure " ++ String.fromInt uid
