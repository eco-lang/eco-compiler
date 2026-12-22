module Compiler.IR.Mono.StableNames exposing
    ( specSymbol, legacySpecSymbol, symbolOf, insertCafTag
    , assignSpecSymbols, SpecNaming, TypeHasher, typeToken, childToken, walkType, walkGlobal, hashSpecKey, renderSpecKey
    , setSymbol, derivedSymbol, cafSymbols, checkUnique, legacySymbolCount
    , lambdaSymbol, legacyLambdaSymbol, LambdaNaming, lambdaSymbols, lambdaCensus
    , tailSymbol, lazySymbol, legacyTailSymbol, legacyLazySymbol
    , typeKey, typeKeyPair, typeDescSymbol
    , displayName, canonicalToMLIRName, sanitizeName
    )

{-| The naming rules of the symbols the front end emits, in one place
(NAME\_001).

With `names.stable` on (the default), an emitted name depends only on the
entity's own key and its owner, never on a whole-run counter such as a SpecId, a
LambdaId uid or an op id, so that an edit to one function does not rename
unrelated ones. With it off, every name is the legacy one, byte for byte; each
legacy formatter is kept here as the fallback.

What is stable so far:

  - A specialization is `<Mod>_<name>_$_<H>` (`specSymbol`), where `H` is the
    `StableHash` of its key, its global and its stored type at the end of
    monomorphization, with every lambda-set member written by a token the
    engine derives from the member's own key (`assignSpecSymbols`). On a hash
    clash, every clashing spec but the first in key order gets `_<j>` appended.
    A CAF that global optimization splits off a define is the define's symbol
    with `_caf` before its `_$_` (`insertCafTag`), and a CAF hoisted out of
    specs is `<owner>_hoist_<k>` (`Compiler.MonoOpt.CafHoist`).
  - A local tail-recursive function is `_tail_<disp>$<k>$<enclosing>` and a
    `VirtualDom.lazy` thunk is `_lazy<n>$<k>$<enclosing>`, where `<enclosing>`
    is the symbol of the function whose body defines it, `<k>` counts the tail
    functions and thunks minted in that function, from 0, and `<disp>` is the
    `displayName` of the local's Elm name. `displayName` contains no `$`, so the
    first `$` ends it.
  - A closure is `<owner>_lambda_<k>` (`lambdaSymbols`), where `<owner>` is the
    symbol of the specialization whose final body holds it and `<k>` its
    ordinal in that body's `Traverse.foldExpr` order. Code generation names
    each closure from this table, built once from the final graph; a closure
    with no entry keeps the legacy `<home>_lambda_<uid>`.
  - A type id written in a function body is the type's key, `typeKey`:
    2^32 plus the hash of its layout key (CGEN\_099); the backend rewrites it
    to the type's index in the type table. With `names.typeDescs` on as well, a
    type is named instead by its descriptor symbol `__eco_type_<A>_<B>`
    (`typeDescSymbol` of `typeKeyPair`, CGEN\_109), and no number names it.

A specialization's symbol is `registry.symbols[specId]` when that is set
(`symbolOf`), and otherwise the legacy `<Mod>_<name>_$_<specId>`.

`canonicalToMLIRName` and `sanitizeName` live here because `Compiler.IR` must
not import `Compiler.GenerateMlir`; `Compiler.GenerateMlir.Names` exposes them
under their old names.

@docs specSymbol, legacySpecSymbol, symbolOf, insertCafTag
@docs assignSpecSymbols, SpecNaming, TypeHasher, typeToken, childToken, walkType, walkGlobal, hashSpecKey, renderSpecKey
@docs setSymbol, derivedSymbol, cafSymbols, checkUnique, legacySymbolCount
@docs lambdaSymbol, legacyLambdaSymbol, LambdaNaming, lambdaSymbols, lambdaCensus
@docs tailSymbol, lazySymbol, legacyTailSymbol, legacyLazySymbol
@docs typeKey, typeKeyPair, typeDescSymbol
@docs displayName, canonicalToMLIRName, sanitizeName

-}

