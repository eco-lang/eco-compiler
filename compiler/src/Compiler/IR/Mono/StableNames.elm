module Compiler.IR.Mono.StableNames exposing
    ( specSymbol, legacySpecSymbol, symbolOf, symbolsOf, insertCafTag
    , assignSpecSymbols, setSpecSymbols, SpecNaming, TypeHasher, typeToken, childToken, walkType, walkGlobal, hashSpecKey, renderSpecKey
    , setSymbol, derivedSymbol, cafSymbols, checkUnique, legacySymbolCount
    , lambdaSymbol, madeLambdaSymbol, legacyLambdaSymbol, LambdaNaming, closureUids, lambdaSymbols, lambdaSymbolsOf, lambdaCensus
    , tailSymbol, lazySymbol, legacyTailSymbol, legacyLazySymbol
    , typeKey, typeKeyPair, typeDescSymbol
    , displayName, canonicalToMLIRName, sanitizeName
    , inlinePrefix, isInlineName, csePrefix, copySuffix, numberedPrefix, sortLocals
    )

{-| An edit to one function of a program should not rename the code of unrelated
ones, or output that did not otherwise change could not be recognised and reused.
This module holds the naming rules that see to it.

A _stable_ name is made from what an entity is and from its owner, not from a
counter that runs over the whole program, such as a SpecId, a LambdaId uid or an
op id. A _legacy_ name contains such a counter. The setting `names.stable`, on by
default, asks for stable names.

A _specialization_ (spec) is one global at one type, and a _CAF_ is a definition
without arguments. This module has the rules for these stable names:

  - A specialization is `<Mod>_<name>_$_<H>`, or `accessor_<field>_$_<H>` for a
    record accessor (`specSymbol`), where `H` is the `StableHash` of its global and
    of a token for its type, which the caller supplies (`assignSpecSymbols`). Of specs that would so get one symbol,
    all but the first in key order get `_<j>` appended. A CAF that global
    optimization splits off a define is the define's symbol with `_caf` before its
    `_$_` (`insertCafTag`). `Compiler.MonoOpt.CafHoist` names the CAFs it hoists out
    of specs, with the functions here.
  - A local tail-recursive function is `_tail_<disp>$<k>$<enclosing>` and a
    `VirtualDom.lazy` thunk is `_lazy<n>$<k>$<enclosing>`, where `<enclosing>`
    is the symbol of the function whose body defines it, `<k>` counts the tail
    functions and thunks minted in that function, from 0, and `<disp>` is the
    `displayName` of the local's Elm name. `displayName` contains no `$`, so the
    first `$` ends it.
  - A closure made from a lambda of the source is `<owner>_lambda_<P>`
    (`lambdaSymbols`), where `<owner>` is the symbol of the specialization whose final
    body holds it and `<P>` the `StableHash` of the lambda's place in the source
    (`registry.lambdaPlaces`). Further copies of one lambda in that body get `_<j>`
    appended, with `j` from 1. A closure the compiler made is `<owner>_lambda_w<k>`,
    where `<k>` counts those of the body, from 0. Both follow the body's
    `Traverse.foldExprAccFirst` order.
  - A type is named by its descriptor symbol `__eco_type_<A>_<B>`
    (`typeDescSymbol` of `typeKeyPair`) with `names.typeDescs` on as well, which is
    the default. With `names.stable` alone, a type id written in a function body is
    the number `typeKey`, 2^32 plus the hash of the type's layout key.

A specialization's symbol is `registry.symbols[specId]` when that is set
(`symbolOf`), and otherwise its `legacySpecSymbol`.

`canonicalToMLIRName` and `sanitizeName` live here because `Compiler.IR` must
not import `Compiler.GenerateMlir`; `Compiler.GenerateMlir.Names` exposes them
to the back end.

@docs specSymbol, legacySpecSymbol, symbolOf, symbolsOf, insertCafTag
@docs assignSpecSymbols, setSpecSymbols, SpecNaming, TypeHasher, typeToken, childToken, walkType, walkGlobal, hashSpecKey, renderSpecKey
@docs setSymbol, derivedSymbol, cafSymbols, checkUnique, legacySymbolCount
@docs lambdaSymbol, madeLambdaSymbol, legacyLambdaSymbol, LambdaNaming, closureUids, lambdaSymbols, lambdaSymbolsOf, lambdaCensus
@docs tailSymbol, lazySymbol, legacyTailSymbol, legacyLazySymbol
@docs typeKey, typeKeyPair, typeDescSymbol
@docs displayName, canonicalToMLIRName, sanitizeName
@docs inlinePrefix, isInlineName, csePrefix, copySuffix, numberedPrefix, sortLocals

-}

import Array exposing (Array)
import Compiler.Core.Id as Id
import Compiler.Core.Name exposing (Name)
import Compiler.Core.StableHash as StableHash
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono exposing (Global, MonoType, SpecId, SpecializationRegistry)
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Mono.Traverse as Traverse
import Dict exposing (Dict)
import Hash exposing (Hashed)
import Set
import System.Crash exposing (crash)



-- ====== SPECIALIZATIONS ======


{-| Returns the symbol of a specialization of `global` with the suffix
`suffix`: `<Mod>_<name>_$_<suffix>` for a global, `accessor_<field>_$_<suffix>`
for a record accessor.
-}
specSymbol : Global -> Int -> String
specSymbol global suffix =
    case global of
        Mono.Global home name ->
            canonicalToMLIRName home ++ "_" ++ sanitizeName name ++ "_$_" ++ String.fromInt suffix

        Mono.Accessor fieldName ->
            "accessor_" ++ sanitizeName fieldName ++ "_$_" ++ String.fromInt suffix


