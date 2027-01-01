module Compiler.Monomorphize.Solver.MemberNames exposing
    ( Census, emptyCensus, censusToDict
    , Program
    , Known, nothingKnown, Hashes, hashSpecs, withMembers, memberHashesOf, nameSpecs, nameSpecsWithoutMembers
    , dumpRows
    , Canon, canonInit, canonOf, canonType, canonMember
    )

{-| The stable symbol of a specialization contains a hash of its type, and a type can
name functions by numbers that change when an unrelated part of the program is
edited. This module writes such types without the numbers, so that a symbol can
stay the same when its own specialization has not changed.

A _specialization_ (spec) is one global at one type. A function type in it can
carry a _lambda set_, the functions that can be its value, and each of these
_members_ is written as a number, its member id. The solver engine gives new
members their ids in the order it meets them. So here a member is written as a
_token_, a string made from what the member is:

  - `M<hash>` for an interned member, one with an entry in the engine's member
    table. The hash is of its key (`Engine.MemberKey`), in which types and
    members are written by their own tokens.
  - `L<holder>` for a source lambda whose own id is used as the member id. The
    _holder name_ says where in its top-level definition the lambda is
    (`Compiler.IR.Typed.FreeLocals.lambdaHolders`).
  - `?<id>` for any other id, and `^` for a member met again while its own token
    is being computed. These two do not identify a member independently of the
    order of work. They are counted, and none is expected from the solver engine.

A lambda's key can include its _capture signature_, the lambda sets of the
values it captures. A captured lambda is written there by its _family_, its key
without the capture signature, as `F<hash>`. The captured locals are written in the
order in which they are bound around the lambda, without their names.

Where the type is that of a known global, as the type of a spec is and the one that
qualifies a lambda's key, only the _instance_ is written: what tells the type apart
from the global's declared type (`instanceToken`).

The tokens have three uses. `nameSpecs` gives a graph its symbols
(`Compiler.IR.Mono.StableNames.assignSpecSymbols`) and its `lssMemberHashes`, and says
which specs belong to the module of a function that their symbol is made from
(`unitModulesOf`).
`dumpRows` writes rows about those names for comparing two builds. `canonType` and
`canonMember` give strings by which types and members can be ordered without
reading their ids.

The specs named are those that pruning kept, but each is hashed at the type it had
before. Pruning also closes type variables found to be numbers, which can make the
types of two specs equal.

@docs Census, emptyCensus, censusToDict
@docs Program
@docs Known, nothingKnown, Hashes, hashSpecs, withMembers, memberHashesOf, nameSpecs, nameSpecsWithoutMembers
@docs dumpRows
@docs Canon, canonInit, canonOf, canonType, canonMember

-}

import Array exposing (Array)
import Compiler.Core.Id as Id
import Compiler.Core.Name exposing (Name)
import Compiler.Core.StableHash as StableHash
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.IR.Typed.BodyHash as BodyHash
import Compiler.IR.Typed.FreeLocals as FreeLocals
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Compiler.Monomorphize.Solver.Engine as Engine
import Data.Map
import Dict exposing (Dict)
import Hash
import Kv
import Set exposing (Set)
import System.Crash exposing (crash)



-- ====== CENSUS ======


{-| What was counted while a graph was named.

`namedSpecs` and `members` are totals: the specs with a stable symbol and the
interned members. The other four count things that are not expected after the
solver engine. `qualSpecIdRendered` counts the hashed qualifiers that are a SpecId
and not a type. `memberCycle` counts the `^` tokens.
`unknownMember` counts what could be written only by its number, or, for a
capture signature that does not parse, by its text. `collisionGroups` counts the
symbols that more than one spec hashed to.

-}
type alias Census =
    { qualSpecIdRendered : Int
    , memberCycle : Int
    , unknownMember : Int
    , collisionGroups : Int
    , namedSpecs : Int
    , members : Int
    , decodedForNames : Int
    }


{-| A census with every count 0.
-}
emptyCensus : Census
emptyCensus =
    { qualSpecIdRendered = 0, memberCycle = 0, unknownMember = 0, collisionGroups = 0, namedSpecs = 0, members = 0, decodedForNames = 0 }


{-| Returns the counts keyed by their field names, the form of the graph's
`nameCensus`.
-}
censusToDict : Census -> Dict String Int
censusToDict c =
    Dict.fromList
        [ ( "qualSpecIdRendered", c.qualSpecIdRendered )
        , ( "memberCycle", c.memberCycle )
        , ( "unknownMember", c.unknownMember )
        , ( "collisionGroups", c.collisionGroups )
        , ( "namedSpecs", c.namedSpecs )
        , ( "members", c.members )
        , ( "decodedForNames", c.decodedForNames )
        ]



-- ====== NAMING ======


{-| The program whose specs are named: its definitions, the names of the locals that each
source lambda captures (`Engine.Env.lambdaFreeLocals`), the declared types, and the
environment that says which modules each module imports.

`bodies` is asked before `node`. For a definition of a module that is not decoded it gives what
decodes the module (`Engine.bodiesNow`).
-}
type alias Program =
    { node : TOpt.Global -> Maybe (TOpt.Node TypeIds.MVarId)
    , bodies : TOpt.Global -> Maybe (() -> List ( TOpt.Global, TOpt.Node TypeIds.MVarId ))
    , freeLocals : Dict Int (List String)
    , annotations : TOpt.AnnotationsByGlobal TypeIds.MVarId
    , typeEnv : TypeEnv.GlobalTypeEnv
    }


{-| What a member token is computed from.

`keyOf` and `familyKeyOf` give the key of a member id and of a family number.
`holders` gives the holder name of a source lambda's id, `node` gives the definitions, from which
`siteOf` finds where the lambda is, and `freeLocals` what it captures. `annotations` gives the declared type of a global. `entries` gives the global
and type of a SpecId, for a key that names a spec.

A lambda without a site has its captures written with their names, and a type of a
global without a declared type is written whole.

-}
type alias Tables =
    { keyOf : Dict Int Engine.MemberKey
    , familyKeyOf : Dict Int Engine.FamilyKey
    , holders : Dict Int String
    , node : TOpt.Global -> Maybe (TOpt.Node TypeIds.MVarId)
    , bodies : TOpt.Global -> Maybe (() -> List ( TOpt.Global, TOpt.Node TypeIds.MVarId ))
    , freeLocals : Dict Int (List String)
    , annotations : TOpt.AnnotationsByGlobal TypeIds.MVarId
    , entries : Array (Maybe ( Mono.Global, Mono.MonoType ))
    , notFiled : Mono.SpecId -> Bool
    }


{-| The state of computing tokens: the tokens already known of members, families
and types, of the types that qualify the keys of a global (`instances`), the members
whose tokens are being computed (`visiting`), the sites of the lambdas in the definitions
looked at (`sites`, by the name of the definition), the nodes of the modules that were decoded for
that (`decoded`, by name), and the counts so far.
-}
type alias Memo =
    { members : Dict Int String
    , families : Dict Int String
    , types : Kv.Kv (Hash.Hashed Mono.MonoType) String
    , instances : Kv.Kv ( TOpt.Global, Hash.Hashed Mono.MonoType ) String
    , visiting : Set Int
    , sites : Dict String (Dict Int FreeLocals.LambdaSite)
    , decoded : Dict String (TOpt.Node TypeIds.MVarId)
    , census : Census
    }


{-| A `Memo` that knows these tokens of members.
-}
memoWith : Dict Int String -> Memo
memoWith members =
    { members = members, families = Dict.empty, types = Kv.empty, instances = Kv.empty, visiting = Set.empty, sites = Dict.empty, decoded = Dict.empty, census = emptyCensus }


{-| Returns where source lambda `raw` is, or `Nothing` if it has no holder name or its
definition is not in the program.

The sites of a definition are worked out when the first of its lambdas is asked for. A build
that has most tokens from the build before looks at few definitions.

-}
siteOf : Tables -> Int -> Memo -> ( Maybe FreeLocals.LambdaSite, Memo )
siteOf tables raw memo =
    case Dict.get raw tables.holders of
        Nothing ->
            ( Nothing, memo )

        Just holder ->
            let
                definition : String
                definition =
                    FreeLocals.holderGlobalName holder
            in
            case Dict.get definition memo.sites of
                Just sites ->
                    ( Dict.get raw sites, memo )

                Nothing ->
                    case BodyHash.globalNamed definition |> Maybe.map (\g -> sitesAt tables 8 g memo) |> Maybe.withDefault ( Dict.empty, memo ) of
                        ( sites, memo1 ) ->
                            ( Dict.get raw sites, { memo1 | sites = Dict.insert definition sites memo1.sites } )