import Array exposing (Array)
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
(`Registry.keyOf`).
-}
legacySpecSymbol : SpecializationRegistry -> SpecId -> String
legacySpecSymbol registry specId =
    specSymbol (Tuple.first (Registry.keyOf specId registry)) specId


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


{-| How specs' keys are named: `hasher` gives the tokens of types and of the
lambda-set members inside them, threading a state `c` (memos, a census);
`fullMember` gives the full rendering of a member's key, used only to order the
specs whose hashes clash. Member tokens must be equal exactly when the members
are the same member, and must not depend on any whole-run counter (NAME\_001).
-}
type alias SpecNaming c =
    { hasher : TypeHasher c
    , fullMember : Int -> String
    }


{-| What `typeToken` needs: the token of a lambda-set member (`member`), and a
memo of the tokens of hash-consed subtypes (`getType`, `putType`), all in the
state `c`.
-}
type alias TypeHasher c =
    { member : Int -> c -> ( String, c )
    , getType : Hashed MonoType -> c -> Maybe String
    , putType : Hashed MonoType -> String -> c -> c
    }


{-| Returns the token of a type: its spec key (as `walkType` writes it) hashed
one node at a time. A leaf is its own fragment (`I`, `S`, `V`, ...); any other
type is `H` and the `StableHash` of its node's fragments, where each child is
written by its own token (`childToken`, memoized by the hash-consed child) and
each lambda-set member by its `member` token, the set's tokens sorted. So each
distinct subtype is hashed once however many types share it, and two types get
the same token exactly when their spec keys are equal (up to hash collisions,
about 2^-52 per pair).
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


{-| Returns `A[`, the members' tokens sorted as strings, and `]`.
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
`Mono.toComparableFragments True`: children in order, every `MVar _ CNumber`
as `MInt`, every `MVar _ CEcoValue` alike, every ⊤ alike, `LVar n` with its
number (numbered per type, so local), and `LSet`/`LPartial` alike as their
members' tokens (`member`), sorted as strings, so that the order of member ids,
which is the order they were interned in, never shows. A record field name is
a fragment of its own, so record types are told apart.

`emit` is applied to each fragment in order; a hash separates fragments
(`StableHash.string`), so no fragment can run into the next.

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


{-| Returns the hash of a spec key: its global's fragments then its type's
token (`typeToken`), and the state after it.
-}
hashSpecKey : TypeHasher c -> Global -> MonoType -> c -> ( Int, c )
hashSpecKey h global mt c =
    case typeToken h mt c of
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
with members written by `fullMember`. Two different keys render differently
when `fullMember` is injective; it is used only to order clashing specs.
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
its key) for every spec `isLive` accepts, read from `keys`, the specs' globals
and stored types at the end of monomorphization, indexed by SpecId, and `""`
for the others. Also returns the member state and the number of clash groups:
symbols shared by more than one spec. Within a clash group the specs are
ordered by `renderSpecKey`, and the `j`-th one after the first gets `_<j>`
appended, so the result depends only on the clashing keys.
-}
assignSpecSymbols : SpecNaming c -> c -> Array (Maybe ( Global, MonoType )) -> (Int -> Bool) -> SpecializationRegistry -> ( SpecializationRegistry, c, Int )
assignSpecSymbols naming c0 keys isLive registry =
    let
        ( named, c1 ) =
            Array.foldl
                (\entry ( i, acc, c ) ->
                    case entry of
                        Just ( global, mt ) ->
                            if isLive i then
                                case hashSpecKey naming.hasher global mt c of
                                    ( h, c2 ) ->
                                        ( i + 1, ( i, specSymbol global h ) :: acc, c2 )

                            else
                                ( i + 1, acc, c )

                        Nothing ->
                            ( i + 1, acc, c )
                )
                ( 0, [], c0 )
                keys
                |> (\( _, acc, c ) -> ( acc, c ))

        bySymbol : Dict String (List Int)
        bySymbol =
            List.foldl (\( i, sym ) d -> Dict.update sym (\v -> Just (i :: Maybe.withDefault [] v)) d) Dict.empty named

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
                                        ( renderSpecKey naming.fullMember g t, i )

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
                (\( i, sym ) arr ->
                    Array.set i (Maybe.withDefault sym (Dict.get i renamed)) arr
                )
                (Array.repeat (max registry.nextId (Array.length keys)) "")
                named
    in
    ( { registry | symbols = symbols }, c1, List.length clashes )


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