{-| Returns the legacy symbol of the specialization `specId`: `specSymbol` with
the SpecId as the suffix. An id missing from the registry crashes
(`Registry.globalOf`).
-}
legacySpecSymbol : SpecializationRegistry -> SpecId -> String
legacySpecSymbol registry specId =
    specSymbol (Registry.globalOf specId registry) specId


{-| Returns the symbol of the specialization `specId`: `registry.symbols` at
`specId` when it is set (not `""`), and `legacySpecSymbol` otherwise.
-}
symbolOf : SpecializationRegistry -> SpecId -> String
symbolOf registry specId =
    case Array.get specId registry.symbols of
        Just sym ->
            if String.isEmpty sym then
                legacySpecSymbol registry specId

            else
                sym

        Nothing ->
            legacySpecSymbol registry specId


{-| Returns the symbol (`symbolOf`) of every specialization of the registry, by SpecId, and `Nothing` for a
SpecId that has none because its entry was cleared.
-}
symbolsOf : SpecializationRegistry -> Array (Maybe String)
symbolsOf registry =
    Array.initialize (max (Array.length registry.symbols) (Registry.size registry))
        (\specId ->
            case ( Array.get specId registry.symbols, Registry.has specId registry ) of
                ( Just "", False ) ->
                    Nothing

                ( Nothing, False ) ->
                    Nothing

                _ ->
                    Just (symbolOf registry specId)
        )


{-| Inserts `_caf` before the last `_$_` of a specialization symbol, so
`M_x_$_123` becomes `M_x_caf_$_123`. A symbol with no `_$_` gets `_caf` at its
end.
-}
insertCafTag : String -> String
insertCafTag sym =
    case List.reverse (String.indexes "_$_" sym) of
        i :: _ ->
            String.left i sym ++ "_caf" ++ String.dropLeft i sym

        [] ->
            sym ++ "_caf"



-- ====== STABLE SPEC SYMBOLS ======


{-| How specs' keys are named, threading a state `c` (memos, a census).
`keyToken` gives the token of a spec's type, which stands for the type in the
spec's symbol: two types of one global should have the same token only when they are
the same type to `typeToken`.
`fullMember` gives another rendering of a member's key, used only to order
specs whose symbols clash.

The types cannot say what a name needs to be stable: two members should have the
same token only when they are the same member, and a token should not depend on a
whole-run counter.

-}
type alias SpecNaming c =
    { keyToken : Global -> MonoType -> c -> ( String, c )
    , fullMember : Int -> String
    }


{-| What `typeToken` needs: the token of a lambda-set member (`member`), and a
memo of the tokens of subtypes (`getType`, `putType`), all in the state `c`.
-}
type alias TypeHasher c =
    { member : Int -> c -> ( String, c )
    , getType : Hashed MonoType -> c -> Maybe String
    , putType : Hashed MonoType -> String -> c -> c
    }


{-| Returns the token of a type: its spec key hashed one node at a time. A leaf
is its own fragment (`I`, `S`, `V`, ...); any other type is `H` and the
`StableHash` of its node's fragments, where each child is written by its own
token (`childToken`, which uses the memo) and each lambda-set member by its
`member` token, the set's tokens sorted. A subtype found in the memo is not
hashed again.

Two types with equal spec keys get the same token. Two with different spec keys
can share one through a hash collision or equal member tokens, and an `LPartial`
counts as the `LSet` of the same members.

-}
typeToken : TypeHasher c -> MonoType -> c -> ( String, c )
typeToken h mt c =
    case leafToken mt of
        Just tok ->
            ( tok, c )

        Nothing ->
            let
                ( frags, c1 ) =
                    nodeFrags h mt c
            in
            ( "H" ++ String.fromInt (StableHash.finish (List.foldl StableHash.string StableHash.init frags)), c1 )


{-| Returns the token of a child type, from the memo when it is there.
-}
childToken : TypeHasher c -> Hashed MonoType -> c -> ( String, c )
childToken h ht c =
    case leafToken (Hash.value ht) of
        Just tok ->
            ( tok, c )

        Nothing ->
            case h.getType ht c of
                Just tok ->
                    ( tok, c )

                Nothing ->
                    case typeToken h (Hash.value ht) c of
                        ( tok, c1 ) ->
                            ( tok, h.putType ht tok c1 )


{-| Returns the token of a type without parts, or `Nothing` for a list, tuple,
record, custom type or function. An open number variable has the token of `Int`,
and all other variables share one.
-}
leafToken : MonoType -> Maybe String
leafToken mt =
    case mt of
        Mono.MInt ->
            Just "I"

        Mono.MFloat ->
            Just "F"

        Mono.MBool ->
            Just "B"

        Mono.MChar ->
            Just "C"

        Mono.MString ->
            Just "S"

        Mono.MUnit ->
            Just "U"

        Mono.MVar _ constraint ->
            case constraint of
                Mono.CEcoValue ->
                    Just "V"

                Mono.CNumber ->
                    Just "I"

        _ ->
            Nothing