{-| Returns the sites of the lambdas in the definition of a global. A member of a cycle links to the node of the cycle, and no more
than `fuel` links are followed.
-}
sitesAt : Tables -> Int -> TOpt.Global -> Memo -> ( Dict Int FreeLocals.LambdaSite, Memo )
sitesAt tables fuel g memo =
    case nodeAt tables g memo of
        ( Just (TOpt.Link target), memo1 ) ->
            if fuel <= 0 then
                ( Dict.empty, memo1 )

            else
                sitesAt tables (fuel - 1) target memo1

        ( Just node, memo1 ) ->
            ( FreeLocals.lambdaSitesOf g node, memo1 )

        ( Nothing, memo1 ) ->
            ( Dict.empty, memo1 )


{-| Returns the node of a global. A module that has to be decoded for it is decoded once, and counted.
-}
nodeAt : Tables -> TOpt.Global -> Memo -> ( Maybe (TOpt.Node TypeIds.MVarId), Memo )
nodeAt tables g memo =
    case Dict.get (BodyHash.globalName g) memo.decoded of
        Just node ->
            ( Just node, memo )

        Nothing ->
            case tables.bodies g of
                Just decode ->
                    let
                        decoded : Dict String (TOpt.Node TypeIds.MVarId)
                        decoded =
                            List.foldl (\( other, node ) -> Dict.insert (BodyHash.globalName other) node) memo.decoded (decode ())

                        census : Census
                        census =
                            memo.census
                    in
                    ( Dict.get (BodyHash.globalName g) decoded, { memo | decoded = decoded, census = { census | decodedForNames = census.decodedForNames + 1 } } )

                Nothing ->
                    ( tables.node g, memo )


{-| Returns the `StableNames.TypeHasher` that writes members by `memberToken`
and keeps the tokens of types in the `Memo`.
-}
hasher : Tables -> StableNames.TypeHasher Memo
hasher tables =
    { member = memberToken tables
    , getType = \t memo -> Kv.get t memo.types
    , putType = \t tok memo -> { memo | types = Kv.insert t tok memo.types }
    }


{-| What is known of the names before they are made, from the build before
(`Compiler.Monomorphize.Solver.SpecState`). Each value must be the one that would be made.

`hash` gives the `StableNames.hashSpecKey` of a spec, and `memberHashes` has the hash in the
token of members. `unit` says of a spec, and `lambdaUnits` of lambda members, what
`unitModulesOf` finds: a module, or that the spec or the lambda has none of its own.

`notFiled` tells of a spec without a row in the registry that it is in the state file and is live. Then `hash` has its hash.

-}
type alias Known =
    { hash : Mono.SpecId -> Maybe Int
    , notFiled : Mono.SpecId -> Bool
    , memberHashes : Dict Int Int
    , unit : Mono.SpecId -> Maybe (Maybe ModuleName.Canonical)
    , lambdaUnits : Dict Int (Maybe ModuleName.Canonical)
    }


{-| What is known in a build from nothing.
-}
nothingKnown : Known
nothingKnown =
    { hash = \_ -> Nothing, notFiled = \_ -> False, memberHashes = Dict.empty, unit = \_ -> Nothing, lambdaUnits = Dict.empty }


{-| The hashes that the specs' symbols end with, by `SpecId`, and what `nameSpecs` goes on
with. `made` counts those that were not known.
-}
type alias Hashes =
    { bySpec : Array (Maybe Int)
    , made : Int
    , tables : Tables
    , memo : Memo
    }


{-| Returns the hash of the global and the type of each spec in the registry for which
`isWanted` holds, from `known` where that has it. A spec that is `known.notFiled` has the hash that is known; the
compiler stops if there is none, since the type is then in the state file only.

`holders` is the program's `FreeLocals.lambdaHolders` and `table` the engine's member table.

-}
hashSpecs : Program -> Dict Int String -> Engine.LssMemberTable -> Known -> (Mono.SpecId -> Bool) -> Mono.SpecializationRegistry -> Hashes
hashSpecs program holders table known isWanted registry =
    let
        tables : Tables
        tables =
            buildTables known.notFiled (Just program) holders table registry

        step : Maybe ( Mono.Global, Mono.MonoType ) -> Hashes -> Hashes
        step entry acc =
            let
                specId : Mono.SpecId
                specId =
                    Array.length acc.bySpec
            in
            case entry of
                Just ( global, t ) ->
                    if isWanted specId then
                        case known.hash specId of
                            Just h ->
                                { acc | bySpec = Array.push (Just h) acc.bySpec }

                            Nothing ->
                                case StableNames.hashSpecKey (instanceToken tables) global t acc.memo of
                                    ( h, memo1 ) ->
                                        { acc | bySpec = Array.push (Just h) acc.bySpec, made = acc.made + 1, memo = memo1 }

                    else
                        { acc | bySpec = Array.push Nothing acc.bySpec }

                Nothing ->
                    if known.notFiled specId && isWanted specId then
                        case known.hash specId of
                            Just h ->
                                { acc | bySpec = Array.push (Just h) acc.bySpec }

                            Nothing ->
                                crash ("stable spec naming: spec " ++ String.fromInt specId ++ " is not filed and the state file has no hash for it")

                    else
                        { acc | bySpec = Array.push Nothing acc.bySpec }
    in
    Array.foldl step
        { bySpec = Array.empty
        , made = 0
        , tables = tables
        , memo = memoWith (Dict.map (\_ h -> "M" ++ String.fromInt h) known.memberHashes)
        }
        registry.reverseMapping


{-| Returns the hashes for a run that has got more specs and members since `hashSpecs` made them, the rest of a state
file. `known`, `table` and `registry` are those of the run now. The hashes of the specs stay.
-}
withMembers : Program -> Dict Int String -> Engine.LssMemberTable -> Known -> Mono.SpecializationRegistry -> Hashes -> Hashes
withMembers program holders table known registry hashes =
    let
        memo : Memo
        memo =
            hashes.memo
    in
    { hashes
        | tables = buildTables known.notFiled (Just program) holders table registry
        , memo = { memo | members = Dict.union memo.members (Dict.map (\_ h -> "M" ++ String.fromInt h) known.memberHashes) }
    }


{-| Returns the hash in the token of each of these members that is an interned one, from `known` where that has it.
The arguments are those of `hashSpecs`. The number says how many modules had to be decoded for it.
-}
memberHashesOf : Program -> Dict Int String -> Engine.LssMemberTable -> Known -> Mono.SpecializationRegistry -> List Int -> ( Dict Int Int, Int )
memberHashesOf program holders table known registry members =
    let
        tables : Tables
        tables =
            buildTables known.notFiled (Just program) holders table registry

        step : Int -> ( Dict Int Int, Memo ) -> ( Dict Int Int, Memo )
        step mid ( acc, memo ) =
            case memberToken tables mid memo of
                ( token, memo1 ) ->
                    ( if String.startsWith "M" token then
                        String.toInt (String.dropLeft 1 token)
                            |> Maybe.map (\h -> Dict.insert mid h acc)
                            |> Maybe.withDefault acc

                      else
                        acc
                    , memo1
                    )
    in
    List.foldl step ( Dict.empty, memoWith (Dict.map (\_ h -> "M" ++ String.fromInt h) known.memberHashes) ) members
        |> Tuple.mapSecond (\memo -> memo.census.decodedForNames)


{-| Returns `pruned` with a stable symbol for each spec it keeps, from `hashes`, those of the
registry before the prune, which closes number variables, and before the merge.

The registry of the result also has `lambdaPlaces`, which is the program's
`FreeLocals.lambdaHolders`, and `unitModules` (`unitModulesOf`), which its `lambdaFacts` has
for the lambdas. The result's `lssMemberHashes` holds the hash in the token of each interned
member and, for each source lambda with a holder name, the hash of its `L<holder>` token. Its
`nameCensus` holds the counts of `Census`.

Crashes if `memberCycle`, `unknownMember` or `collisionGroups` is not 0, since a
name could then depend on more than its own spec.

-}
nameSpecs : Program -> Known -> Hashes -> Mono.MonoGraph -> Mono.MonoGraph
nameSpecs program known hashes pruned =
    let
        ((Mono.MonoGraph named) as graph) =
            nameSpecsWith program known hashes pruned

        census k =
            Maybe.withDefault 0 (Dict.get k named.nameCensus)

        bad =
            List.filter (\k -> census k > 0) [ "memberCycle", "unknownMember", "collisionGroups" ]
    in
    case bad of
        [] ->
            graph

        _ ->
            crash
                ("stable spec naming: "
                    ++ String.join ", " (List.map (\k -> k ++ "=" ++ String.fromInt (census k)) bad)
                    ++ " (NAME_001; each is order-dependent and expected 0)"
                )


