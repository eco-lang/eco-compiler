module Compiler.Monomorphize.Solver.MemberNames exposing
    ( Census, emptyCensus, censusToDict
    , nameSpecs, nameSpecsWithoutMembers
    , dumpRows
    , Canon, canonInit, canonType, canonMember
    )

{-| The stable symbols of specializations (NAME\_001, steps S2a to S2c of the
stable-identities plan): each spec's symbol is `<Mod>_<name>_$_<H>`, where `H`
is the `StableHash` of the spec's key, its global and its stored type at the
end of monomorphization (`Compiler.IR.Mono.StableNames.assignSpecSymbols`).

A stored type names lambda-set members by their ids, which the engine hands out
from one run-wide supply in discovery order, so the hash must not read them.
Each member is written instead by a token derived from its interned key
(`Engine.MemberKey`), recursively, by `memberHash`:

  - a global, constructor, kernel, accessor or partial application by its name;
  - a ground member by its global and its qualifier;
  - a lambda instance by its source lambda's holder name
    (`FreeLocals.lambdaHolders`: holder global, the names of the `let`
    definitions around the lambda, and its position among their lambdas;
    never the run-wide source-lambda id, so adding a lambda to one local
    definition renames no lambda of another), its qualifier, its instance tag (a hash of
    per-spec let-instance ordinals) and its capture signature with each member
    written by its own token and each captured family by its family's token
    (`Engine.parseCaptureSig`), each set re-sorted as tokens;
  - a qualifier by its widened type (`QualType`), or by the global and widened
    stored type of the spec it names (`QualSpecId`, counted as
    `qualSpecIdRendered`; under LSS every spec has a widened key, so 0 is
    expected);
  - a source-lambda id used as a member un-interned by its holder name.

An interned member's token is `M` and the hash of its key's fragments, so a
token is short whatever the member's key holds; the tokens are memoized, and a
member reached again while its own token is being computed is written `^` and
counted as `memberCycle` (a captured lambda is named by its family, never by
its signature). A member id with no key and no holder is written by its id and
counted as `unknownMember`. Both would depend on order, so with the solver's
members (`nameSpecs`) either, or a spec-symbol clash, crashes. The hashes of all interned
members, and of the holder token of every source lambda, are kept in the graph
as `lssMemberHashes`: ABI cloning takes a member's closure kind from there.

Only the specs that survive the engine's pruning are named, from their keys
before pruning: those are the keys MONO\_005 makes unique, and pruning's
closing of residual number variables could merge two of them.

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


{-| The counts of the stable naming of specs, each expected to be 0 on a
whole program: see the module docstring. `collisionGroups` counts symbols that
more than one spec hashed to.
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


{-| The census as the graph's `nameCensus`, by counter name.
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


{-| What a member token is computed from: the inverted member and family
tables, the holder names of source lambdas, and the registry's entries (for a
`QualSpecId` qualifier).
-}
type alias Tables =
    { keyOf : Dict Int Engine.MemberKey
    , familyKeyOf : Dict Int Engine.FamilyKey
    , holders : Dict Int String
    , entries : Array (Maybe ( Mono.Global, Mono.MonoType ))
    }


{-| The memo of member and family tokens, the members whose tokens are being
computed, and the census.
-}
type alias Memo =
    { members : Dict Int String
    , families : Dict Int String
    , types : Kv.Kv (Hash.Hashed Mono.MonoType) String
    , visiting : Set Int
    , census : Census
    }


{-| The `StableNames.TypeHasher` of the member tokens, its type memo in `Memo`.
-}
hasher : Tables -> StableNames.TypeHasher Memo
hasher tables =
    { member = memberToken tables
    , getType = \t memo -> Kv.get t memo.types
    , putType = \t tok memo -> { memo | types = Kv.insert t tok memo.types }
    }


{-| Returns `pruned` with a stable symbol for every spec it keeps
(`StableNames.assignSpecSymbols`), named from its key in `raw`, the graph
before pruning, with the member tokens of the module docstring; and with
`lssMemberHashes` and `nameCensus` filled. `holders` is
`FreeLocals.lambdaHolders` of the program and `table` the engine's member
table. Crashes when the census counts a member cycle (`memberCycle`), a member
with no key (`unknownMember`) or a symbol clash (`collisionGroups`): each would
name something by the order it was met in
(plans/incremental-front-end-03-order-free-output.md B6).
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
            -- Each of these names something by the order it was met in
            -- (plans/incremental-front-end-03-order-free-output.md B6).
            crash
                ("stable spec naming: "
                    ++ String.join ", " (List.map (\k -> k ++ "=" ++ String.fromInt (census k)) bad)
                    ++ " (NAME_001; each is order-dependent and expected 0)"
                )


{-| `nameSpecs` without its checks.
-}
nameSpecsWith : Dict Int String -> Engine.LssMemberTable -> Mono.MonoGraph -> Mono.MonoGraph -> Mono.MonoGraph
nameSpecsWith holders table (Mono.MonoGraph raw) (Mono.MonoGraph pruned) =
    let
        tables : Tables
        tables =
            buildTables holders table raw.registry

        -- Every interned member, in id order, so that the hashes are all kept.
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


{-| The inverted member and family tables, with `holders` and the registry's
entries.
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


{-| Adds the hash of source lambda `lam`'s holder token (`L` and its holder
name, the token `memberToken` writes for it) unless `lam` is an interned
member id: a source-lambda id used as a member un-interned (wherever the
engine mints no qualified id) then has a stable closure kind too
(`AbiCloning.kindIdFor`, NAME\_001 clause 4). The engine seeds its member
supply above the source-lambda ids, so the two never share an id; the check
only mirrors `memberToken`'s precedence.
-}
addHolderHash : Dict Int Engine.MemberKey -> Int -> String -> Dict Int Int -> Dict Int Int
addHolderHash keyOf lam holder acc =
    if Dict.member lam keyOf then
        acc

    else
        Dict.insert lam (StableHash.finish (StableHash.string ("L" ++ holder) StableHash.init)) acc


{-| `nameSpecs` for a graph whose engine interns no members (the substitution
engine): a source-lambda id is written by its holder name, and any other member
id by its id, counted as `unknownMember`.
-}
nameSpecsWithoutMembers : Dict Int String -> Mono.MonoGraph -> Mono.MonoGraph -> Mono.MonoGraph
nameSpecsWithoutMembers holders raw pruned =
    nameSpecsWith holders Engine.emptyMemberTable raw pruned



-- ====== TOKENS ======


{-| Returns the token member `mid` is written as inside a type: `M<hash>` for
an interned member, `L` and its holder name for an un-interned source-lambda
id, and `?<id>` (counted) for anything else.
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


bump : (Census -> Census) -> Memo -> Memo
bump f memo =
    { memo | census = f memo.census }


type alias Acc =
    ( StableHash.State, Memo )


emit : String -> Acc -> Acc
emit s ( st, memo ) =
    ( StableHash.string s st, memo )


{-| Emits the token a function of the memo gives.
-}
emitToken : (Memo -> ( String, Memo )) -> Acc -> Acc
emitToken f ( st, memo ) =
    case f memo of
        ( tok, memo1 ) ->
            ( StableHash.string tok st, memo1 )


{-| Runs a token function on the memo inside an accumulator.
-}
lift : (Int -> Memo -> ( String, Memo )) -> Int -> Acc -> ( String, Acc )
lift f i ( st, memo ) =
    case f i memo of
        ( tok, memo1 ) ->
            ( tok, ( st, memo1 ) )


{-| Streams the fragments of a member key into the hash.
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


{-| Streams a family key: `l`, the source lambda's holder name, the qualifier
and the instance tag.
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


walkTGlobal : TOpt.Global -> Acc -> Acc
walkTGlobal (TOpt.Global (ModuleName.Canonical ( author, project ) moduleName) name) acc =
    acc |> emit author |> emit project |> emit moduleName |> emit name


{-| Streams a capture signature with every member and family written by its
token and each set re-sorted. A signature that does not parse is streamed as
it is and counted as `unknownMember`.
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


{-| Returns the full rendering of member `mid`'s key, members inside it
rendered the same way down to `depth` levels, then by their tokens' kind and
id. It is injective on keys as far as it goes, and is used only to order specs
whose hashes clash (`StableNames.assignSpecSymbols`), so it is not memoized.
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


{-| The monomorphization part of the names dump (`names.dump`,
`Compiler.GenerateMlir.NamesDump`), for `named`, the graph `nameSpecs` returned
from `raw`:

  - `srclambda<TAB><token><TAB><holder><TAB><token>`: every source lambda's
    holder token (`holders`, `FreeLocals.lambdaHolders`), and the name of the
    global that holds it (the token up to its last `#`);
  - `@spec<TAB><symbol><TAB>shape=<S> in=<tokens>`: for every named spec, the
    extra column code generation appends to its `spec` row. `<S>` is the hash
    of its key with every source lambda written by its holder alone (what is
    left of the key when no lambda's identity within its holder counts), and
    `<tokens>` the sorted holder tokens of the source lambdas its key names, at
    any depth (`-` when none).

So a locality check can tell a spec renamed only because a source lambda
inside its key was renamed (equal shape, and every token still present after
the edit) from one whose key changed.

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


{-| A holder token without what follows its last `#`: the holder global's
name and the `#`.
-}
holderOnly : String -> String
holderOnly tok =
    case List.reverse (String.indexes "#" tok) of
        i :: _ ->
            String.left (i + 1) tok

        [] ->
            tok


{-| The memo of `typeInputs`: the source-lambda holder tokens of each member
and of each hash-consed type, and the members being visited.
-}
type alias InMemo =
    { members : Dict Int (Set String)
    , types : Kv.Kv (Hash.Hashed Mono.MonoType) (Set String)
    , visiting : Set Int
    }


{-| The holder tokens of the source lambdas a type names through its
lambda-set members, at any depth.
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


childInputs : Tables -> Hash.Hashed Mono.MonoType -> InMemo -> ( Set String, InMemo )
childInputs tables ht memo =
    case Kv.get ht memo.types of
        Just s ->
            ( s, memo )

        Nothing ->
            case typeInputs tables (Hash.value ht) memo of
                ( s, memo1 ) ->
                    ( s, { memo1 | types = Kv.insert ht s memo1.types } )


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


{-| The tables and memo `canonType` and `canonMember` work from.
-}
type alias Canon =
    { tables : Tables
    , memo : Memo
    }


{-| A `Canon` over the member table and registry as they stand.
-}
canonInit : Dict Int String -> Engine.LssMemberTable -> Mono.SpecializationRegistry -> Canon
canonInit holders table registry =
    { tables = buildTables holders table registry
    , memo = { members = Dict.empty, families = Dict.empty, types = Kv.empty, visiting = Set.empty, census = emptyCensus }
    }


{-| A rendering of a type that does not read member ids or type-variable ids:
every member is written by its token (`memberToken`), each set sorted by token,
and every annotation in full (set, partial, variable number, ⊤ code), so that
two types that differ only in the order the run met their members render
alike, and two types that differ in anything else render differently, except
for the ids of boxed variables and the provenance codes of ⊤s. The solver sorts
and elects by it where a SpecId would follow the work order (MONO\_039).
-}
canonType : Mono.MonoType -> Canon -> ( String, Canon )
canonType t canon =
    let
        ( parts, memo1 ) =
            canonFrags canon.tables t ( [], canon.memo )
    in
    ( String.concat (List.reverse parts), { canon | memo = memo1 } )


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


canonAnno : Tables -> Mono.LambdaSetAnno -> Memo -> ( String, Memo )
canonAnno tables anno memo =
    let
        toks ms m0 =
            List.foldl (\mid ( ts, m ) -> Tuple.mapFirst (\tok -> tok :: ts) (memberToken tables mid m)) ( [], m0 ) ms
                |> Tuple.mapFirst (List.sort >> String.join " ")
    in
    case anno of
        Mono.LTop _ ->
            -- The provenance code is left out: it is for counting only.
            ( "T", memo )

        Mono.LVar n ->
            ( "v" ++ String.fromInt n, memo )

        Mono.LSet ms ->
            toks ms memo |> Tuple.mapFirst (\x -> "S[" ++ x ++ "]")

        Mono.LPartial ms ->
            toks ms memo |> Tuple.mapFirst (\x -> "P[" ++ x ++ "]")


{-| The stable token of member `mid` (`memberToken`): a function of its member
key tree, not of its id. The μ-tie breaks ties by it (LSS\_018).
-}
canonMember : Int -> Canon -> ( String, Canon )
canonMember mid canon =
    case memberToken canon.tables mid canon.memo of
        ( tok, memo1 ) ->
            ( tok, { canon | memo = memo1 } )