{-| Returns the fragments of a composite type's node, its children written by
their tokens.
-}
nodeFrags : TypeHasher c -> MonoType -> c -> ( List String, c )
nodeFrags h mt c =
    let
        children head kids c0 =
            List.foldl
                (\kid ( acc, cc ) ->
                    case childToken h kid cc of
                        ( tok, cc1 ) ->
                            ( tok :: acc, cc1 )
                )
                ( [ head ], c0 )
                kids
                |> (\( acc, cc ) -> ( List.reverse (")" :: acc), cc ))
    in
    case mt of
        Mono.MList inner ->
            children "L(" [ inner ] c

        Mono.MTuple shape ->
            let
                elems =
                    Mono.tupleToList shape
            in
            children ("T" ++ String.fromInt (List.length elems) ++ "(") elems c

        Mono.MRecord fields ->
            Dict.foldl
                (\name kid ( acc, cc ) ->
                    case childToken h kid cc of
                        ( tok, cc1 ) ->
                            ( tok :: ("." ++ name) :: acc, cc1 )
                )
                ( [ "R(" ], c )
                fields
                |> (\( acc, cc ) -> ( List.reverse (")" :: acc), cc ))

        Mono.MCustom (ModuleName.Canonical ( author, project ) moduleName) name args ->
            children ("X" ++ author ++ "/" ++ project ++ "/" ++ moduleName ++ "." ++ name ++ "(") args c

        Mono.MFunction anno args ret ->
            let
                ( annoFrags, c1 ) =
                    case anno of
                        Mono.LTop _ ->
                            ( [ "A" ], c )

                        Mono.LVar n ->
                            ( [ "Av" ++ String.fromInt n ], c )

                        Mono.LSet ms ->
                            memberTokens h ms c

                        Mono.LPartial ms ->
                            memberTokens h ms c

                ( argFrags, c2 ) =
                    children "(" args c1

                ( retTok, c3 ) =
                    childToken h ret c2
            in
            ( annoFrags ++ argFrags ++ [ "->", retTok ], c3 )

        _ ->
            ( [], c )


{-| Returns the fragments of a lambda set: `A[`, the members' tokens sorted as
strings, and `]`.
-}
memberTokens : TypeHasher c -> List Int -> c -> ( List String, c )
memberTokens h ms c =
    let
        ( tokens, c1 ) =
            List.foldl
                (\m ( ts, cc ) ->
                    case h.member m cc of
                        ( t, cc1 ) ->
                            ( t :: ts, cc1 )
                )
                ( [], c )
                ms
    in
    ( "A[" :: List.sort tokens ++ [ "]" ], c1 )


{-| Walks a global as fragments: `G`, author, project, module and name for a
global, `A` and the field for an accessor.
-}
walkGlobal : (String -> a -> a) -> Global -> a -> a
walkGlobal emit global acc =
    case global of
        Mono.Global (ModuleName.Canonical ( author, project ) moduleName) name ->
            acc |> emit "G" |> emit author |> emit project |> emit moduleName |> emit name

        Mono.Accessor field ->
            acc |> emit "A" |> emit field


{-| Walks a type as the fragments of its spec key, the stable counterpart of
`Mono.toComparableMonoType`: children in order, every `MVar _ CNumber`
as `MInt`, every `MVar _ CEcoValue` alike, every `LTop` alike, `LVar n` with its
number (numbered per type, so local), and `LSet`/`LPartial` alike as their
members' tokens (`member`), sorted as strings and not in the order of the member
ids. A record field name is a fragment of its own, so record types are told apart.

`emit` is applied to each fragment in order. It should keep neighbouring
fragments apart, as `StableHash.string` does by ending each with a separator.

-}
walkType : (String -> a -> a) -> (Int -> a -> ( String, a )) -> MonoType -> a -> a
walkType emit member mt acc =
    case mt of
        Mono.MInt ->
            emit "I" acc

        Mono.MFloat ->
            emit "F" acc

        Mono.MBool ->
            emit "B" acc

        Mono.MChar ->
            emit "C" acc

        Mono.MString ->
            emit "S" acc

        Mono.MUnit ->
            emit "U" acc

        Mono.MVar _ constraint ->
            case constraint of
                Mono.CEcoValue ->
                    emit "V" acc

                Mono.CNumber ->
                    emit "I" acc

        Mono.MList inner ->
            acc |> emit "L(" |> walkType emit member (Hash.value inner) |> emit ")"

        Mono.MTuple shape ->
            let
                elems =
                    Mono.tupleToList shape
            in
            List.foldl (\t a -> walkType emit member (Hash.value t) a)
                (emit ("T" ++ String.fromInt (List.length elems) ++ "(") acc)
                elems
                |> emit ")"

        Mono.MRecord fields ->
            Dict.foldl (\name t a -> a |> emit ("." ++ name) |> walkType emit member (Hash.value t))
                (emit "R(" acc)
                fields
                |> emit ")"

        Mono.MCustom (ModuleName.Canonical ( author, project ) moduleName) name args ->
            List.foldl (\t a -> walkType emit member (Hash.value t) a)
                (acc |> emit "X" |> emit author |> emit project |> emit moduleName |> emit name |> emit "(")
                args
                |> emit ")"

        Mono.MFunction anno args ret ->
            let
                acc1 =
                    case anno of
                        Mono.LTop _ ->
                            emit "A" acc

                        Mono.LVar n ->
                            emit ("Av" ++ String.fromInt n) acc

                        Mono.LSet ms ->
                            walkMembers emit member ms (emit "A[" acc)

                        Mono.LPartial ms ->
                            walkMembers emit member ms (emit "A[" acc)
            in
            List.foldl (\t a -> walkType emit member (Hash.value t) a) (emit "(" acc1) args
                |> emit "->"
                |> walkType emit member (Hash.value ret)
                |> emit ")"


{-| Walks the members of a set as their tokens sorted as strings, then `]`.
-}
walkMembers : (String -> a -> a) -> (Int -> a -> ( String, a )) -> List Int -> a -> a
walkMembers emit member ms acc =
    let
        ( tokens, acc1 ) =
            List.foldl
                (\m ( ts, a ) ->
                    case member m a of
                        ( t, a1 ) ->
                            ( t :: ts, a1 )
                )
                ( [], acc )
                ms
    in
    emit "]" (List.foldl emit acc1 (List.sort tokens))