{-| Returns what `nameSpecs` does, with the counts in `nameCensus` left
unchecked.
-}
nameSpecsWith : Program -> Known -> Hashes -> Mono.MonoGraph -> Mono.MonoGraph
nameSpecsWith program known hashes (Mono.MonoGraph pruned) =
    let
        tables : Tables
        tables =
            hashes.tables

        -- Interned members that no spec's type names need a hash too.
        memo : Memo
        memo =
            Dict.foldl (\mid _ acc -> Tuple.second (memberToken tables mid acc)) hashes.memo tables.keyOf

        addLive : Maybe Int -> ( Int, List ( Int, Int ) ) -> ( Int, List ( Int, Int ) )
        addLive maybeHash ( specId, acc ) =
            ( specId + 1
            , case ( maybeHash, Registry.has specId pruned.registry ) of
                ( Just h, True ) ->
                    ( specId, h ) :: acc

                _ ->
                    acc
            )

        ( registry1, clashes ) =
            StableNames.setSpecSymbols (fullMemberString tables 8)
                (\specId -> Registry.globalAt specId pruned.registry)
                tables.entries
                (Tuple.second (Array.foldl addLive ( 0, [] ) hashes.bySpec))
                pruned.registry

        census0 =
            memo.census

        census =
            { census0
                | collisionGroups = clashes
                , namedSpecs =
                    Array.foldl
                        (\sym n ->
                            if String.isEmpty sym then
                                n

                            else
                                n + 1
                        )
                        0
                        registry1.symbols
                , members = Dict.size tables.keyOf
            }

        addHash : Int -> String -> Dict Int Int -> Dict Int Int
        addHash mid tok acc =
            if Dict.member mid acc then
                acc

            else
                case String.toInt (String.dropLeft 1 tok) of
                    Just h ->
                        if Dict.member mid tables.keyOf then
                            Dict.insert mid h acc

                        else
                            acc

                    Nothing ->
                        acc

        homes : UnitModules
        homes =
            unitModulesOf tables program.typeEnv known registry1.symbols

        facts : Mono.LambdaFacts
        facts =
            pruned.lambdaFacts
    in
    Mono.MonoGraph
        { pruned
            | registry =
                { registry1
                    | lambdaPlaces = tables.holders
                    , unitModules = homes.specs
                }
            , lambdaFacts = { facts | unitModules = homes.lambdas }
            , lssMemberHashes = Dict.foldl (addHolderHash tables.keyOf) (Dict.foldl addHash known.memberHashes memo.members) tables.holders
            , nameCensus = censusToDict census
        }


{-| Returns the `Tables` for `holders`, the engine's member table and the specs
of `registry`. Without a program no lambda has a site and no global a declared type.
-}
buildTables : (Mono.SpecId -> Bool) -> Maybe Program -> Dict Int String -> Engine.LssMemberTable -> Mono.SpecializationRegistry -> Tables
buildTables notFiled maybeProgram holders table registry =
    { -- `byKey` and `families` are injective, so the fold order does not
      -- reach the inversions.
      keyOf = Kv.foldUnordered (\key mid acc -> Dict.insert mid key acc) Dict.empty table.byKey
    , familyKeyOf = Kv.foldUnordered (\fk fam acc -> Dict.insert fam fk acc) Dict.empty table.families
    , holders = holders
    , node = Maybe.withDefault (\_ -> Nothing) (Maybe.map .node maybeProgram)
    , bodies = Maybe.withDefault (\_ -> Nothing) (Maybe.map .bodies maybeProgram)
    , freeLocals = Maybe.withDefault Dict.empty (Maybe.map .freeLocals maybeProgram)
    , annotations = Maybe.withDefault Data.Map.empty (Maybe.map .annotations maybeProgram)
    , entries = registry.reverseMapping
    , notFiled = notFiled
    }


{-| Returns the global and the type of a spec, or `Nothing` for one that does not exist. A spec whose type is in the state file only is no such
one: it has the names that the file has, and the compiler stops when one of them would have to be made.
-}
entryOf : Tables -> Mono.SpecId -> Maybe ( Mono.Global, Mono.MonoType )
entryOf tables specId =
    case Array.get specId tables.entries of
        Just (Just entry) ->
            Just entry

        _ ->
            if tables.notFiled specId then
                crash ("stable names: MONO_073 the type of spec " ++ String.fromInt specId ++ " is asked for, and it is in the state file only")

            else
                Nothing


{-| Returns `acc` with the hash of the token `L<holder>` at source lambda `lam`,
or `acc` unchanged if `lam` is the id of an interned member.

The solver engine numbers its members from above the source-lambda ids, so the
two are not expected to share an id. The test puts the member first, as
`memberToken` does.

-}
addHolderHash : Dict Int Engine.MemberKey -> Int -> String -> Dict Int Int -> Dict Int Int
addHolderHash keyOf lam holder acc =
    if Dict.member lam keyOf then
        acc

    else
        Dict.insert lam (StableHash.finish (StableHash.string ("L" ++ holder) StableHash.init)) acc


{-| Returns `pruned` named as `nameSpecs` names it, for a graph from an engine
that has no member table: a member id is written by its holder name if it is a
source lambda in `holders`, and by its number otherwise.

Unlike `nameSpecs` it does not crash on an unexpected count; `nameCensus` has the
counts.

-}
nameSpecsWithoutMembers : Program -> Dict Int String -> Mono.MonoGraph -> Mono.MonoGraph -> Mono.MonoGraph
nameSpecsWithoutMembers program holders raw pruned =
    let
        (Mono.MonoGraph { registry }) =
            raw

        (Mono.MonoGraph kept) =
            pruned

        isKept : Mono.SpecId -> Bool
        isKept specId =
            case Array.get specId kept.registry.reverseMapping of
                Just (Just _) ->
                    True

                _ ->
                    False
    in
    nameSpecsWith program nothingKnown (hashSpecs program holders Engine.emptyMemberTable nothingKnown isKept registry) pruned



-- ====== TOKENS ======


{-| Returns the token of member `mid`: `M<hash>` for an interned member,
`L<holder>` for a source lambda's id, and `?<id>` for anything else. An interned
member whose token is still being computed gives `^`. The last two are counted.
-}
memberToken : Tables -> Int -> Memo -> ( String, Memo )
memberToken tables mid memo =
    case Dict.get mid memo.members of
        Just tok ->
            ( tok, memo )

        Nothing ->
            if Set.member mid memo.visiting then
                ( "^", bump (\c -> { c | memberCycle = c.memberCycle + 1 }) memo )

            else
                case Dict.get mid tables.keyOf of
                    Just key ->
                        let
                            ( st, memo1 ) =
                                walkKey tables key ( StableHash.init, { memo | visiting = Set.insert mid memo.visiting } )

                            tok =
                                "M" ++ String.fromInt (StableHash.finish st)
                        in
                        ( tok
                        , { memo1
                            | members = Dict.insert mid tok memo1.members
                            , visiting = Set.remove mid memo1.visiting
                          }
                        )

                    Nothing ->
                        case Dict.get mid tables.holders of
                            Just holder ->
                                ( "L" ++ holder, memo )

                            Nothing ->
                                ( "?" ++ String.fromInt mid, bump (\c -> { c | unknownMember = c.unknownMember + 1 }) memo )


{-| Returns the token of captured family `fam`: `F` and the hash of its family
key, or `?f<fam>` (counted) when the family is not in the table.
-}
familyToken : Tables -> Int -> Memo -> ( String, Memo )
familyToken tables fam memo =
    case Dict.get fam memo.families of
        Just tok ->
            ( tok, memo )

        Nothing ->
            case Dict.get fam tables.familyKeyOf of
                Just fk ->
                    let
                        ( st, memo1 ) =
                            walkFamily tables fk ( StableHash.init, memo )

                        tok =
                            "F" ++ String.fromInt (StableHash.finish st)
                    in
                    ( tok, { memo1 | families = Dict.insert fam tok memo1.families } )

                Nothing ->
                    ( "?f" ++ String.fromInt fam, bump (\c -> { c | unknownMember = c.unknownMember + 1 }) memo )


{-| Returns the memo with its counts changed by `f`.
-}
bump : (Census -> Census) -> Memo -> Memo
bump f memo =
    { memo | census = f memo.census }


{-| A key part of the way through being hashed: the hash so far, and the memo.
-}
type alias Acc =
    ( StableHash.State, Memo )


{-| Adds one fragment to the hash.
-}
emit : String -> Acc -> Acc
emit s ( st, memo ) =
    ( StableHash.string s st, memo )


{-| Adds the token that `f` gives to the hash, and keeps the memo it returns.
-}
emitToken : (Memo -> ( String, Memo )) -> Acc -> Acc
emitToken f ( st, memo ) =
    case f memo of
        ( tok, memo1 ) ->
            ( StableHash.string tok st, memo1 )


{-| Returns the token `f` gives for `i`, and the accumulator with the memo `f`
returns. The hash is unchanged.
-}
lift : (Int -> Memo -> ( String, Memo )) -> Int -> Acc -> ( String, Acc )
lift f i ( st, memo ) =
    case f i memo of
        ( tok, memo1 ) ->
            ( tok, ( st, memo1 ) )


