module Compiler.Monomorphize.Solver.MemberNames exposing
    ( Census, emptyCensus, censusToDict
    , nameSpecs, nameSpecsWithoutMembers
    , dumpRows
    , Canon, canonInit, canonType, canonMember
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
without the capture signature, as `F<hash>`.

The tokens have three uses. `nameSpecs` gives a graph its symbols
(`Compiler.IR.Mono.StableNames.assignSpecSymbols`) and its `lssMemberHashes`.
`dumpRows` writes rows about those names for comparing two builds. `canonType` and
`canonMember` give strings by which types and members can be ordered without
reading their ids.

The specs named are those that pruning kept, but each is hashed at the type it had
before. Pruning also closes type variables found to be numbers, which can make the
types of two specs equal.

@docs Census, emptyCensus, censusToDict
@docs nameSpecs, nameSpecsWithoutMembers
@docs dumpRows
@docs Canon, canonInit, canonType, canonMember

-}

import Array exposing (Array)
import Compiler.Core.StableHash as StableHash
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.Monomorphize.Solver.Engine as Engine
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
    }


{-| A census with every count 0.
-}
emptyCensus : Census
emptyCensus =
    { qualSpecIdRendered = 0, memberCycle = 0, unknownMember = 0, collisionGroups = 0, namedSpecs = 0, members = 0 }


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
        ]



-- ====== NAMING ======


{-| What a member token is computed from.

`keyOf` and `familyKeyOf` give the key of a member id and of a family number.
`holders` gives the holder name of a source lambda's id. `entries` gives the global
and type of a SpecId, for a key that names a spec.

-}
type alias Tables =
    { keyOf : Dict Int Engine.MemberKey
    , familyKeyOf : Dict Int Engine.FamilyKey
    , holders : Dict Int String
    , entries : Array (Maybe ( Mono.Global, Mono.MonoType ))
    }


{-| The state of computing tokens: the tokens already known of members, families
and types, the members whose tokens are being computed (`visiting`), and the
counts so far.
-}
type alias Memo =
    { members : Dict Int String
    , families : Dict Int String
    , types : Kv.Kv (Hash.Hashed Mono.MonoType) String
    , visiting : Set Int
    , census : Census
    }


{-| Returns the `StableNames.TypeHasher` that writes members by `memberToken`
and keeps the tokens of types in the `Memo`.
-}
hasher : Tables -> StableNames.TypeHasher Memo
hasher tables =
    { member = memberToken tables
    , getType = \t memo -> Kv.get t memo.types
    , putType = \t tok memo -> { memo | types = Kv.insert t tok memo.types }
    }


{-| Returns `pruned` with a stable symbol for each spec it keeps, hashed from
the spec's global and type in `raw`, the graph before pruning. `holders` is the
program's `FreeLocals.lambdaHolders` and `table` the engine's member table.

The result's `lssMemberHashes` holds the hash in the token of each interned member
and, for each source lambda in `holders`, the hash of its `L<holder>` token. Its
`nameCensus` holds the counts of `Census`.

Crashes if `memberCycle`, `unknownMember` or `collisionGroups` is not 0, since a
name could then depend on more than its own spec.

-}
nameSpecs : Dict Int String -> Engine.LssMemberTable -> Mono.MonoGraph -> Mono.MonoGraph -> Mono.MonoGraph
nameSpecs holders table raw pruned =
    let
        ((Mono.MonoGraph named) as graph) =
            nameSpecsWith holders table raw pruned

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
nameSpecsWith : Dict Int String -> Engine.LssMemberTable -> Mono.MonoGraph -> Mono.MonoGraph -> Mono.MonoGraph
nameSpecsWith holders table (Mono.MonoGraph raw) (Mono.MonoGraph pruned) =
    let
        tables : Tables
        tables =
            buildTables holders table raw.registry

        -- Interned members that no spec's type names need a hash too.
        memo1 : Memo
        memo1 =
            Dict.foldl (\mid _ memo -> Tuple.second (memberToken tables mid memo))
                { members = Dict.empty, families = Dict.empty, types = Kv.empty, visiting = Set.empty, census = emptyCensus }
                tables.keyOf

        isLive i =
            case Array.get i pruned.registry.reverseMapping of
                Just (Just _) ->
                    True

                _ ->
                    False

        ( registry1, memo2, clashes ) =
            StableNames.assignSpecSymbols
                { hasher = hasher tables
                , fullMember = fullMemberString tables 8
                }
                memo1
                raw.registry.reverseMapping
                isLive
                pruned.registry

        census0 =
            memo2.census

        census =
            { census0
                | collisionGroups = clashes
                , namedSpecs = Array.foldl (\sym n -> if String.isEmpty sym then n else n + 1) 0 registry1.symbols
                , members = Dict.size tables.keyOf
            }

        internedHashes : Dict Int Int
        internedHashes =
            Dict.foldl
                (\mid tok acc ->
                    case String.toInt (String.dropLeft 1 tok) of
                        Just h ->
                            if Dict.member mid tables.keyOf then
                                Dict.insert mid h acc

                            else
                                acc

                        Nothing ->
                            acc
                )
                Dict.empty
                memo2.members
    in
    Mono.MonoGraph
        { pruned
            | registry = registry1
            , lssMemberHashes = Dict.foldl (addHolderHash tables.keyOf) internedHashes holders
            , nameCensus = censusToDict census
        }