{-| Returns the hash of a spec key: its global's fragments, then the token that
`keyToken` gives its type, and the state after it.
-}
hashSpecKey : (Global -> MonoType -> c -> ( String, c )) -> Global -> MonoType -> c -> ( Int, c )
hashSpecKey keyToken global mt c =
    case keyToken global mt c of
        ( tok, c1 ) ->
            ( StableHash.finish
                (StableHash.init
                    |> walkGlobal StableHash.string global
                    |> StableHash.string "|"
                    |> StableHash.string tok
                )
            , c1
            )


{-| Returns the full rendering of a spec key, its fragments joined by U+0001,
with members written by `fullMember`. Specs whose symbols clash are ordered by it
first, so that their SpecIds matter only where two renderings are equal.
-}
renderSpecKey : (Int -> String) -> Global -> MonoType -> String
renderSpecKey fullMember global mt =
    let
        member m a =
            ( fullMember m, a )
    in
    []
        |> walkGlobal (::) global
        |> (::) "|"
        |> walkType (::) member mt
        |> List.reverse
        |> String.join "\u{0001}"


{-| Returns the registry with a stable symbol (`specSymbol` with the hash of
its key) for every spec that `isLive` accepts and that has an entry in `keys`,
the specs' globals and types indexed by SpecId, and `""` for the others. Also
returns the member state and the number of clash groups: symbols shared by more
than one spec. Within a clash group the specs are ordered by `renderSpecKey`, and
by SpecId where that is equal, and the `j`-th one after the first gets `_<j>`
appended.
-}
assignSpecSymbols : SpecNaming c -> c -> Array (Maybe ( Global, MonoType )) -> (Int -> Bool) -> SpecializationRegistry -> ( SpecializationRegistry, c, Int )
assignSpecSymbols naming c0 keys isLive registry =
    let
        ( hashes, _, c1 ) =
            Array.foldl
                (\entry ( acc, i, c ) ->
                    case entry of
                        Just ( global, mt ) ->
                            if isLive i then
                                case hashSpecKey naming.keyToken global mt c of
                                    ( h, c2 ) ->
                                        ( ( i, h ) :: acc, i + 1, c2 )

                            else
                                ( acc, i + 1, c )

                        Nothing ->
                            ( acc, i + 1, c )
                )
                ( [], 0, c0 )
                keys

        ( registry1, clashes ) =
            setSpecSymbols naming.fullMember (\i -> Array.get i keys |> Maybe.andThen identity |> Maybe.map Tuple.first) keys hashes registry
    in
    ( registry1, c1, clashes )


{-| Returns the registry with the symbols of the specs in `hashes`, which has the
`hashSpecKey` of each, and how many symbols more than one of them would get. `globalAt` gives the
global of each spec, and `keys` has the global and the type of each that shares its hash with another one. The other arguments are those of `assignSpecSymbols`.
-}
setSpecSymbols : (Int -> String) -> (Int -> Maybe Global) -> Array (Maybe ( Global, MonoType )) -> List ( Int, Int ) -> SpecializationRegistry -> ( SpecializationRegistry, Int )
setSpecSymbols fullMember globalAt keys hashes registry =
    let
        hashed : List ( ( Int, Int ), String )
        hashed =
            List.filterMap
                (\( i, h ) ->
                    globalAt i
                        |> Maybe.map (\global -> ( ( i, h ), specSymbol global h ))
                )
                hashes

        -- A symbol ends with the hash, so only specs with one hash can have one symbol.
        shared : Dict Int Int
        shared =
            List.foldl (\( _, h ) d -> Dict.update h (\n -> Just (1 + Maybe.withDefault 0 n)) d) Dict.empty hashes
                |> Dict.filter (\_ n -> n > 1)

        bySymbol : Dict String (List Int)
        bySymbol =
            if Dict.isEmpty shared then
                Dict.empty

            else
                List.foldl
                    (\( ( i, h ), sym ) d ->
                        if Dict.member h shared then
                            Dict.update sym (\v -> Just (i :: Maybe.withDefault [] v)) d

                        else
                            d
                    )
                    Dict.empty
                    hashed

        clashes : List ( String, List Int )
        clashes =
            Dict.foldr
                (\sym ids acc ->
                    case ids of
                        _ :: _ :: _ ->
                            ( sym, ids ) :: acc

                        _ ->
                            acc
                )
                []
                bySymbol

        renamed : Dict Int String
        renamed =
            List.foldl
                (\( sym, ids ) acc ->
                    ids
                        |> List.map
                            (\i ->
                                case Array.get i keys |> Maybe.andThen identity of
                                    Just ( g, t ) ->
                                        ( renderSpecKey fullMember g t, i )

                                    Nothing ->
                                        ( "", i )
                            )
                        |> List.sort
                        |> List.indexedMap
                            (\j ( _, i ) ->
                                ( i
                                , if j == 0 then
                                    sym

                                  else
                                    sym ++ "_" ++ String.fromInt j
                                )
                            )
                        |> List.foldl (\( i, s ) d -> Dict.insert i s d) acc
                )
                Dict.empty
                clashes

        symbols =
            List.foldl
                (\( ( i, _ ), sym ) arr ->
                    Array.set i (Maybe.withDefault sym (Dict.get i renamed)) arr
                )
                (Array.repeat (max registry.nextId (Array.length keys)) "")
                hashed
    in
    ( { registry | symbols = symbols }, List.length clashes )