{-| Adds a member key to the hash. Each kind of key starts with a letter of its
own, and a capture signature is added only when it is not empty.
-}
walkKey : Tables -> Engine.MemberKey -> Acc -> Acc
walkKey tables key acc =
    case key of
        Engine.KeyGlobal g ->
            acc |> emit "g" |> walkTGlobal g

        Engine.KeyCtor g ->
            acc |> emit "c" |> walkTGlobal g

        Engine.KeyGround g q ->
            acc |> emit "G" |> walkTGlobal g |> walkQualifier tables (Just g) q

        Engine.KeyKernel home name ->
            acc |> emit "k" |> emit home |> emit name

        Engine.KeyAccessor field ->
            acc |> emit "a" |> emit field

        Engine.KeyPap g n ->
            acc |> emit "p" |> walkTGlobal g |> emit (String.fromInt n)

        Engine.KeyLambda fk sig ->
            if sig == "" then
                walkFamily tables fk acc

            else
                acc |> walkFamily tables fk |> emit "|c:" |> walkSig tables fk sig


{-| Adds a family key to the hash: `l`, the source lambda's holder name, the
qualifier and the instance tag. A lambda with no holder name is added by its
number and counted as unknown.
-}
walkFamily : Tables -> Engine.FamilyKey -> Acc -> Acc
walkFamily tables (Engine.FamilyKey raw q tag) acc =
    let
        acc1 =
            case Dict.get raw tables.holders of
                Just holder ->
                    acc |> emit "l" |> emit holder

                Nothing ->
                    acc
                        |> emit "l"
                        |> emit ("?" ++ String.fromInt raw)
                        |> Tuple.mapSecond (bump (\c -> { c | unknownMember = c.unknownMember + 1 }))
    in
    case siteFor tables raw acc1 of
        ( site, acc2 ) ->
            acc2 |> walkQualifier tables (Maybe.map .holder site) q |> emit ("#" ++ String.fromInt tag)


{-| Returns `siteOf`, and the accumulator with the memo it returns.
-}
siteFor : Tables -> Int -> Acc -> ( Maybe FreeLocals.LambdaSite, Acc )
siteFor tables raw ( st, memo ) =
    case siteOf tables raw memo of
        ( site, memo1 ) ->
            ( site, ( st, memo1 ) )


{-| Adds a qualifier to the hash: a type by its token, or a spec by its global
and the token of its type with the lambda sets widened. A spec that is not in the
registry is added by its number and counted as unknown.

`owner` is the global whose spec the qualifier is about, if it is known. A type is then
written as an instance of that global's declared type.

-}
walkQualifier : Tables -> Maybe TOpt.Global -> Engine.KeyQualifier -> Acc -> Acc
walkQualifier tables owner q acc =
    case q of
        Engine.QualType t ->
            case owner of
                Just global ->
                    acc |> emit "q" |> emitToken (qualifierToken tables global t)

                Nothing ->
                    acc |> emit "q" |> emitToken (StableNames.childToken (hasher tables) t)

        Engine.QualSpecId specId ->
            let
                acc1 =
                    acc
                        |> emit "s"
                        |> Tuple.mapSecond (bump (\c -> { c | qualSpecIdRendered = c.qualSpecIdRendered + 1 }))
            in
            case entryOf tables specId of
                Just ( g, t ) ->
                    acc1
                        |> StableNames.walkGlobal emit g
                        |> emit "@"
                        |> emitToken (StableNames.typeToken (hasher tables) (Mono.widenSets t))

                Nothing ->
                    acc1
                        |> emit ("?" ++ String.fromInt specId)
                        |> Tuple.mapSecond (bump (\c -> { c | unknownMember = c.unknownMember + 1 }))


{-| Returns `instanceToken` of a type that qualifies a key of `global`, from the memo when
it is there: all lambdas of a spec have the same qualifier.
-}
qualifierToken : Tables -> TOpt.Global -> Hash.Hashed Mono.MonoType -> Memo -> ( String, Memo )
qualifierToken tables ((TOpt.Global home name) as global) t memo =
    case Kv.get ( global, t ) memo.instances of
        Just tok ->
            ( tok, memo )

        Nothing ->
            case instanceToken tables (Mono.Global home name) (Hash.value t) memo of
                ( tok, memo1 ) ->
                    ( tok, { memo1 | instances = Kv.insert ( global, t ) tok memo1.instances } )


{-| Adds a global to the hash: author, project, module and name.
-}
walkTGlobal : TOpt.Global -> Acc -> Acc
walkTGlobal (TOpt.Global (ModuleName.Canonical ( author, project ) moduleName) name) acc =
    acc |> emit author |> emit project |> emit moduleName |> emit name


{-| Adds the capture signature of a lambda of the family `fk` to the hash, its members
and families written by their tokens. A signature that does not parse is added as it is
and counted as unknown.

The captured locals are taken in the order in which they are bound around the lambda.
Their names are left out, so a new name for one changes nothing. The signature has an
entry for each captured local with a function in its type, whether its lambda sets are
known or not. So all signatures of a family are about the same locals, and their order
is enough to tell which entry is whose.

That does not hold for a lambda in what a `let` binds. It can be translated at several
types in one spec, and so capture other locals with a function in them. The instance tag
of the family does not always tell the copies apart: the first one and all past a limit
have none, and one number can be another type in another spec
(`Engine.localInstanceTagFor`). There each entry also has the position of its local among
all that the lambda captures.

The names are written if the lambda has no site.

-}
walkSig : Tables -> Engine.FamilyKey -> String -> Acc -> Acc
walkSig tables (Engine.FamilyKey raw _ _) sig acc0 =
    let
        ( site, acc ) =
            siteFor tables raw acc0
    in
    case Engine.parseCaptureSig sig of
        Just entries ->
            let
                ordered : List ( String, List Engine.SigToken )
                ordered =
                    case site of
                        Just { depths, copied } ->
                            let
                                place : String -> ( Int, String )
                                place name =
                                    ( Maybe.withDefault -1 (Dict.get name depths), name )

                                captured : List String
                                captured =
                                    Dict.get raw tables.freeLocals |> Maybe.withDefault []

                                head : String -> String
                                head name =
                                    if copied then
                                        "n" ++ String.fromInt (List.length (List.filter (\other -> place other < place name) captured))

                                    else
                                        "n"
                            in
                            List.sortBy (Tuple.first >> place) entries
                                |> List.map (Tuple.mapFirst head)

                        Nothing ->
                            List.map (Tuple.mapFirst (\name -> "n" ++ name)) entries
            in
            List.foldl (\( start, toks ) a -> List.foldl (walkSigToken tables) (emit start a) toks) acc ordered

        Nothing ->
            acc
                |> emit sig
                |> Tuple.mapSecond (bump (\c -> { c | unknownMember = c.unknownMember + 1 }))


{-| Adds one arrow of a capture signature to the hash: `?`, `!` for a variable, or the
tokens of its set in sorted order between brackets, with `~` in front for a partial set.
-}
walkSigToken : Tables -> Engine.SigToken -> Acc -> Acc
walkSigToken tables tok acc =
    case tok of
        Engine.SigUnknown ->
            emit "?" acc

        Engine.SigVariable ->
            emit "!" acc

        Engine.SigSet partial ms ->
            let
                ( tokens, acc1 ) =
                    List.foldl
                        (\m ( ts, a ) ->
                            case
                                case m of
                                    Engine.SigFamily fam ->
                                        lift (familyToken tables) fam a

                                    Engine.SigMember mid ->
                                        lift (memberToken tables) mid a
                            of
                                ( t, a1 ) ->
                                    ( t :: ts, a1 )
                        )
                        ( [], acc )
                        ms
            in
            List.foldl emit
                (emit
                    (if partial then
                        "~["

                     else
                        "["
                    )
                    acc1
                )
                (List.sort tokens)
                |> emit "]"



-- ====== INSTANCES ======


{-| The state of `walkSpine` and `walkInstance`.

`out` has the fragments so far, the last one first. `vars` has the token that each
type variable got where it was met first, and `seen` counts the variables met.
`arrows` counts the function types met below the global's own arrows.

-}
type alias Inst =
    { out : List String
    , vars : Dict Int String
    , seen : Int
    , arrows : Int
    , memo : Memo
    }


{-| What the type variables of an alias's body stand for: each a type, with what the
variables of that type stand for in turn.
-}
type Scope
    = Scope (Dict Int ( Can.Type TypeIds.MVarId, Scope ))