{-| Returns the `Tables` for `holders`, the engine's member table and the specs
of `registry`.
-}
buildTables : Dict Int String -> Engine.LssMemberTable -> Mono.SpecializationRegistry -> Tables
buildTables holders table registry =
    { -- `byKey` and `families` are injective, so the fold order does not
      -- reach the inversions.
      keyOf = Kv.foldUnordered (\key mid acc -> Dict.insert mid key acc) Dict.empty table.byKey
    , familyKeyOf = Kv.foldUnordered (\fk fam acc -> Dict.insert fam fk acc) Dict.empty table.families
    , holders = holders
    , entries = registry.reverseMapping
    }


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
nameSpecsWithoutMembers : Dict Int String -> Mono.MonoGraph -> Mono.MonoGraph -> Mono.MonoGraph
nameSpecsWithoutMembers holders raw pruned =
    nameSpecsWith holders Engine.emptyMemberTable raw pruned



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
            acc |> emit "G" |> walkTGlobal g |> walkQualifier tables q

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
                acc |> walkFamily tables fk |> emit "|c:" |> walkSig tables sig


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
    acc1 |> walkQualifier tables q |> emit ("#" ++ String.fromInt tag)


{-| Adds a qualifier to the hash: a type by its token, or a spec by its global
and the token of its type with the lambda sets widened. A spec that is not in the
registry is added by its number and counted as unknown.
-}
walkQualifier : Tables -> Engine.KeyQualifier -> Acc -> Acc
walkQualifier tables q acc =
    case q of
        Engine.QualType t ->
            acc |> emit "q" |> emitToken (StableNames.childToken (hasher tables) t)

        Engine.QualSpecId specId ->
            let
                acc1 =
                    acc
                        |> emit "s"
                        |> Tuple.mapSecond (bump (\c -> { c | qualSpecIdRendered = c.qualSpecIdRendered + 1 }))
            in
            case Array.get specId tables.entries |> Maybe.andThen identity of
                Just ( g, t ) ->
                    acc1
                        |> StableNames.walkGlobal emit g
                        |> emit "@"
                        |> emitToken (StableNames.typeToken (hasher tables) (Mono.widenSets t))

                Nothing ->
                    acc1
                        |> emit ("?" ++ String.fromInt specId)
                        |> Tuple.mapSecond (bump (\c -> { c | unknownMember = c.unknownMember + 1 }))


{-| Adds a global to the hash: author, project, module and name.
-}
walkTGlobal : TOpt.Global -> Acc -> Acc
walkTGlobal (TOpt.Global (ModuleName.Canonical ( author, project ) moduleName) name) acc =
    acc |> emit author |> emit project |> emit moduleName |> emit name


{-| Adds a capture signature to the hash, its members and families written by
their tokens. A signature that does not parse is added as it is and counted as
unknown.
-}
walkSig : Tables -> String -> Acc -> Acc
walkSig tables sig acc =
    case Engine.parseCaptureSig sig of
        Just entries ->
            List.foldl
                (\( name, toks ) a ->
                    List.foldl (walkSigToken tables) (emit ("n" ++ name) a) toks
                )
                acc
                entries

        Nothing ->
            acc
                |> emit sig
                |> Tuple.mapSecond (bump (\c -> { c | unknownMember = c.unknownMember + 1 }))


{-| Adds one arrow of a capture signature to the hash: `?`, or the tokens of its
set in sorted order between brackets, with `~` in front for a partial set.
-}
walkSigToken : Tables -> Engine.SigToken -> Acc -> Acc
walkSigToken tables tok acc =
    case tok of
        Engine.SigUnknown ->
            emit "?" acc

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
                    case Array.get specId tables.entries |> Maybe.andThen identity of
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
    lambdas found in its key, sorted and joined by commas, or `-` if there are none.

A lambda's holder name can change when another lambda is added to the same
definition. By itself that changes the symbols of the specs whose keys name the
lambda, but not their shapes.