{-| Returns `symbols` with `sym` at index `i`, padded with `""` first when it
is too short. An empty `sym` past the end leaves `symbols` unchanged, so a
registry without stable symbols stays empty.
-}
setSymbol : Int -> String -> Array String -> Array String
setSymbol i sym symbols =
    let
        len =
            Array.length symbols
    in
    if i < len then
        Array.set i sym symbols

    else if String.isEmpty sym then
        symbols

    else
        Array.push sym (Array.append symbols (Array.repeat (i - len) ""))


{-| Returns `f` of the stable symbol of `owner`, or `""` when `owner` has none.
It names a spec derived from another, which so falls back to the legacy name
when its owner does.
-}
derivedSymbol : SpecializationRegistry -> SpecId -> (String -> String) -> String
derivedSymbol registry owner f =
    case Array.get owner registry.symbols of
        Just sym ->
            if String.isEmpty sym then
                ""

            else
                f sym

        Nothing ->
            ""


{-| Returns `symbols` with, for each `( owner, cafId )`, the CAF `cafId` that
global optimization split off the define `owner` named `insertCafTag` of the
owner's symbol (`derivedSymbol`).
-}
cafSymbols : SpecializationRegistry -> List ( SpecId, SpecId ) -> Array String -> Array String
cafSymbols registry pairs symbols =
    List.foldl (\( owner, cafId ) acc -> setSymbol cafId (derivedSymbol registry owner insertCafTag) acc) symbols pairs


{-| Returns `registry` when the symbols (`symbolOf`) of the specs that have a
node in `nodes` are all different, and crashes with
`stable spec symbol clash: <symbol>` otherwise.
-}
checkUnique : Array (Maybe a) -> SpecializationRegistry -> SpecializationRegistry
checkUnique nodes registry =
    let
        clash =
            Array.foldl
                (\maybeNode ( i, seen, found ) ->
                    case ( maybeNode, found ) of
                        ( Just _, Nothing ) ->
                            let
                                sym =
                                    symbolOf registry i
                            in
                            if Set.member sym seen then
                                ( i + 1, seen, Just sym )

                            else
                                ( i + 1, Set.insert sym seen, Nothing )

                        _ ->
                            ( i + 1, seen, found )
                )
                ( 0, Set.empty, Nothing )
                nodes
    in
    case clash of
        ( _, _, Just sym ) ->
            crash ("stable spec symbol clash: " ++ sym)

        _ ->
            registry


{-| Returns how many specs with a node in `nodes` have no stable symbol, so
that `symbolOf` falls back to the legacy name for them.
-}
legacySymbolCount : Array (Maybe a) -> SpecializationRegistry -> Int
legacySymbolCount nodes registry =
    Array.foldl
        (\maybeNode ( i, n ) ->
            case maybeNode of
                Just _ ->
                    case Array.get i registry.symbols of
                        Just sym ->
                            if String.isEmpty sym then
                                ( i + 1, n + 1 )

                            else
                                ( i + 1, n )

                        Nothing ->
                            ( i + 1, n + 1 )

                Nothing ->
                    ( i + 1, n )
        )
        ( 0, 0 )
        nodes
        |> Tuple.second



-- ====== LAMBDAS ======


{-| Returns the symbol of the `j`-th copy, counted from 0, of the source lambda whose
place has the hash `placeHash`, in the function whose symbol is `owner`:
`<owner>_lambda_<placeHash>`, with `_<j>` appended unless `j` is 0.
-}
lambdaSymbol : String -> Int -> Int -> String
lambdaSymbol owner placeHash j =
    owner
        ++ "_lambda_"
        ++ String.fromInt placeHash
        ++ (if j == 0 then
                ""

            else
                "_" ++ String.fromInt j
           )


{-| Returns the symbol of the `k`-th closure, counted from 0, that the compiler made in
the function whose symbol is `owner`: `<owner>_lambda_w<k>`.
-}
madeLambdaSymbol : String -> Int -> String
madeLambdaSymbol owner k =
    owner ++ "_lambda_w" ++ String.fromInt k


{-| Returns the legacy symbol of a closure: its home module's MLIR name, then
`_lambda_` and its LambdaId uid, a whole-run counter.
-}
legacyLambdaSymbol : Mono.LambdaId -> String
legacyLambdaSymbol (Mono.AnonymousLambda home uid) =
    canonicalToMLIRName home ++ "_lambda_" ++ String.fromInt uid


{-| The stable lambda symbols of a program, as `lambdaSymbols` finds them.

`symbols` gives a closure's symbol by its LambdaId uid, and `owners` the symbol of
the owner by the symbol of the closure.

A uid is meant to occur in one place. `dupOwners` counts the times one is met
again, and `crossOwners` those of them where the owner is not the one the uid had
been named after. A closure counted in `crossOwners` has a name that depends on
the body of another owner.

-}
type alias LambdaNaming =
    { symbols : Dict Int String
    , dupOwners : Int
    , crossOwners : Int
    , owners : Dict String String
    }


{-| Returns the LambdaId uids of the closures of a node, each with the number of the
source lambda it was made from, if it was made from one. They are in
`Traverse.foldExprAccFirst` order: children before the node, so a node's own
top-level closure comes last.
-}
closureUids : Mono.MonoNode -> List ( Int, Maybe Int )
closureUids node =
    case nodeExpr node of
        Just expr ->
            Traverse.foldExprAccFirst
                (\acc e ->
                    case e of
                        Mono.MonoClosure info _ _ ->
                            let
                                (Mono.AnonymousLambda _ uid) =
                                    info.lambdaId
                            in
                            ( uid, Maybe.map Id.toComparable info.srcLambda ) :: acc

                        _ ->
                            acc
                )
                []
                expr
                |> List.reverse

        Nothing ->
            []