{-| Returns the token of the type `mt` of a specialization of `global`: `I` and a hash
of how `mt` differs from the declared type of `global`. That is what each type
variable stands for, and the lambda sets on the arrows.

The declared type itself is not in it. So an edit of the declared type that leaves
these the same, such as a new parameter of a fixed type, leaves the token the same.
With the declared type the token gives back `mt`, up to what `StableNames.typeToken`
leaves out, so two types of one global with one token are equal for it.

A global without a known declared type, or whose type does not fit it, gets `W` and
the token of the whole type.

-}
instanceToken : Tables -> Mono.Global -> Mono.MonoType -> Memo -> ( String, Memo )
instanceToken tables global mt memo =
    let
        whole : () -> ( String, Memo )
        whole () =
            StableNames.typeToken (hasher tables) mt memo |> Tuple.mapFirst (\tok -> "W" ++ tok)

        declared : Maybe ( TOpt.Global, Can.Type TypeIds.MVarId )
        declared =
            case global of
                Mono.Global home name ->
                    Data.Map.get TOpt.toComparableGlobal (TOpt.Global home name) tables.annotations
                        |> Maybe.map (\(Can.Forall _ canType) -> ( TOpt.Global home name, canType ))

                Mono.Accessor _ ->
                    Nothing
    in
    case declared of
        Just ( g, canType ) ->
            case
                walkSpine tables
                    (isOwnMember tables g mt)
                    []
                    (Scope Dict.empty)
                    canType
                    mt
                    { out = [], vars = Dict.empty, seen = 0, arrows = 0, memo = memo }
            of
                Just st ->
                    ( "I" ++ String.fromInt (StableHash.finish (List.foldr StableHash.string StableHash.init st.out)), st.memo )

                Nothing ->
                    whole ()

        Nothing ->
            whole ()


{-| Tells whether a member is the one that `Translate.stampSelfSpine` writes on arrow
`depth` of `global`'s own type `mt`: `global` at this type on the first arrow, and
`global` with `depth` arguments on a later one.
-}
isOwnMember : Tables -> TOpt.Global -> Mono.MonoType -> Int -> Int -> Bool
isOwnMember tables global mt =
    \depth mid ->
        case Dict.get mid tables.keyOf of
            Just (Engine.KeyGround g (Engine.QualType q)) ->
                depth == 0 && g == global && q == Engine.specWidenedKeyOf (Mono.widenSets mt)

            Just (Engine.KeyPap g n) ->
                depth > 0 && depth == n && g == global

            _ ->
                False


{-| Walks the arrows of a global's own type, and then `walkInstance` over its result.
`own` has the tokens of the arrows walked, the last one first.

An arrow that holds only the global itself, which `isOwn` tells from the arrow's depth
and the member, has the token `o`. Such arrows are as many as the global has
parameters. So the tokens are written from the last arrow to the first with equal
neighbours as one run, and each run but the last has its length. A new parameter then
does not change them, and with the declared type they are still exact, because that
gives the number of all arrows.

-}
walkSpine : Tables -> (Int -> Int -> Bool) -> List String -> Scope -> Can.Type TypeIds.MVarId -> Mono.MonoType -> Inst -> Maybe Inst
walkSpine tables isOwn own scope0 canType0 mt st =
    case ( expose scope0 canType0, mt ) of
        ( ( scope, Can.TLambda _ arg result ), Mono.MFunction anno [ monoArg ] monoResult ) ->
            let
                ( tok, memo1 ) =
                    case anno of
                        Mono.LSet [ m ] ->
                            if isOwn (List.length own) m then
                                ( "o", st.memo )

                            else
                                annoToken tables anno st.memo

                        _ ->
                            annoToken tables anno st.memo
            in
            walkInstance tables scope arg (Hash.value monoArg) { st | memo = memo1 }
                |> Maybe.andThen (walkSpine tables isOwn (tok :: own) scope result (Hash.value monoResult))

        ( ( scope, canType ), _ ) ->
            walkInstance tables scope canType mt { st | out = runs own ("s" :: st.out) }


{-| Returns `out` with the runs of equal tokens in `toks` in front, the last one first:
each run's token, followed by its length unless it is the last run.
-}
runs : List String -> List String -> List String
runs toks out =
    let
        go : String -> Int -> List String -> List String -> List String
        go tok n rest acc =
            case rest of
                next :: others ->
                    if next == tok then
                        go tok (n + 1) others acc

                    else
                        go next 1 others (String.fromInt n :: tok :: acc)

                [] ->
                    tok :: acc
    in
    case toks of
        first :: rest ->
            go first 1 rest out

        [] ->
            out


{-| Walks a declared type and a type of a specialization that is an instance of it, and
adds what tells the instance apart: the token of the type each variable stands for,
and the lambda sets that are known. Returns `Nothing` where the two do not fit.

A variable stands for one type, but the lambda sets in that type can differ from one
place of the variable to the next. So a later place adds its token when it is not the
first one's.

-}
walkInstance : Tables -> Scope -> Can.Type TypeIds.MVarId -> Mono.MonoType -> Inst -> Maybe Inst
walkInstance tables scope0 canType0 mt st =
    let
        ( scope, canType ) =
            expose scope0 canType0

        many : List (Can.Type TypeIds.MVarId) -> List (Hash.Hashed Mono.MonoType) -> Inst -> Maybe Inst
        many canTypes monoTypes acc =
            case ( canTypes, monoTypes ) of
                ( c :: cs, m :: ms ) ->
                    walkInstance tables scope c (Hash.value m) acc |> Maybe.andThen (many cs ms)

                ( [], [] ) ->
                    Just acc

                _ ->
                    Nothing

        leaf : Name -> Maybe Inst
        leaf expected =
            case canType of
                Can.TType _ name [] ->
                    if name == expected then
                        Just st

                    else
                        Nothing

                _ ->
                    Nothing
    in
    case ( canType, mt ) of
        ( Can.TVar v, _ ) ->
            Just (walkVariable tables (Id.toComparable v) mt st)

        ( Can.TLambda _ arg result, Mono.MFunction anno [ monoArg ] monoResult ) ->
            let
                ( tok, memo1 ) =
                    annoToken tables anno st.memo

                out1 : List String
                out1 =
                    if tok == "" then
                        st.out

                    else
                        tok :: ("f" ++ String.fromInt st.arrows) :: st.out
            in
            many [ arg, result ] [ monoArg, monoResult ] { st | memo = memo1, arrows = st.arrows + 1, out = out1 }

        ( Can.TType _ "List" args, Mono.MList inner ) ->
            many args [ inner ] st

        ( Can.TType home name args, Mono.MCustom monoHome monoName monoArgs ) ->
            if home == monoHome && name == monoName then
                many args monoArgs st

            else
                Nothing

        ( _, Mono.MInt ) ->
            leaf "Int"

        -- The merge takes an open number for an `Int`, so the two must have one token.
        ( _, Mono.MVar _ Mono.CNumber ) ->
            leaf "Int"

        ( _, Mono.MFloat ) ->
            leaf "Float"

        ( _, Mono.MBool ) ->
            leaf "Bool"

        ( _, Mono.MChar ) ->
            leaf "Char"

        ( _, Mono.MString ) ->
            leaf "String"

        ( Can.TUnit, Mono.MUnit ) ->
            Just st

        ( Can.TTuple a b maybeC, Mono.MTuple shape ) ->
            many
                (case maybeC of
                    Just c ->
                        [ a, b, c ]

                    Nothing ->
                        [ a, b ]
                )
                (Mono.tupleToList shape)
                st

        ( Can.TRecord fields maybeExt, Mono.MRecord monoFields ) ->
            let
                named : Dict Name (Hash.Hashed Mono.MonoType)
                named =
                    Dict.filter (\name _ -> Dict.member name fields) monoFields

                others : Dict Name (Hash.Hashed Mono.MonoType)
                others =
                    Dict.filter (\name _ -> not (Dict.member name fields)) monoFields

                withNamed : Maybe Inst
                withNamed =
                    many (List.map (\(Can.FieldType _ t) -> t) (Dict.values fields)) (Dict.values named) st
            in
            case maybeExt of
                Just ext ->
                    Maybe.andThen (walkInstance tables scope (Can.TVar ext) (Mono.MRecord others)) withNamed

                Nothing ->
                    if Dict.isEmpty others then
                        withNamed

                    else
                        Nothing

        _ ->
            Nothing


{-| Adds a place of type variable `var` that has the type `mt`, as `walkInstance`
describes.
-}
walkVariable : Tables -> Int -> Mono.MonoType -> Inst -> Inst
walkVariable tables var mt st =
    let
        ( tok, memo1 ) =
            StableNames.typeToken (hasher tables) mt st.memo

        st1 : Inst
        st1 =
            { st | seen = st.seen + 1, memo = memo1 }
    in
    case Dict.get var st.vars of
        Just first ->
            if first == tok then
                st1

            else
                { st1 | out = tok :: ("=" ++ String.fromInt st.seen) :: st1.out }

        Nothing ->
            { st1 | out = tok :: "a" :: st1.out, vars = Dict.insert var tok st1.vars }


{-| Replaces a type variable by what it stands for, and an alias by its body, until the
type is neither, and returns that type with the scope of its variables.
-}
expose : Scope -> Can.Type TypeIds.MVarId -> ( Scope, Can.Type TypeIds.MVarId )
expose ((Scope vars) as scope) canType =
    case canType of
        Can.TVar v ->
            case Dict.get (Id.toComparable v) vars of
                Just ( t, outer ) ->
                    expose outer t

                Nothing ->
                    ( scope, canType )

        Can.TAlias _ _ _ (Can.Filled body) ->
            expose scope body

        Can.TAlias _ _ args (Can.Holey body) ->
            expose (Scope (List.foldl (\( v, t ) acc -> Dict.insert (Id.toComparable v) ( t, scope ) acc) Dict.empty args)) body

        _ ->
            ( scope, canType )