{-| Returns `f` of the stable symbol of `owner`, or `""` when `owner` has none:
the symbol of a spec derived from another, which falls back to the legacy name
exactly when its owner does.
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
`stable spec symbol clash: <symbol>` otherwise. Code generation checks this
before it starts (NAME\_001); a clash needs a user global named like a derived
one (`x_caf`) whose hash collides as well.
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
that `symbolOf` falls back to the legacy name for them: the census
`legacySymbols`, 0 on a whole program with `names.stable` on.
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


{-| Returns the symbol of the `k`-th closure of the function whose symbol is
`owner`: `<owner>_lambda_<k>`.
-}
lambdaSymbol : String -> Int -> String
lambdaSymbol owner k =
    owner ++ "_lambda_" ++ String.fromInt k


{-| Returns the legacy symbol of a closure: its home module's MLIR name, then
`_lambda_` and its LambdaId uid, a whole-run counter. It is used with
`names.stable` off, and for a closure `lambdaSymbols` does not name.
-}
legacyLambdaSymbol : Mono.LambdaId -> String
legacyLambdaSymbol (Mono.AnonymousLambda home uid) =
    canonicalToMLIRName home ++ "_lambda_" ++ String.fromInt uid


{-| The stable lambda symbols of a program (`lambdaSymbols`): the symbol of
each closure by its LambdaId uid, and `dupOwners`, the closures found in more
than one place (expected 0: every pass that copies a closure gives the copy a
fresh uid). `crossOwners` counts the closures among those found under two
different owners, whose name would then come from another owner's body; code
generation refuses them (plans/incremental-front-end-04-mlir-fragment-cache.md
C1). `owners` maps each symbol to its owner's symbol, which decides the
closure's output unit (`Compiler.GenerateMlir.Units`).
-}
type alias LambdaNaming =
    { symbols : Dict Int String
    , dupOwners : Int
    , crossOwners : Int
    , owners : Dict String String
    }


{-| Names every closure of the final graph `nodes` (NAME\_001). The owner of a
closure is the specialization whose node holds it: a CAF that global
optimization split off a define, or a hoisted CAF, owns the closures moved
into it, and an inlined copy of a closure is owned by the specialization it was
copied into. The `k`-th closure of an owner, counted from 0 in
`Traverse.foldExprAccFirst` order (children before the node, so a node's own
top-level closure comes last), is `lambdaSymbol ownerSym k`, where `ownerSym`
is the owner's `registry.symbols` entry.

So a closure's symbol depends only on its owner's symbol and on its owner's
final body, never on a uid, a SpecId or the order the nodes are visited in.
An owner without a stable symbol names none of its closures; they keep the
legacy name. A uid found twice keeps the smaller symbol, and is counted in
`dupOwners`, and in `crossOwners` too when the two owners differ.

The top-level closure of a define is named too, although it is emitted under
the specialization's own symbol (LSS\_036); counting it keeps the ordinals
simple.

-}
lambdaSymbols : SpecializationRegistry -> Array (Maybe Mono.MonoNode) -> LambdaNaming
lambdaSymbols registry nodes =
    let
        nameIn : String -> ( Int, LambdaNaming ) -> Mono.MonoExpr -> ( Int, LambdaNaming )
        nameIn owner (( k, naming ) as acc) expr =
            case expr of
                Mono.MonoClosure info _ _ ->
                    let
                        (Mono.AnonymousLambda _ uid) =
                            info.lambdaId

                        sym =
                            lambdaSymbol owner k
                    in
                    case Dict.get uid naming.symbols of
                        Nothing ->
                            ( k + 1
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
                            ( k + 1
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

                _ ->
                    acc

        nameNode : Int -> Mono.MonoNode -> LambdaNaming -> LambdaNaming
        nameNode specId node naming =
            case ( Array.get specId registry.symbols, nodeExpr node ) of
                ( Just owner, Just expr ) ->
                    if String.isEmpty owner then
                        naming

                    else
                        Tuple.second (Traverse.foldExprAccFirst (nameIn owner) ( 0, naming ) expr)

                _ ->
                    naming
    in
    Array.foldl
        (\maybeNode ( i, naming ) ->
            case maybeNode of
                Just node ->
                    ( i + 1, nameNode i node naming )

                Nothing ->
                    ( i + 1, naming )
        )
        ( 0, { symbols = Dict.empty, dupOwners = 0, crossOwners = 0, owners = Dict.empty } )
        nodes
        |> Tuple.second


{-| The expression of a node that holds one: a define's, a tail function's
body, a port's.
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


{-| Returns how many distinct closures code generation will name by their
legacy symbol (the census `legacyLambdaSymbols`, expected 0 with `names.stable`
on): the LambdaId uids that `nodes` define (a `MonoClosure`) or refer to by a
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
alike) walked as `walkType` writes it. The walk is injective on layout keys
(a record field name is a fragment of its own, every composite is bracketed),
so two types get the same key exactly when they share a type-table entry, up
to hash collisions (about 2^-52 per pair), which `Context` probes past. A key
is in [2^32, 2^52 + 2^32): never a dense type id, never `0xFFFFFFFF`, and exact
on every host.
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


{-| Returns the key of a type's descriptor (CGEN\_109, `names.typeDescs`): two
hashes of its layout key walked as `typeKey` walks it, `( A, B )`, each in
[0, 2^52). `A` is the first lane, `StableHash`, so it is `typeKey` less 2^32;
`B` is the second, independent lane, `StableHash.Lane2`. Two layout keys get
one pair with a probability of about 2^-104 per pair of types; `Context`
crashes when they do (there is no probing in this mode, since probing depends
on the order types are registered in).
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


{-| The symbol of the descriptor of key `( a, b )`: `__eco_type_<a>_<b>`, each
lane as 13 lowercase hexadecimal digits, zero-padded (the `eco.type_desc`
verifier requires exactly this name).
-}
typeDescSymbol : ( Int, Int ) -> String
typeDescSymbol ( a, b ) =
    "__eco_type_" ++ hex13 a ++ "_" ++ hex13 b


{-| The 13 lowercase hexadecimal digits of `n`, in [0, 2^52). It divides by
16 as a `Float` of a multiple of 16, which is exact below 2^53, rather than
with `//`, which truncates to 32 bits on the JavaScript host.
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


hexDigit : Int -> Char
hexDigit d =
    if d < 10 then
        Char.fromCode (48 + d)

    else
        Char.fromCode (87 + d)



-- ====== LOCAL FUNCTIONS ======


{-| Returns the stable symbol of a local tail-recursive function named `name`,
the `ordinal`-th local function minted in the function whose symbol is
`enclosing`: `_tail_<displayName name>$<ordinal>$<enclosing>`.
-}
tailSymbol : Name -> Int -> String -> String
tailSymbol name ordinal enclosing =
    "_tail_" ++ displayName name ++ "$" ++ String.fromInt ordinal ++ "$" ++ enclosing


{-| Returns the stable symbol of a `VirtualDom.lazy` thunk over `arity`
arguments, the `ordinal`-th local function minted in the function whose symbol
is `enclosing`: `_lazy<arity>$<ordinal>$<enclosing>`.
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
So `mono_inline_57` becomes `mono_inline` and `go_pi3` becomes `go_pi`: the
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
            if String.endsWith "_" noDigits then
                String.dropRight 1 noDigits

            else
                noDigits
    in
    sanitizeName noUnderscore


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