{-| Names the closures of the graph `nodes` (`lambdaSymbolsOf`).
-}
lambdaSymbols : SpecializationRegistry -> Array (Maybe Mono.MonoNode) -> LambdaNaming
lambdaSymbols registry nodes =
    lambdaSymbolsOf registry (Array.map (Maybe.map closureUids) nodes)


{-| Names the closures of a program, given those of each specialization
(`closureUids`) by SpecId. The owner of a closure is the
specialization whose node holds it: a CAF that global optimization split off a
define, or a hoisted CAF, owns the closures moved into it, and an inlined copy of
a closure is owned by the specialization it was copied into. The first part of a
symbol is `ownerSym`, the owner's `registry.symbols` entry.

A closure made from a source lambda with a place in `registry.lambdaPlaces` is
`lambdaSymbol ownerSym placeHash j`. A `j` other than 0 is rare: it takes inlining or
unrolling to put a lambda in one body twice. Any other closure is
`madeLambdaSymbol ownerSym k`.

So a closure of the source keeps its symbol when others are added or removed around
it. The symbol of a closure whose uid occurs once depends on its owner's symbol, its
place and its owner's body, and not on the uid, a SpecId or the order the nodes are
visited in. A uid found again keeps the smaller symbol, and is counted in `dupOwners`,
and in `crossOwners` too when the two owners differ. The closures of an owner
without a stable symbol get no entry.

The top-level closure of a define is named too, although it is emitted under
the specialization's own symbol.

-}
lambdaSymbolsOf : SpecializationRegistry -> Array (Maybe (List ( Int, Maybe Int ))) -> LambdaNaming
lambdaSymbolsOf registry closures =
    let
        -- `counts` has the closures of `owner` named so far by the hash of their place, and
        -- those without one under -1, which no hash is.
        name : String -> ( Int, Maybe Int ) -> ( Dict Int Int, LambdaNaming ) -> ( Dict Int Int, LambdaNaming )
        name owner ( uid, srcLambda ) ( counts, naming ) =
            let
                slot : Int
                slot =
                    case Maybe.andThen (\lam -> Dict.get lam registry.lambdaPlaces) srcLambda of
                        Just place ->
                            StableHash.finish (StableHash.string place StableHash.init)

                        Nothing ->
                            -1

                k : Int
                k =
                    Maybe.withDefault 0 (Dict.get slot counts)

                counts1 : Dict Int Int
                counts1 =
                    Dict.insert slot (k + 1) counts

                sym : String
                sym =
                    if slot == -1 then
                        madeLambdaSymbol owner k

                    else
                        lambdaSymbol owner slot k
            in
            case Dict.get uid naming.symbols of
                Nothing ->
                    ( counts1
                    , { naming
                        | symbols = Dict.insert uid sym naming.symbols
                        , owners = Dict.insert sym owner naming.owners
                      }
                    )

                Just other ->
                    let
                        kept =
                            min sym other

                        otherOwner =
                            Dict.get other naming.owners
                    in
                    ( counts1
                    , { symbols = Dict.insert uid kept naming.symbols
                      , dupOwners = naming.dupOwners + 1
                      , crossOwners =
                            if otherOwner == Just owner then
                                naming.crossOwners

                            else
                                naming.crossOwners + 1
                      , owners =
                            Dict.insert kept
                                (if kept == sym then
                                    owner

                                 else
                                    Maybe.withDefault owner otherOwner
                                )
                                naming.owners
                      }
                    )

        nameAll : Int -> List ( Int, Maybe Int ) -> LambdaNaming -> LambdaNaming
        nameAll specId uids naming =
            case Array.get specId registry.symbols of
                Just owner ->
                    if String.isEmpty owner then
                        naming

                    else
                        Tuple.second (List.foldl (name owner) ( Dict.empty, naming ) uids)

                Nothing ->
                    naming
    in
    Array.foldl
        (\maybeUids ( i, naming ) ->
            ( i + 1, nameAll i (Maybe.withDefault [] maybeUids) naming )
        )
        ( 0, { symbols = Dict.empty, dupOwners = 0, crossOwners = 0, owners = Dict.empty } )
        closures
        |> Tuple.second


{-| Returns the expression of a node that holds one: a define's, a tail
function's body, or a port's. Any other node gives `Nothing`.
-}
nodeExpr : Mono.MonoNode -> Maybe Mono.MonoExpr
nodeExpr node =
    case node of
        Mono.MonoDefine expr _ ->
            Just expr

        Mono.MonoTailFunc _ expr _ ->
            Just expr

        Mono.MonoPortIncoming expr _ ->
            Just expr

        Mono.MonoPortOutgoing expr _ ->
            Just expr

        _ ->
            Nothing