{-| Returns the token of the lambda set on an arrow, empty for an unknown one. A partial
set has the token of the complete one, as in `StableNames.typeToken`.
-}
annoToken : Tables -> Mono.LambdaSetAnno -> Memo -> ( String, Memo )
annoToken tables anno memo =
    let
        ofSet : List Int -> ( String, Memo )
        ofSet ms =
            List.foldl (\mid ( toks, m ) -> Tuple.mapFirst (\tok -> tok :: toks) (memberToken tables mid m)) ( [], memo ) ms
                |> Tuple.mapFirst (\toks -> "[" ++ String.join "," (List.sort toks) ++ "]")
    in
    case anno of
        Mono.LTop _ ->
            ( "", memo )

        Mono.LVar n ->
            ( "v" ++ String.fromInt n, memo )

        Mono.LSet ms ->
            ofSet ms

        Mono.LPartial ms ->
            ofSet ms



-- ====== FULL RENDERING ======


{-| Returns the key of member `mid` written out in full, without hashes. Members
inside it are written the same way down to `depth` levels, and below that as `#`
and their id.

It orders specs whose symbols clash (`StableNames.SpecNaming`). Nothing is
memoized.

-}
fullMemberString : Tables -> Int -> Int -> String
fullMemberString tables depth mid =
    let
        inner =
            if depth <= 0 then
                \m -> "#" ++ String.fromInt m

            else
                fullMemberString tables (depth - 1)

        member m a =
            ( inner m, a )

        frags =
            case Dict.get mid tables.keyOf of
                Just key ->
                    fullKey tables member key []

                Nothing ->
                    case Dict.get mid tables.holders of
                        Just holder ->
                            [ holder, "L" ]

                        Nothing ->
                            [ String.fromInt mid, "?" ]
    in
    "{" ++ String.join "\u{0001}" (List.reverse frags) ++ "}"


{-| Returns `acc` with the fragments of a member key in front, the last one
first. `member` writes the members inside the key. Families are written out in
full.
-}
fullKey : Tables -> (Int -> List String -> ( String, List String )) -> Engine.MemberKey -> List String -> List String
fullKey tables member key acc =
    let
        tglobal (TOpt.Global (ModuleName.Canonical ( author, project ) moduleName) name) a =
            name :: moduleName :: project :: author :: a

        qual q a =
            case q of
                Engine.QualType t ->
                    StableNames.walkType (::) member (Hash.value t) ("q" :: a)

                Engine.QualSpecId specId ->
                    case entryOf tables specId of
                        Just ( g, t ) ->
                            StableNames.walkType (::) member (Mono.widenSets t) ("@" :: StableNames.walkGlobal (::) g ("s" :: a))

                        Nothing ->
                            String.fromInt specId :: "s?" :: a

        family (Engine.FamilyKey raw q tag) a =
            ("#" ++ String.fromInt tag) :: qual q ("l" :: Maybe.withDefault ("?" ++ String.fromInt raw) (Dict.get raw tables.holders) :: a)
    in
    case key of
        Engine.KeyGlobal g ->
            tglobal g ("g" :: acc)

        Engine.KeyCtor g ->
            tglobal g ("c" :: acc)

        Engine.KeyGround g q ->
            qual q (tglobal g ("G" :: acc))

        Engine.KeyKernel home name ->
            name :: home :: "k" :: acc

        Engine.KeyAccessor field ->
            field :: "a" :: acc

        Engine.KeyPap g n ->
            String.fromInt n :: tglobal g ("p" :: acc)

        Engine.KeyLambda fk sig ->
            if sig == "" then
                family fk acc

            else
                case Engine.parseCaptureSig sig of
                    Just entries ->
                        List.foldl
                            (\( name, toks ) a ->
                                List.foldl
                                    (\tok a2 ->
                                        case tok of
                                            Engine.SigUnknown ->
                                                "?" :: a2

                                            Engine.SigVariable ->
                                                "!" :: a2

                                            Engine.SigSet partial ms ->
                                                let
                                                    tokens =
                                                        List.map
                                                            (\m ->
                                                                case m of
                                                                    Engine.SigFamily fam ->
                                                                        case Dict.get fam tables.familyKeyOf of
                                                                            Just ffk ->
                                                                                "F{" ++ String.join "\u{0001}" (List.reverse (family ffk [])) ++ "}"

                                                                            Nothing ->
                                                                                "?f" ++ String.fromInt fam

                                                                    Engine.SigMember id ->
                                                                        Tuple.first (member id [])
                                                            )
                                                            ms
                                                in
                                                "]"
                                                    :: List.reverse (List.sort tokens)
                                                    ++ ((if partial then
                                                            "~["

                                                         else
                                                            "["
                                                        )
                                                            :: a2
                                                       )
                                    )
                                    (("n" ++ name) :: a)
                                    toks
                            )
                            ("|c:" :: family fk acc)
                            entries

                    Nothing ->
                        sig :: "|c:" :: family fk acc



-- ====== UNIT MODULES ======


{-| What `unitModulesOf` returns: the module for each spec and for each lambda member that
has one.
-}
type alias UnitModules =
    { specs : Dict Mono.SpecId ModuleName.Canonical
    , lambdas : Dict Int ModuleName.Canonical
    }


{-| Returns the specs whose code belongs to the module of a function they are named
after and not to the module of their global, each with that module
(`registry.unitModules`). `symbols` has a symbol at the index of each spec to look at.

The name of `List.map` for a lambda of module `M` changes when the lambda moves inside
`M`. In a unit of `M` that changes code which the same edit makes stale anyway. In a
unit of `List` it would make the code of all that is there stale.

A module named in a spec is taken only if it imports the module of the spec's global,
directly or through others. One that does not cannot have asked for the spec, because
some other module handed its function over. Of several such modules the one is taken
that imports most of the others, since that is the one that can have brought them
together, and of those the last by name.

So the answer follows from the spec's name and from the imports of the modules in it.
It does not depend on which specs call this one: a new caller moves nothing.

The same is said of the lambda members (`LambdaFacts.unitModules`), by the functions that
their keys name and the module that holds the lambda. A specialization that is made for
one lambda alone (`Compiler.MonoOpt.LambdaHomeRun`) is named after its key, and so it belongs
where the key says.

What `known` has of them is taken from there.

-}
unitModulesOf : Tables -> TypeEnv.GlobalTypeEnv -> Known -> Array String -> UnitModules
unitModulesOf tables typeEnv known symbols =
    let
        homes : Dict String ModuleName.Canonical
        homes =
            Data.Map.foldl (\_ env acc -> Dict.insert (ModuleName.toComparableCanonical env.home) env.home acc) Dict.empty typeEnv

        imports : Dict String (List String)
        imports =
            Data.Map.foldl
                (\_ env acc -> Dict.insert (ModuleName.toComparableCanonical env.home) (List.map ModuleName.toComparableCanonical env.imports) acc)
                Dict.empty
                typeEnv

        inputs : Inputs
        inputs =
            inputModules tables

        -- Adds the module for `id`, which is of the module `home` and names the modules `named`.
        add : Int -> ModuleName.Canonical -> Set String -> ( Dict Int ModuleName.Canonical, Dict String (Set String) ) -> ( Dict Int ModuleName.Canonical, Dict String (Set String) )
        add id home named ( acc, reach0 ) =
            let
                reach : Dict String (Set String)
                reach =
                    Set.foldl (addReach imports) reach0 named
            in
            ( case Maybe.andThen (\key -> Dict.get key homes) (unitModuleOf reach (ModuleName.toComparableCanonical home) named) of
                Just unitHome ->
                    Dict.insert id unitHome acc

                Nothing ->
                    acc
            , reach
            )

        addSpec : String -> ( Int, ( Dict Mono.SpecId ModuleName.Canonical, Dict String (Set String) ), InMemo ) -> ( Int, ( Dict Mono.SpecId ModuleName.Canonical, Dict String (Set String) ), InMemo )
        addSpec sym ( specId, acc, memo ) =
            if String.isEmpty sym then
                ( specId + 1, acc, memo )

            else
                case known.unit specId of
                    Just (Just unitHome) ->
                        ( specId + 1, Tuple.mapFirst (Dict.insert specId unitHome) acc, memo )

                    Just Nothing ->
                        ( specId + 1, acc, memo )

                    Nothing ->
                        case entryOf tables specId of
                            Just ( Mono.Global home _, t ) ->
                                case typeInputs inputs t memo of
                                    ( named, memo1 ) ->
                                        ( specId + 1, add specId home named acc, memo1 )

                            _ ->
                                ( specId + 1, acc, memo )

        addLambda : Int -> Engine.MemberKey -> ( ( Dict Int ModuleName.Canonical, Dict String (Set String) ), InMemo ) -> ( ( Dict Int ModuleName.Canonical, Dict String (Set String) ), InMemo )
        addLambda member key ( acc, memo ) =
            case ( key, Dict.get member known.lambdaUnits ) of
                ( Engine.KeyLambda (Engine.FamilyKey raw _ _) _, Nothing ) ->
                    case holderModule tables raw of
                        Just home ->
                            case memberInputs inputs member memo of
                                ( named, memo1 ) ->
                                    ( add member home named acc, memo1 )

                        Nothing ->
                            ( acc, memo )

                ( _, Just (Just unitHome) ) ->
                    ( Tuple.mapFirst (Dict.insert member unitHome) acc, memo )

                _ ->
                    ( acc, memo )
    in
    case Array.foldl addSpec ( 0, ( Dict.empty, Dict.empty ), emptyInMemo ) symbols of
        ( _, ( specs, reach ), memo ) ->
            { specs = specs
            , lambdas = Dict.foldl addLambda ( ( Dict.empty, reach ), memo ) tables.keyOf |> Tuple.first |> Tuple.first
            }


