module Compiler.Monomorphize.Solver.MemberNames exposing
    ( Census, emptyCensus, censusToDict
    , nameSpecs, nameSpecsWithoutMembers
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
    (`FreeLocals.lambdaHolders`: holder global and pre-order ordinal, never the
    run-wide source-lambda id), its qualifier, its instance tag (a hash of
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
counted as `memberCycle` (0 expected: a captured lambda is named by its family,
never by its signature). A member id with no key and no holder is written by
its id and counted as `unknownMember` (0 expected). The hashes of all interned
members are kept in the graph as `lssMemberHashes`.

Only the specs that survive the engine's pruning are named, from their keys
before pruning: those are the keys MONO\_005 makes unique, and pruning's
closing of residual number variables could merge two of them.

@docs Census, emptyCensus, censusToDict
@docs nameSpecs, nameSpecsWithoutMembers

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
table.
-}
nameSpecs : Dict Int String -> Engine.LssMemberTable -> Mono.MonoGraph -> Mono.MonoGraph -> Mono.MonoGraph
nameSpecs holders table (Mono.MonoGraph raw) (Mono.MonoGraph pruned) =
    let
        tables : Tables
        tables =
            { -- `byKey` and `families` are injective, so the fold order does not
              -- reach the inversions.
              keyOf = Kv.foldUnordered (\key mid acc -> Dict.insert mid key acc) Dict.empty table.byKey
            , familyKeyOf = Kv.foldUnordered (\fk fam acc -> Dict.insert fam fk acc) Dict.empty table.families
            , holders = holders
            , entries = raw.registry.reverseMapping
            }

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
    in
    Mono.MonoGraph
        { pruned
            | registry = registry1
            , lssMemberHashes =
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
            , nameCensus = censusToDict census
        }


{-| `nameSpecs` for a graph whose engine interns no members (the substitution
engine): a source-lambda id is written by its holder name, and any other member
id by its id, counted as `unknownMember`.
-}
nameSpecsWithoutMembers : Dict Int String -> Mono.MonoGraph -> Mono.MonoGraph -> Mono.MonoGraph
nameSpecsWithoutMembers holders raw pruned =
    nameSpecs holders Engine.emptyMemberTable raw pruned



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