{-| Returns how many distinct closures have no stable symbol in `symbols`: the
LambdaId uids that `nodes` define (a `MonoClosure`) or refer to by a
stamp emitted as a symbol (a `fastEvaluator` or a `CallbackLambda` without a
specialization, which code generation names by the uid) and that `symbols`
has no entry for. A stamp with a specialization is emitted under the
specialization's symbol and is not counted.
-}
lambdaCensus : Dict Int String -> Array (Maybe Mono.MonoNode) -> Int
lambdaCensus symbols nodes =
    let
        note : Mono.LambdaId -> Set.Set Int -> Set.Set Int
        note (Mono.AnonymousLambda _ uid) missing =
            if Dict.member uid symbols then
                missing

            else
                Set.insert uid missing

        noteCall : Mono.CallInfo -> Set.Set Int -> Set.Set Int
        noteCall callInfo missing =
            let
                withFast =
                    case ( callInfo.fastEvaluator, callInfo.fastEvaluatorSpec ) of
                        ( Just lambdaId, Nothing ) ->
                            note lambdaId missing

                        _ ->
                            missing
            in
            case callInfo.callbackStamp of
                Just (Mono.CallbackLambda lambdaId Nothing _) ->
                    note lambdaId withFast

                _ ->
                    withFast

        step : Set.Set Int -> Mono.MonoExpr -> Set.Set Int
        step missing expr =
            case expr of
                Mono.MonoClosure info _ _ ->
                    note info.lambdaId missing

                Mono.MonoCall _ _ _ _ callInfo ->
                    noteCall callInfo missing

                _ ->
                    missing
    in
    Array.foldl
        (\maybeNode missing ->
            case Maybe.andThen nodeExpr maybeNode of
                Just expr ->
                    Traverse.foldExprAccFirst step missing expr

                Nothing ->
                    missing
        )
        Set.empty
        nodes
        |> Set.size



-- ====== TYPE KEYS ======


{-| Returns the stable type key of a type: `StableHash.typeKeyBase` (2^32)
plus the `StableHash` of its layout key (`Mono.layoutKeyOf`: every arrow
annotation alike, every `MVar _ CNumber` as `MInt`, every `MVar _ CEcoValue`
alike) walked as `walkType` writes it.

Two types with one layout key get the same key. Two with different layout keys
get different ones but for a hash collision. Nothing here looks for a collision.
Where this key is the type's id, `Compiler.GenerateMlir.Context` crashes the
compile on one: to try another key would make a type's key depend on which type
was registered first.

A key is in [2^32, 2^52 + 2^32), so it is above any type id counted up from 0 that
fits in 32 bits, and it is exact on every host.

-}
typeKey : MonoType -> Int
typeKey mt =
    let
        -- A layout key has no lambda-set members, so this is never called.
        noMember _ a =
            ( "?", a )
    in
    StableHash.typeKeyBase
        + StableHash.finish (walkType StableHash.string noMember (Hash.value (Mono.layoutKeyOf mt)) StableHash.init)


{-| Returns the key of a type's descriptor: two hashes of its layout key walked as
`typeKey` walks it, `( A, B )`, each in [0, 2^52). `A` is the first lane of
`Compiler.Core.StableHash`, so it is `typeKey` less 2^32, and `B` is the second
lane, `StableHash.Lane2`. Two layout keys share a pair only when they collide in
both lanes, and `Compiler.GenerateMlir.Context` crashes the compile when it meets
two that do.
-}
typeKeyPair : MonoType -> ( Int, Int )
typeKeyPair mt =
    let
        noMember _ a =
            ( "?", a )

        emit s ( la, lb ) =
            ( StableHash.string s la, StableHash.string2 s lb )

        ( laneA, laneB ) =
            walkType emit noMember (Hash.value (Mono.layoutKeyOf mt)) ( StableHash.init, StableHash.init2 )
    in
    ( StableHash.finish laneA, StableHash.finish2 laneB )


{-| Returns the symbol of the descriptor of key `( a, b )`: `__eco_type_<a>_<b>`,
each lane as 13 lowercase hexadecimal digits, zero-padded. The verifier of the
`eco.type_desc` op computes the same name from the key and requires it.
-}
typeDescSymbol : ( Int, Int ) -> String
typeDescSymbol ( a, b ) =
    "__eco_type_" ++ hex13 a ++ "_" ++ hex13 b


{-| Returns the 13 lowercase hexadecimal digits of `n`, which must be in
[0, 2^52). It divides a multiple of 16 by 16 as a `Float`, which is exact below
2^53, rather than with `//`, whose result is cut to 32 bits under JavaScript.
-}
hex13 : Int -> String
hex13 n =
    let
        go k v acc =
            if k == 0 then
                acc

            else
                let
                    d =
                        modBy 16 v
                in
                go (k - 1) (round (toFloat (v - d) / 16)) (String.cons (hexDigit d) acc)
    in
    go 13 n ""


{-| Returns the lowercase hexadecimal digit for `d`, which must be from 0 to 15.
-}
hexDigit : Int -> Char
hexDigit d =
    if d < 10 then
        Char.fromCode (48 + d)

    else
        Char.fromCode (87 + d)



-- ====== LOCAL FUNCTIONS ======


{-| Returns the stable symbol of a local tail-recursive function named `name`,
the `ordinal`-th local function, counted from 0, minted in the function whose
symbol is `enclosing`: `_tail_<displayName name>$<ordinal>$<enclosing>`.
-}
tailSymbol : Name -> Int -> String -> String
tailSymbol name ordinal enclosing =
    "_tail_" ++ displayName name ++ "$" ++ String.fromInt ordinal ++ "$" ++ enclosing


{-| Returns the stable symbol of a `VirtualDom.lazy` thunk over `arity`
arguments, the `ordinal`-th local function, counted from 0, minted in the
function whose symbol is `enclosing`: `_lazy<arity>$<ordinal>$<enclosing>`.
-}
lazySymbol : Int -> Int -> String -> String
lazySymbol arity ordinal enclosing =
    "_lazy" ++ String.fromInt arity ++ "$" ++ String.fromInt ordinal ++ "$" ++ enclosing