{-| Returns the module that source lambda `raw` is in, if it has a holder name.
-}
holderModule : Tables -> Int -> Maybe ModuleName.Canonical
holderModule tables raw =
    Dict.get raw tables.holders
        |> Maybe.andThen (FreeLocals.holderGlobalName >> BodyHash.globalNamed)
        |> Maybe.map (\(TOpt.Global home _) -> home)


{-| Returns the module of `named` that `unitModulesOf` takes for a global of the module
`home`, if there is one. `reach` has the modules that each of `named` imports.
-}
unitModuleOf : Dict String (Set String) -> String -> Set String -> Maybe String
unitModuleOf reach home named =
    let
        imports : String -> Set String
        imports key =
            Maybe.withDefault Set.empty (Dict.get key reach)

        candidates : Set String
        candidates =
            Set.filter (\key -> Set.member home (imports key)) named
    in
    Set.toList candidates
        |> List.map (\key -> ( Set.size (Set.intersect candidates (imports key)), key ))
        |> List.maximum
        |> Maybe.map Tuple.second


{-| Adds to `reach` the modules that the module `key` imports, directly or through
others, unless `reach` has them. `imports` has the direct ones of each module.
-}
addReach : Dict String (List String) -> String -> Dict String (Set String) -> Dict String (Set String)
addReach imports key reach =
    let
        go : List String -> Set String -> Set String
        go todo seen =
            case todo of
                [] ->
                    seen

                next :: rest ->
                    if Set.member next seen then
                        go rest seen

                    else
                        go (importsOf next ++ rest) (Set.insert next seen)

        importsOf : String -> List String
        importsOf name =
            Maybe.withDefault [] (Dict.get name imports)
    in
    if Dict.member key reach then
        reach

    else
        Dict.insert key (go (importsOf key) Set.empty) reach



-- ====== NAMES DUMP ======


{-| Returns the rows about source lambdas and specs for the names dump
(`Compiler.GenerateMlir.NamesDump`). `named` is the graph `nameSpecs` made, and
`raw` the graph from before pruning that it was named from. There are two kinds of
row, with columns separated by tabs:

  - `srclambda`, a source lambda's holder name, the global that holds it, and the
    holder name again. There is one for each entry of `holders`.
  - `@spec`, a spec's symbol, and `shape=<S> in=<names>`. There is one for each spec
    with a stable symbol. `<S>` is the hash of its key with source lambdas written
    only by the global that holds them. `<names>` are the holder names of the source
    lambdas and the names of the globals found in its key, sorted and joined by commas,
    or `-` if there are none.

A lambda's holder name can change when another lambda is added to the same place
of the same definition. By itself that changes the symbols of the specs whose keys name the
lambda, but not their shapes.

-}
dumpRows : Program -> Dict Int String -> Engine.LssMemberTable -> Mono.MonoGraph -> Mono.MonoGraph -> List String
dumpRows program holders table (Mono.MonoGraph raw) (Mono.MonoGraph named) =
    let
        tables =
            buildTables (\_ -> False) (Just program) holders table raw.registry

        erased =
            { tables | holders = Dict.map (\_ h -> holderOnly h) holders }

        memo0 =
            memoWith Dict.empty

        srcRows =
            Dict.foldl
                (\_ tok acc -> String.join "\t" [ "srclambda", tok, String.dropRight 1 (holderOnly tok), tok ] :: acc)
                []
                holders

        ( specRows, _, _ ) =
            Array.foldl
                (\sym ( acc, i, ( memo, inMemo ) ) ->
                    case ( String.isEmpty sym, Array.get i raw.registry.reverseMapping |> Maybe.andThen identity ) of
                        ( False, Just ( g, t ) ) ->
                            let
                                ( shape, memo1 ) =
                                    StableNames.hashSpecKey (instanceToken erased) g t memo

                                ( ins, inMemo1 ) =
                                    typeInputs (inputNames tables) t inMemo

                                inText =
                                    if Set.isEmpty ins then
                                        "-"

                                    else
                                        String.join "," (Set.toList ins)
                            in
                            ( String.join "\t" [ "@spec", sym, "shape=" ++ String.fromInt shape ++ " in=" ++ inText ] :: acc
                            , i + 1
                            , ( memo1, inMemo1 )
                            )

                        _ ->
                            ( acc, i + 1, ( memo, inMemo ) )
                )
                ( [], 0, ( memo0, emptyInMemo ) )
                named.registry.symbols
    in
    srcRows ++ specRows


{-| Returns a holder name up to and including its last `#`, which is the name of
the global that holds the lambda and the `#`. A string without a `#` is returned
unchanged.
-}
holderOnly : String -> String
holderOnly tok =
    case List.reverse (String.indexes "#" tok) of
        i :: _ ->
            String.left (i + 1) tok

        [] ->
            tok


{-| What `typeInputs` collects: a string for a source lambda, by its id, and one for a
global that stands in a type as a function.
-}
type alias Inputs =
    { tables : Tables
    , ofLambda : Int -> Maybe String
    , ofGlobal : TOpt.Global -> String
    }


{-| Collects the holder names of source lambdas and the names of globals.
-}
inputNames : Tables -> Inputs
inputNames tables =
    { tables = tables
    , ofLambda = \lam -> Dict.get lam tables.holders
    , ofGlobal = TOpt.toComparableGlobal
    }


{-| Collects the modules of source lambdas and of globals, as
`ModuleName.toComparableCanonical` writes them.
-}
inputModules : Tables -> Inputs
inputModules tables =
    let
        moduleOf : TOpt.Global -> String
        moduleOf (TOpt.Global home _) =
            ModuleName.toComparableCanonical home
    in
    { tables = tables
    , ofLambda = \lam -> Maybe.map ModuleName.toComparableCanonical (holderModule tables lam)
    , ofGlobal = moduleOf
    }


{-| The state of `typeInputs`: what was already found for a member and for a type, and
the members being looked at (`visiting`). It is good for one `Inputs` only.
-}
type alias InMemo =
    { members : Dict Int (Set String)
    , types : Kv.Kv (Hash.Hashed Mono.MonoType) (Set String)
    , visiting : Set Int
    }


{-| An `InMemo` with nothing found yet.
-}
emptyInMemo : InMemo
emptyInMemo =
    { members = Dict.empty, types = Kv.empty, visiting = Set.empty }


{-| Returns what `inputs` collects of the source lambdas and globals that the lambda sets
of a type name, directly or inside the keys of their members.
-}
typeInputs : Inputs -> Mono.MonoType -> InMemo -> ( Set String, InMemo )
typeInputs inputs mt memo =
    let
        kids ts m0 =
            List.foldl
                (\ht ( acc, m ) ->
                    case childInputs inputs ht m of
                        ( s1, m1 ) ->
                            ( Set.union s1 acc, m1 )
                )
                ( Set.empty, m0 )
                ts

        members ms m0 =
            List.foldl
                (\mid ( acc, m ) ->
                    case memberInputs inputs mid m of
                        ( s1, m1 ) ->
                            ( Set.union s1 acc, m1 )
                )
                ( Set.empty, m0 )
                ms
    in
    case mt of
        Mono.MList inner ->
            kids [ inner ] memo

        Mono.MTuple shape ->
            kids (Mono.tupleToList shape) memo

        Mono.MRecord fields ->
            kids (Dict.values fields) memo

        Mono.MCustom _ _ args ->
            kids args memo

        Mono.MFunction anno args ret ->
            let
                ( fromAnno, memo1 ) =
                    case anno of
                        Mono.LSet ms ->
                            members ms memo

                        Mono.LPartial ms ->
                            members ms memo

                        _ ->
                            ( Set.empty, memo )

                ( fromKids, memo2 ) =
                    kids (ret :: args) memo1
            in
            ( Set.union fromAnno fromKids, memo2 )

        _ ->
            ( Set.empty, memo )