-}
dumpRows : Dict Int String -> Engine.LssMemberTable -> Mono.MonoGraph -> Mono.MonoGraph -> List String
dumpRows holders table (Mono.MonoGraph raw) (Mono.MonoGraph named) =
    let
        tables =
            buildTables holders table raw.registry

        erased =
            { tables | holders = Dict.map (\_ h -> holderOnly h) holders }

        memo0 =
            { members = Dict.empty, families = Dict.empty, types = Kv.empty, visiting = Set.empty, census = emptyCensus }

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
                                    StableNames.hashSpecKey (hasher erased) g t memo

                                ( ins, inMemo1 ) =
                                    typeInputs tables t inMemo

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
                ( [], 0, ( memo0, { members = Dict.empty, types = Kv.empty, visiting = Set.empty } ) )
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


{-| The state of collecting holder names: those already found for a member and for
a type, and the members whose names are being collected (`visiting`).
-}
type alias InMemo =
    { members : Dict Int (Set String)
    , types : Kv.Kv (Hash.Hashed Mono.MonoType) (Set String)
    , visiting : Set Int
    }


{-| Returns the holder names of the source lambdas that the lambda sets of a type
name, directly or inside the keys of their members.
-}
typeInputs : Tables -> Mono.MonoType -> InMemo -> ( Set String, InMemo )
typeInputs tables mt memo =
    let
        kids ts m0 =
            List.foldl
                (\ht ( acc, m ) ->
                    case childInputs tables ht m of
                        ( s1, m1 ) ->
                            ( Set.union s1 acc, m1 )
                )
                ( Set.empty, m0 )
                ts

        members ms m0 =
            List.foldl
                (\mid ( acc, m ) ->
                    case memberInputs tables mid m of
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
childInputs : Tables -> Hash.Hashed Mono.MonoType -> InMemo -> ( Set String, InMemo )
childInputs tables ht memo =
    case Kv.get ht memo.types of
        Just s ->
            ( s, memo )

        Nothing ->
            case typeInputs tables (Hash.value ht) memo of
                ( s, memo1 ) ->
                    ( s, { memo1 | types = Kv.insert ht s memo1.types } )


{-| Returns the holder names found in the key of member `mid`, or its own holder
name if it is a source lambda's id. A member with neither, or one whose names are
still being collected, gives none.
-}
memberInputs : Tables -> Int -> InMemo -> ( Set String, InMemo )
memberInputs tables mid memo =
    case Dict.get mid memo.members of
        Just s ->
            ( s, memo )

        Nothing ->
            if Set.member mid memo.visiting then
                ( Set.empty, memo )

            else
                case Dict.get mid tables.keyOf of
                    Just key ->
                        case keyInputs tables key { memo | visiting = Set.insert mid memo.visiting } of
                            ( s, memo1 ) ->
                                ( s, { memo1 | members = Dict.insert mid s memo1.members, visiting = Set.remove mid memo1.visiting } )

                    Nothing ->
                        case Dict.get mid tables.holders of
                            Just holder ->
                                ( Set.singleton holder, memo )

                            Nothing ->
                                ( Set.empty, memo )


{-| Returns the holder names in a member key: a lambda's own, and those in its
qualifier and capture signature. A ground member has only those in its qualifier,
and the other kinds of key have none.
-}
keyInputs : Tables -> Engine.MemberKey -> InMemo -> ( Set String, InMemo )
keyInputs tables key memo =
    let
        qual q m =
            case q of
                Engine.QualType t ->
                    childInputs tables t m

                Engine.QualSpecId specId ->
                    case Array.get specId tables.entries |> Maybe.andThen identity of
                        Just ( _, t ) ->
                            typeInputs tables (Mono.widenSets t) m

                        Nothing ->
                            ( Set.empty, m )

        family (Engine.FamilyKey raw q _) m =
            case qual q m of
                ( s, m1 ) ->
                    case Dict.get raw tables.holders of
                        Just holder ->
                            ( Set.insert holder s, m1 )

                        Nothing ->
                            ( s, m1 )

        sigMember sm ( acc, m ) =
            case sm of
                Engine.SigMember id ->
                    case memberInputs tables id m of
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
        Engine.KeyGround _ q ->
            qual q memo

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
                                )
                                acc
                                toks
                        )
                        ( fromFamily, memo1 )
                        entries

                Nothing ->
                    ( fromFamily, memo1 )

        _ ->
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
    { tables = buildTables holders table registry
    , memo = { members = Dict.empty, families = Dict.empty, types = Kv.empty, visiting = Set.empty, census = emptyCensus }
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