{-| Returns the legacy symbol of a local tail-recursive function, numbered by
the op counter: `_tail_<name>_<opId>`.
-}
legacyTailSymbol : Name -> Int -> String
legacyTailSymbol name opId =
    "_tail_" ++ name ++ "_" ++ String.fromInt opId


{-| Returns the legacy symbol of a `VirtualDom.lazy` thunk, numbered by the op
counter: `_lazy<arity>_<enclosing>_<opId>`.
-}
legacyLazySymbol : Int -> String -> Int -> String
legacyLazySymbol arity enclosing opId =
    "_lazy" ++ String.fromInt arity ++ "_" ++ enclosing ++ "_" ++ String.fromInt opId



-- ====== NAME PARTS ======


{-| Returns `name` as it appears inside a stable symbol: without its trailing
digits and then without one trailing `_`, then passed through `sanitizeName`.
So `mono_inline$57` becomes `mono_inline` and `go$pi3` becomes `go_pi`: the
digits of an inliner's run-wide counter are not needed, since the ordinal of the
symbol keeps it unique. The result contains no `$`.
-}
displayName : Name -> String
displayName name =
    let
        noDigits : String
        noDigits =
            dropTrailingDigits name

        noUnderscore : String
        noUnderscore =
            if String.endsWith "_" noDigits || noDigits == inlinePrefix || noDigits == csePrefix then
                String.dropRight 1 noDigits

            else if String.endsWith copySuffix noDigits then
                String.dropRight (String.length copySuffix) noDigits ++ "_pi"

            else
                noDigits
    in
    sanitizeName noUnderscore


{-| What the fresh names of `Compiler.MonoOpt.InlineSimplify` start with, before a number. Like every name the compiler makes for a
local, they cannot be written in Elm: those have a `$` in them or start with a `_`. So none is ever the name of a
variable of the program.
-}
inlinePrefix : String
inlinePrefix =
    "mono_inline$"


{-| Returns whether `Compiler.MonoOpt.InlineSimplify` made the name.
-}
isInlineName : Name -> Bool
isInlineName =
    String.startsWith inlinePrefix


{-| What the names of `Compiler.MonoOpt.Cse` start with, before a number.
-}
csePrefix : String
csePrefix =
    "mono_cse$"


{-| What `Compiler.PreMono.InlineSimplify` puts after a name in a copied body, before a number.
-}
copySuffix : String
copySuffix =
    "$pi"


{-| Returns the part before the number of a local name of the form `$ka<n>` or `mono_cse$<n>`, and `Nothing` for
any other name. The solver engine makes names of the first form for arguments of a kernel call, and common subexpression
elimination those of the second. The number comes from a counter, so an edit elsewhere can shift it.
-}
numberedPrefix : Name -> Maybe String
numberedPrefix name =
    let
        after : String -> Maybe String
        after prefix =
            String.toInt (String.dropLeft (String.length prefix) name) |> Maybe.map (\_ -> prefix)
    in
    if String.startsWith "$ka" name then
        after "$ka"

    else if String.startsWith csePrefix name then
        after csePrefix

    else
        Nothing


{-| Returns the names of a list, each once, in an order that does not change when the numbers of the names with a
`numberedPrefix` change. They are ordered as text, but names with one such prefix are ordered by where they first
stand in the list.
-}
sortLocals : List Name -> List Name
sortLocals names =
    let
        firstPlaces : Dict Name Int
        firstPlaces =
            List.foldl
                (\name places ->
                    if Dict.member name places then
                        places

                    else
                        Dict.insert name (Dict.size places) places
                )
                Dict.empty
                names
    in
    Dict.toList firstPlaces
        |> List.sortBy
            (\( name, place ) ->
                case numberedPrefix name of
                    Just prefix ->
                        ( prefix, place )

                    Nothing ->
                        ( name, -1 )
            )
        |> List.map Tuple.first


{-| Returns `s` without the digits it ends in.
-}
dropTrailingDigits : String -> String
dropTrailingDigits s =
    let
        digits : Int
        digits =
            String.foldr
                (\c ( n, done ) ->
                    if done then
                        ( n, True )

                    else if Char.isDigit c then
                        ( n + 1, False )

                    else
                        ( n, True )
                )
                ( 0, False )
                s
                |> Tuple.first
    in
    String.dropRight digits s


{-| Returns the module's raw name with every `.` replaced by `_`, so
`Html.Attributes` becomes `Html_Attributes`. The package is ignored.
-}
canonicalToMLIRName : ModuleName.Canonical -> String
canonicalToMLIRName (ModuleName.Canonical _ moduleName) =
    moduleName
        |> String.replace "." "_"


{-| Returns `name` with each of `+ - * / < > = & | ! ? : . $` spelled out as a
word between underscores, such as `_plus_` for `+` and `_dollar_` for `$`.

A name made only of letters, digits and `_` is returned unchanged. Any other
character is left as it is. The result contains none of the fourteen characters
above.

-}
sanitizeName : String -> String
sanitizeName name =
    if String.all (\c -> Char.isAlphaNum c || c == '_') name then
        name

    else
        name
            |> String.replace "+" "_plus_"
            |> String.replace "-" "_minus_"
            |> String.replace "*" "_star_"
            |> String.replace "/" "_slash_"
            |> String.replace "<" "_lt_"
            |> String.replace ">" "_gt_"
            |> String.replace "=" "_eq_"
            |> String.replace "&" "_amp_"
            |> String.replace "|" "_pipe_"
            |> String.replace "!" "_bang_"
            |> String.replace "?" "_question_"
            |> String.replace ":" "_colon_"
            |> String.replace "." "_dot_"
            |> String.replace "$" "_dollar_"