{-| Returns `typeInputs` of a child type, from the memo when it is there.
-}
childInputs : Inputs -> Hash.Hashed Mono.MonoType -> InMemo -> ( Set String, InMemo )
childInputs inputs ht memo =
    case Kv.get ht memo.types of
        Just s ->
            ( s, memo )

        Nothing ->
            case typeInputs inputs (Hash.value ht) memo of
                ( s, memo1 ) ->
                    ( s, { memo1 | types = Kv.insert ht s memo1.types } )


{-| Returns `typeInputs` of member `mid`: of its key, or of the source lambda whose id it
is. A member that is neither, or that is being looked at already, gives nothing.
-}
memberInputs : Inputs -> Int -> InMemo -> ( Set String, InMemo )
memberInputs ({ tables } as inputs) mid memo =
    case Dict.get mid memo.members of
        Just s ->
            ( s, memo )

        Nothing ->
            if Set.member mid memo.visiting then
                ( Set.empty, memo )

            else
                case Dict.get mid tables.keyOf of
                    Just key ->
                        case keyInputs inputs key { memo | visiting = Set.insert mid memo.visiting } of
                            ( s, memo1 ) ->
                                ( s, { memo1 | members = Dict.insert mid s memo1.members, visiting = Set.remove mid memo1.visiting } )

                    Nothing ->
                        ( Maybe.withDefault Set.empty (Maybe.map Set.singleton (inputs.ofLambda mid)), memo )


{-| Returns `typeInputs` of a member key: of the lambda or global it is about, and of its
qualifier and capture signature. A kernel function and a record accessor give nothing.
-}
keyInputs : Inputs -> Engine.MemberKey -> InMemo -> ( Set String, InMemo )
keyInputs ({ tables } as inputs) key memo =
    let
        qual q m =
            case q of
                Engine.QualType t ->
                    childInputs inputs t m

                Engine.QualSpecId specId ->
                    case entryOf tables specId of
                        Just ( _, t ) ->
                            typeInputs inputs (Mono.widenSets t) m

                        Nothing ->
                            ( Set.empty, m )

        family (Engine.FamilyKey raw q _) m =
            case qual q m of
                ( s, m1 ) ->
                    case inputs.ofLambda raw of
                        Just input ->
                            ( Set.insert input s, m1 )

                        Nothing ->
                            ( s, m1 )

        sigMember sm ( acc, m ) =
            case sm of
                Engine.SigMember id ->
                    case memberInputs inputs id m of
                        ( s, m1 ) ->
                            ( Set.union s acc, m1 )

                Engine.SigFamily fam ->
                    case Dict.get fam tables.familyKeyOf of
                        Just fk ->
                            case family fk m of
                                ( s, m1 ) ->
                                    ( Set.union s acc, m1 )

                        Nothing ->
                            ( acc, m )
    in
    case key of
        Engine.KeyGround g q ->
            qual q memo |> Tuple.mapFirst (Set.insert (inputs.ofGlobal g))

        Engine.KeyGlobal g ->
            ( Set.singleton (inputs.ofGlobal g), memo )

        Engine.KeyCtor g ->
            ( Set.singleton (inputs.ofGlobal g), memo )

        Engine.KeyPap g _ ->
            ( Set.singleton (inputs.ofGlobal g), memo )

        Engine.KeyLambda fk sig ->
            let
                ( fromFamily, memo1 ) =
                    family fk memo
            in
            case Engine.parseCaptureSig sig of
                Just entries ->
                    List.foldl
                        (\( _, toks ) acc ->
                            List.foldl
                                (\tok acc2 ->
                                    case tok of
                                        Engine.SigSet _ ms ->
                                            List.foldl sigMember acc2 ms

                                        Engine.SigUnknown ->
                                            acc2

                                        Engine.SigVariable ->
                                            acc2
                                )
                                acc
                                toks
                        )
                        ( fromFamily, memo1 )
                        entries

                Nothing ->
                    ( fromFamily, memo1 )

        Engine.KeyKernel _ _ ->
            ( Set.empty, memo )

        Engine.KeyAccessor _ ->
            ( Set.empty, memo )



-- ====== CANONICAL TYPE STRINGS ======


{-| What `canonType` and `canonMember` read, and what they have computed so far.
It is made by `canonInit`, and each call returns the one to use for the next.
-}
type alias Canon =
    { tables : Tables
    , memo : Memo
    }


{-| Creates a `Canon` from the program's `FreeLocals.lambdaHolders`, the engine's
member table and the registry. A member interned afterwards is not known to it.
-}
canonInit : Dict Int String -> Engine.LssMemberTable -> Mono.SpecializationRegistry -> Canon
canonInit holders table registry =
    { tables = buildTables (\_ -> False) Nothing holders table registry
    , memo = memoWith Dict.empty
    }


{-| Returns what `canonInit` does for the program, the member table and the registry that
`hashes` was made from.
-}
canonOf : Hashes -> Canon
canonOf { tables } =
    { tables = { tables | node = \_ -> Nothing, bodies = \_ -> Nothing, freeLocals = Dict.empty, annotations = Data.Map.empty }
    , memo = memoWith Dict.empty
    }


{-| Returns a type as a string in which lambda-set members are written by their
tokens, sorted within each set, so that types can be ordered without reading
member ids.

The string leaves out the id of a type variable and the provenance code of a ⊤
(`Mono.LTop`). An open number differs from `Int` in it, and a partial set
(`Mono.LPartial`) from a complete one.

-}
canonType : Mono.MonoType -> Canon -> ( String, Canon )
canonType t canon =
    let
        ( parts, memo1 ) =
            canonFrags canon.tables t ( [], canon.memo )
    in
    ( String.concat (List.reverse parts), { canon | memo = memo1 } )


{-| Adds the pieces of a type's string to the front of the list, the last one
first.
-}
canonFrags : Tables -> Mono.MonoType -> ( List String, Memo ) -> ( List String, Memo )
canonFrags tables t ( acc, memo ) =
    let
        child h a =
            canonFrags tables (Hash.value h) a

        many hs a =
            List.foldl (\h ( ac, m ) -> child h ( "," :: ac, m )) a hs
    in
    case t of
        Mono.MInt ->
            ( "I" :: acc, memo )

        Mono.MFloat ->
            ( "F" :: acc, memo )

        Mono.MBool ->
            ( "B" :: acc, memo )

        Mono.MChar ->
            ( "C" :: acc, memo )

        Mono.MString ->
            ( "S" :: acc, memo )

        Mono.MUnit ->
            ( "U" :: acc, memo )

        Mono.MVar _ Mono.CNumber ->
            ( "N" :: acc, memo )

        Mono.MVar _ Mono.CEcoValue ->
            ( "V" :: acc, memo )

        Mono.MList x ->
            child x ( "L(" :: acc, memo ) |> Tuple.mapFirst ((::) ")")

        Mono.MTuple shape ->
            many (Mono.tupleToList shape) ( "T(" :: acc, memo ) |> Tuple.mapFirst ((::) ")")

        Mono.MRecord fields ->
            Dict.foldl (\k h ( ac, m ) -> child h ( (k ++ ":") :: ac, m )) ( "R{" :: acc, memo ) fields |> Tuple.mapFirst ((::) "}")

        Mono.MCustom home name args ->
            many args ( ("X" ++ Mono.toComparableGlobal (Mono.Global home name) ++ "(") :: acc, memo ) |> Tuple.mapFirst ((::) ")")

        Mono.MFunction anno args ret ->
            let
                ( annoStr, memo1 ) =
                    canonAnno tables anno memo
            in
            child ret (many args ( ("A" ++ annoStr ++ "(") :: acc, memo1 ) |> Tuple.mapFirst ((::) "->")) |> Tuple.mapFirst ((::) ")")


{-| Returns the string of a lambda-set annotation: `T` for a ⊤ whatever its
provenance code, `v` and its number for a variable, and `S[...]` or `P[...]` with
the sorted member tokens for a complete or partial set.
-}
canonAnno : Tables -> Mono.LambdaSetAnno -> Memo -> ( String, Memo )
canonAnno tables anno memo =
    let
        toks ms m0 =
            List.foldl (\mid ( ts, m ) -> Tuple.mapFirst (\tok -> tok :: ts) (memberToken tables mid m)) ( [], m0 ) ms
                |> Tuple.mapFirst (List.sort >> String.join " ")
    in
    case anno of
        Mono.LTop _ ->
            ( "T", memo )

        Mono.LVar n ->
            ( "v" ++ String.fromInt n, memo )

        Mono.LSet ms ->
            toks ms memo |> Tuple.mapFirst (\x -> "S[" ++ x ++ "]")

        Mono.LPartial ms ->
            toks ms memo |> Tuple.mapFirst (\x -> "P[" ++ x ++ "]")


{-| Returns the token of member `mid`, a string by which members can be ordered
without reading their ids. It is `M<hash>` for an interned member and `L<holder>`
for a source lambda's id. An id that is neither is written by its number.
-}
canonMember : Int -> Canon -> ( String, Canon )
canonMember mid canon =
    case memberToken canon.tables mid canon.memo of
        ( tok, memo1 ) ->
            ( tok, { canon | memo = memo1 } )
