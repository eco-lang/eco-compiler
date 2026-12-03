module Compiler.StableIdentity exposing
    ( Identity, SymbolTable, build, buildChecked, canonicalType, checkedSymbol, frame, globalKey
    , identityFor, ownerGlobal, sourceTable, unitId, derived, stamp, retainLambdaProvenance
    )

{-| Versioned, framed external identities. Dense solver numbers are only handles
into immutable provenance tables. No dense number is ever encoded in a name.

@docs Identity, SymbolTable, build, buildChecked, canonicalType, checkedSymbol, frame, globalKey
@docs identityFor, ownerGlobal, sourceTable, unitId, derived, stamp, retainLambdaProvenance

-}

import Array
import Bytes.Encode as Encode
import Codec.Sha1 as Sha1
import Compiler.Core.Id as Id
import Compiler.Core.Index as Index
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.DecisionTree.Test as DT
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.IR.Typed.FreeLocals as FreeLocals
import Compiler.IR.Typed.Optimized as TOpt
import Data.Map as DMap
import Data.NonEmptyList as NE
import Dict exposing (Dict)
import Hash
import Kv
import Mlir.Mlir exposing (MlirAttr(..), MlirOp)
import Set
import System.Crash


{-| The metadata of one source-owned external definition.
-}
type alias Identity =
    { symbol : String, key : String, ownerKey : String, unit : String, package : String, moduleName : String }


{-| Dense lookup handles to stable external identities.
-}
type alias SymbolTable =
    Dict Int Identity


{-| Frames Unicode scalar values, not UTF-8 bytes or UTF-16 code units.
-}
frame : String -> String
frame text =
    let
        chars =
            String.toList text
    in
    String.fromInt (List.length chars) ++ ":" ++ String.concat (List.map (\c -> String.fromInt (Char.toCode c) ++ ",") chars)


{-| A canonical source compilation unit, including its package.
-}
unitId : Mono.Global -> String
unitId global =
    case global of
        Mono.Global (ModuleName.Canonical ( author, package ) name) _ ->
            "eco.unit.v1:" ++ frame author ++ frame package ++ frame name

        Mono.Accessor _ ->
            "eco.unit.v1:accessors"


{-| Package-qualified, unambiguous source definition identity.
-}
globalKey : Mono.Global -> String
globalKey global =
    case global of
        Mono.Global (ModuleName.Canonical ( author, package ) home) name ->
            parts [ "global", frame author, frame package, frame home, frame name ]

        Mono.Accessor field ->
            parts [ "accessor", frame field ]


{-| Children are already canonical ASCII. Length-prefix them without expanding
all of their characters at each tree level. Raw source strings use `frame` once.
-}
parts : List String -> String
parts =
    List.map (\child -> String.fromInt (String.length child) ++ ":" ++ child) >> String.concat


{-| Registers a spelling, rejecting unequal canonical keys sharing a digest.
The injected digest makes collision rejection directly testable.
-}
checkedSymbol : (String -> String) -> String -> String -> Dict String String -> Result String ( String, Dict String String )
checkedSymbol digest prefix key seen =
    let
        symbol =
            prefix ++ digest key
    in
    case Dict.get symbol seen of
        Just old ->
            if old == key then
                Ok ( symbol, seen )

            else
                Err ("Stable identity collision: " ++ symbol)

        Nothing ->
            Ok ( symbol, Dict.insert symbol key seen )


{-| Builds all live external specialization names from immutable creation keys.
-}
build : Mono.SpecializationRegistry -> SymbolTable
build registry =
    case buildChecked registry of
        Ok symbols ->
            symbols

        Err message ->
            System.Crash.crash message


{-| Validates collisions and duplicate definitions separately. Identical keys on
two live dense specs are rejected rather than emitting duplicate definitions.
-}
buildChecked : Mono.SpecializationRegistry -> Result String SymbolTable
buildChecked registry =
    Array.toIndexedList registry.reverseMapping
        |> List.foldl
            (\( sid, entry ) result ->
                result
                    |> Result.andThen
                        (\( symbols, seen, owners ) ->
                            case entry of
                                Nothing ->
                                    Ok ( symbols, seen, owners )

                                Just _ ->
                                    let
                                        provenance =
                                            creation registry sid

                                        key =
                                            "eco.identity.v1:" ++ encode registry [ ( "spec", sid ) ] provenance

                                        owner =
                                            ownerGlobal registry provenance
                                    in
                                    checkedSymbol (Encode.string >> Encode.encode >> Sha1.hex) "eco_spec_" key seen
                                        |> Result.andThen
                                            (\( symbol, seen1 ) ->
                                                case Dict.get symbol owners of
                                                    Just priorSid ->
                                                        Err ("Duplicate stable identity for specs " ++ String.fromInt priorSid ++ " and " ++ String.fromInt sid ++ ": " ++ key)

                                                    Nothing ->
                                                        Ok ( Dict.insert sid (fromOwner owner symbol key) symbols, seen1, Dict.insert symbol sid owners )
                                            )
                        )
            )
            (Ok ( Dict.empty, Dict.empty, Dict.empty ))
        |> Result.map (\( symbols, _, _ ) -> symbols)


fromOwner : Mono.Global -> String -> String -> Identity
fromOwner owner symbol key =
    case owner of
        Mono.Global (ModuleName.Canonical ( author, package ) home) _ ->
            { symbol = symbol, key = key, ownerKey = symbol, unit = unitId owner, package = author ++ "/" ++ package, moduleName = home }

        Mono.Accessor _ ->
            { symbol = symbol, key = key, ownerKey = symbol, unit = unitId owner, package = "", moduleName = "" }


{-| Names an owner-private definition, checking the shared symbol namespace.
-}
derived : String -> Identity -> Int -> Dict String String -> ( Identity, Dict String String )
derived category owner ordinal seen =
    let
        key =
            "eco.identity.v1:" ++ parts [ category, owner.symbol, String.fromInt ordinal ]
    in
    case checkedSymbol (Encode.string >> Encode.encode >> Sha1.hex) ("eco_" ++ category ++ "_") key seen of
        Ok ( symbol, next ) ->
            ( { owner | symbol = symbol, key = key }, next )

        Err message ->
            System.Crash.crash message


{-| Stamps a definition and every ABI helper with explicit source ownership.
The symbol metadata is always the actual `sym_name`, including helper suffixes.
-}
stamp : Identity -> MlirOp -> MlirOp
stamp owner op =
    case Dict.get "sym_name" op.attrs of
        Just (StringAttr symbol) ->
            { op
                | attrs =
                    Dict.union
                        (Dict.fromList
                            [ ( "eco.unit_id", StringAttr owner.unit )
                            , ( "eco.symbol_id", StringAttr symbol )
                            , ( "eco.owner", StringAttr owner.ownerKey )
                            , ( "eco.module", StringAttr owner.moduleName )
                            , ( "eco.package", StringAttr owner.package )
                            , ( "eco.identity_version", StringAttr "1" )
                            ]
                        )
                        op.attrs
            }

        _ ->
            op


{-| Retains private-lambda creation keys before CAF motion or pruning can erase
the original enclosing node. Dense lambda IDs remain lookup handles only.
-}
retainLambdaProvenance : Mono.MonoGraph -> Mono.SpecializationRegistry
retainLambdaProvenance (Mono.MonoGraph graph) =
    let
        visit sid work ordinal table =
            case work of
                [] -> table
                expr :: rest ->
                    let
                        ( nextOrdinal, nextTable ) = case expr of
                            Mono.MonoClosure info _ _ ->
                                case Kv.get info.lambdaId table of
                                    Just _ -> ( ordinal, table )
                                    Nothing -> ( ordinal + 1, Kv.insert info.lambdaId (Mono.IdentityParts [ Mono.IdentityAtom "owner-private-lambda", Mono.IdentitySpec sid, Mono.IdentityAtom (String.fromInt ordinal) ]) table )
                            _ -> ( ordinal, table )
                    in visit sid (Traverse.childrenOf expr ++ rest) nextOrdinal nextTable

        body node = case node of
            Mono.MonoDefine value _ -> Just value
            Mono.MonoTailFunc _ value _ -> Just value
            Mono.MonoPortIncoming value _ -> Just value
            Mono.MonoPortOutgoing value _ -> Just value
            _ -> Nothing
        registry = graph.registry
        tables = registry.identityTables
        lambdas = Array.toIndexedList graph.nodes |> List.foldl
            (\( sid, entry ) table -> case entry |> Maybe.andThen body of
                Just value -> visit sid [ value ] 0 table
                Nothing -> table)
            tables.lambdas
    in
    { registry | identityTables = { tables | lambdas = lambdas } }


{-| Looks up a stable identity; missing provenance is an invariant failure.
-}
identityFor : SymbolTable -> Int -> Identity
identityFor symbols sid =
    case Dict.get sid symbols of
        Just value ->
            value

        Nothing ->
            System.Crash.crash "Missing stable specialization identity"


creation : Mono.SpecializationRegistry -> Int -> Mono.IdentityProvenance
creation registry sid =
    case Array.get sid registry.creationKeys |> Maybe.andThen identity of
        Just value ->
            value

        Nothing ->
            System.Crash.crash "Missing immutable specialization creation provenance"


{-| Finds the explicit source owner, following synthetic-owner references.
-}
ownerGlobal : Mono.SpecializationRegistry -> Mono.IdentityProvenance -> Mono.Global
ownerGlobal registry provenance =
    case provenance of
        Mono.IdentityGlobal global ->
            global

        Mono.IdentitySpec sid ->
            ownerGlobal registry (creation registry sid)

        Mono.IdentityParts children ->
            case
                List.filterMap
                    (\p ->
                        case p of
                            Mono.IdentityGlobal _ ->
                                Just p

                            Mono.IdentitySpec _ ->
                                Just p

                            Mono.IdentityParts _ ->
                                Just p

                            _ ->
                                Nothing
                    )
                    children
                    |> List.head
            of
                Just p ->
                    ownerGlobal registry p

                Nothing ->
                    System.Crash.crash "Identity has no source owner"

        _ ->
            System.Crash.crash "Identity has no source owner"


type alias Alpha =
    Dict ( String, Int ) Int


encode : Mono.SpecializationRegistry -> List ( String, Int ) -> Mono.IdentityProvenance -> String
encode registry active provenance =
    encodeState registry active provenance Dict.empty |> Tuple.first


encodeState : Mono.SpecializationRegistry -> List ( String, Int ) -> Mono.IdentityProvenance -> Alpha -> ( String, Alpha )
encodeState registry active provenance alpha =
    let
        follow kind handle lookup =
            if List.member ( kind, handle ) active then
                ( parts [ "backreference", kind, String.fromInt (ancestorDistance ( kind, handle ) active) ], alpha )

            else
                case lookup of
                    Just value ->
                        encodeState registry (( kind, handle ) :: active) value alpha

                    Nothing ->
                        System.Crash.crash ("Missing stable identity provenance: " ++ kind)

        children tag values =
            List.foldl
                (\value ( reversed, state ) ->
                    let
                        ( key, next ) =
                            encodeState registry active value state
                    in
                    ( key :: reversed, next )
                )
                ( [], alpha )
                values
                |> (\( reversed, next ) -> ( parts (tag :: List.reverse reversed), next ))
    in
    case provenance of
        Mono.IdentityAtom text ->
            ( parts [ "atom", frame text ], alpha )

        Mono.IdentityGlobal global ->
            ( globalKey global, alpha )

        Mono.IdentityType tipe ->
            canonicalTypeState (\mid state -> encodeState registry active (Mono.IdentityMember mid) state) tipe alpha

        Mono.IdentityExpr expr ->
            ( expressionKey registry active expr, alpha )

        Mono.IdentityParts values ->
            children "parts" values

        Mono.IdentitySet values ->
            canonicalSet (\value state -> encodeState registry active value state) values alpha

        Mono.IdentitySpec sid ->
            follow "spec" sid (Array.get sid registry.creationKeys |> Maybe.andThen identity)

        Mono.IdentityLambda lambda ->
            let
                raw = case lambda of
                    Mono.AnonymousLambda _ uid -> uid
            in
            follow "lambda" raw (Kv.get lambda registry.identityTables.lambdas)

        Mono.IdentityMember mid ->
            case Dict.get mid registry.identityTables.members of
                Just value ->
                    follow "member" mid (Just value)

                Nothing ->
                    encodeState registry active (Mono.IdentitySource mid) alpha

        Mono.IdentityFamily fid ->
            follow "family" fid (Dict.get fid registry.identityTables.families)

        Mono.IdentityInstance tag ->
            if tag == 0 then
                ( parts [ "instance-root" ], alpha )

            else
                follow "instance" tag (Dict.get tag registry.identityTables.instances)

        Mono.IdentitySource raw ->
            case Dict.get raw registry.identityTables.sources of
                Just ( global, ordinal ) ->
                    ( parts [ "source-lambda", globalKey global, String.fromInt ordinal ], alpha )

                Nothing ->
                    System.Crash.crash "Missing source-lambda provenance"


{-| Stable structural ordering followed by one shared root alpha environment.
A tie that would require choosing an unbound variable's identity cannot be
broken with dense member order; reject it rather than merge distinct graphs.
-}
canonicalSet : (a -> Alpha -> ( String, Alpha )) -> List a -> Alpha -> ( String, Alpha )
canonicalSet encoder values alpha =
    let
        ordered = List.map (\value -> ( encoder value alpha |> Tuple.first, value )) values |> List.sortBy Tuple.first
        go remaining previous reversed state =
            case remaining of
                [] -> ( parts ("set" :: List.reverse reversed), state )
                ( standalone, value ) :: rest ->
                    let
                        ( key, next ) = encoder value state
                        introduces = Dict.size (encoder value alpha |> Tuple.second) > Dict.size alpha
                        tied = previous == Just standalone || (List.head rest |> Maybe.map Tuple.first) == Just standalone
                    in
                    if tied && introduces then
                        System.Crash.crash "Ambiguous alpha-normalized member set: unresolved variables under equal structural member provenance"
                    else
                        go rest (Just standalone) (key :: reversed) next
    in go ordered Nothing [] alpha


{-| Canonical shared-CAF body provenance. Regions, operation counters and dense
spec handles are excluded; all referenced specs are resolved transitively.
Closure-bearing candidates are owner-private and never use this grammar.
-}
expressionKey : Mono.SpecializationRegistry -> List ( String, Int ) -> Mono.MonoExpr -> String
expressionKey registry active root =
    let
        text =
            frame

        typ t =
            canonicalType (encode registry active << Mono.IdentityMember) t

        pair ( name, value ) =
            parts [ text name, go value ]

        named xs =
            parts (List.map pair xs)

        literal lit =
            case lit of
                Mono.LBool value ->
                    parts
                        [ "bool"
                        , if value then
                            "true"

                          else
                            "false"
                        ]

                Mono.LInt value ->
                    parts [ "int", String.fromInt value ]

                Mono.LFloat value ->
                    parts [ "float", String.fromFloat value ]

                Mono.LChar value ->
                    parts [ "char", text value ]

                Mono.LStr value ->
                    parts [ "string", text value ]

        container kind =
            case kind of
                Mono.ListContainer ->
                    "list"

                Mono.Tuple2Container ->
                    "tuple2"

                Mono.Tuple3Container ->
                    "tuple3"

                Mono.CustomContainer name ->
                    parts [ "custom", text name ]

        path p =
            case p of
                Mono.MonoRoot name t ->
                    parts [ "root", text name, typ t ]

                Mono.MonoIndex index kind t inner ->
                    parts [ "index", String.fromInt index, container kind, typ t, path inner ]

                Mono.MonoField name t inner ->
                    parts [ "field", text name, typ t, path inner ]

                Mono.MonoUnbox t inner ->
                    parts [ "unbox", typ t, path inner ]

        dtPath p =
            case p of
                Mono.DtRoot name t ->
                    parts [ "root", text name, typ t ]

                Mono.DtIndex index kind t inner ->
                    parts [ "index", String.fromInt index, container kind, typ t, dtPath inner ]

                Mono.DtUnbox t inner ->
                    parts [ "unbox", typ t, dtPath inner ]

        test t =
            case t of
                DT.IsCtor home name index count _ ->
                    parts [ "ctor", globalKey (Mono.Global home name), String.fromInt (Index.toMachine index), String.fromInt count ]

                DT.IsCons ->
                    "cons"

                DT.IsNil ->
                    "nil"

                DT.IsInt value ->
                    parts [ "int", String.fromInt value ]

                DT.IsChr value ->
                    parts [ "char", text value ]

                DT.IsStr value ->
                    parts [ "string", text value ]

                DT.IsBool value ->
                    parts
                        [ "bool"
                        , if value then
                            "true"

                          else
                            "false"
                        ]

        decider d =
            case d of
                Mono.Leaf (Mono.Inline value) ->
                    parts [ "inline", go value ]

                Mono.Leaf (Mono.Jump index) ->
                    parts [ "jump", String.fromInt index ]

                Mono.Chain tests yes no ->
                    parts [ "chain", parts (List.map (\( p, t ) -> parts [ dtPath p, test t ]) (NE.toList tests)), decider yes, decider no ]

                Mono.FanOut p edges fallback ->
                    parts [ "fanout", dtPath p, parts (List.map (\( t, d1 ) -> parts [ test (DT.fromFanTest t), decider d1 ]) (NE.toList edges)), decider fallback ]

        maybeInt value =
            Maybe.map String.fromInt value |> Maybe.withDefault "none"

        intList values =
            parts (List.map String.fromInt values)

        callKey info =
            parts
                [ case info.callModel of
                    Mono.FlattenedExternal ->
                        "external"

                    Mono.StageCurried ->
                        "curried"
                , case info.callKind of
                    Mono.CallDirectKnownSegmentation ->
                        "direct-staged"

                    Mono.CallDirectFlat ->
                        "direct-flat"

                    Mono.CallGenericApply ->
                        "generic"

                    Mono.CallSegmentationUnknown ->
                        "unknown-stage"
                , intList info.stageArities
                , intList info.remainingStageArities
                , String.fromInt info.initialRemaining
                , if info.isSingleStageSaturated then
                    "saturated"

                  else
                    "partial"
                , maybeInt info.fastPapPrefix
                , maybeInt info.setArity
                , typ info.evaluatorReturnType
                , Maybe.map typ info.printType |> Maybe.withDefault "none"
                , case info.captureAbi of
                    Nothing ->
                        "no-capture-abi"

                    Just abi ->
                        parts [ parts (List.map typ abi.captureTypes), parts (List.map typ abi.paramTypes), typ abi.returnType ]
                , case info.fastEvaluatorSpec of
                    Just sid ->
                        encode registry active (Mono.IdentitySpec sid)

                    Nothing ->
                        case info.fastEvaluator of
                            Nothing ->
                                "no-fast-evaluator"

                            Just lambda ->
                                encode registry active (Mono.IdentityLambda lambda)
                ]

        def d =
            case d of
                Mono.MonoDef name value ->
                    parts [ "def", text name, go value ]

                Mono.MonoTailDef name params value ->
                    parts [ "taildef", text name, parts (List.map (\( n, t ) -> parts [ text n, typ t ]) params), go value ]

        go expr =
            let
                body =
                    case expr of
                        Mono.MonoLiteral value _ ->
                            literal value

                        Mono.MonoVarLocal name _ ->
                            parts [ "local", text name ]

                        Mono.MonoVarGlobal _ sid _ ->
                            parts [ "global", encode registry active (Mono.IdentitySpec sid) ]

                        Mono.MonoVarKernel _ prefix home name _ ->
                            parts [ "kernel", text prefix, text home, text name ]

                        Mono.MonoList _ items _ ->
                            parts ("list" :: List.map go items)

                        Mono.MonoClosure _ _ _ ->
                            System.Crash.crash "Shared CAF provenance cannot contain a closure"

                        Mono.MonoCall _ fn args _ info ->
                            parts [ "call", go fn, parts (List.map go args), callKey info ]

                        Mono.MonoTailCall name args _ ->
                            parts [ "tailcall", text name, named args ]

                        Mono.MonoIf branches final _ ->
                            parts [ "if", parts (List.map (\( a, b ) -> parts [ go a, go b ]) branches), go final ]

                        Mono.MonoLet binding body1 _ ->
                            parts [ "let", def binding, go body1 ]

                        Mono.MonoDestruct (Mono.MonoDestructor name p t) body1 _ ->
                            parts [ "destruct", text name, path p, typ t, go body1 ]

                        Mono.MonoCase name rootName tree jumps _ ->
                            parts [ "case", text name, text rootName, decider tree, parts (List.map (\( i, e ) -> parts [ String.fromInt i, go e ]) jumps) ]

                        Mono.MonoRecordCreate fields _ ->
                            parts [ "record", named fields ]

                        Mono.MonoRecordAccess value field _ ->
                            parts [ "access", go value, text field ]

                        Mono.MonoRecordUpdate value fields _ ->
                            parts [ "update", go value, named fields ]

                        Mono.MonoTupleCreate _ shape _ ->
                            parts ("tuple" :: List.map go (Mono.tupleToList shape))

                        Mono.MonoUnit ->
                            "unit"

                        Mono.MonoAccessorValue _ name _ ->
                            parts [ "accessor", text name ]
            in
            parts [ body, typ (Mono.typeOf expr) ]
    in
    go root


ancestorDistance : ( String, Int ) -> List ( String, Int ) -> Int
ancestorDistance target ancestors =
    case ancestors of
        head :: rest ->
            if head == target then
                0

            else
                1 + ancestorDistance target rest

        [] ->
            System.Crash.crash "Missing identity backreference ancestor"


{-| Canonicalizes a type with alpha-normalized type and lambda-set variables.
Member names must come from explicit provenance, never integer spellings.
-}
canonicalType : (Int -> String) -> Mono.MonoType -> String
canonicalType member tipe =
    canonicalTypeState (\mid state -> ( member mid, state )) tipe Dict.empty |> Tuple.first


canonicalTypeState : (Int -> Alpha -> ( String, Alpha )) -> Mono.MonoType -> Alpha -> ( String, Alpha )
canonicalTypeState member tipe initial =
    let
        number kind raw state =
            case Dict.get ( kind, raw ) state of
                Just n ->
                    ( String.fromInt n, state )

                Nothing ->
                    let
                        n =
                            Dict.size state
                    in
                    ( String.fromInt n, Dict.insert ( kind, raw ) n state )

        walk t state =
            case t of
                Mono.MInt ->
                    ( "int", state )

                Mono.MFloat ->
                    ( "float", state )

                Mono.MBool ->
                    ( "bool", state )

                Mono.MChar ->
                    ( "char", state )

                Mono.MString ->
                    ( "string", state )

                Mono.MUnit ->
                    ( "unit", state )

                Mono.MVar raw constraint ->
                    let
                        ( n, next ) =
                            number "type" (Id.toComparable raw) state
                    in
                    ( parts
                        [ "var"
                        , n
                        , if constraint == Mono.CNumber then
                            "number"

                          else
                            "value"
                        ]
                    , next
                    )

                Mono.MList child ->
                    sequence "list" [ Hash.value child ] state

                Mono.MTuple shape ->
                    sequence "tuple" (List.map Hash.value (Mono.tupleToList shape)) state

                Mono.MRecord fields ->
                    let
                        ( values, next ) =
                            walkList (List.map (Tuple.second >> Hash.value) (Dict.toList fields)) state
                    in
                    ( parts [ "record", parts (List.map frame (Dict.keys fields)), parts values ], next )

                Mono.MCustom home name args ->
                    sequence (parts [ "custom", globalKey (Mono.Global home name) ]) (List.map Hash.value args) state

                Mono.MFunction anno args result ->
                    let
                        ( children, state1 ) =
                            walkList (List.map Hash.value (args ++ [ result ])) state

                        ( annotation, next ) =
                            case anno of
                                Mono.LTop _ ->
                                    ( "top", state1 )

                                Mono.LVar raw ->
                                    let
                                        ( n, annotationState ) =
                                            number "set" raw state1
                                    in
                                    ( parts [ "set-var", n ], annotationState )

                                Mono.LSet ms ->
                                    members "set" ms state1

                                Mono.LPartial ms ->
                                    members "partial" ms state1
                    in
                    ( parts [ "function", annotation, parts children ], next )

        members tag handles state =
            let
                ( key, next ) = canonicalSet member handles state
            in ( parts [ tag, key ], next )


        sequence tag children state =
            let
                ( encoded, next ) =
                    walkList children state
            in
            ( parts (tag :: encoded), next )

        walkList children state =
            List.foldl
                (\child ( acc, st ) ->
                    let
                        ( value, next ) =
                            walk child st
                    in
                    ( value :: acc, next )
                )
                ( [], state )
                children
                |> Tuple.mapFirst List.reverse
    in
    walk tipe initial


{-| Recovers source ownership after every PreMono clone/synthetic transform.
The walk is local to each definition, so inserting another definition cannot
renumber these ordinals. Raw IDs are retained only as lookup handles.
-}
sourceTable : DMap.Dict comparable TOpt.Global (TOpt.Node TypeIds.MVarId) -> Dict Int ( Mono.Global, Int )
sourceTable nodes =
    let
        expr owner work ordinal table =
            case work of
                [] -> table
                e :: rest ->
                    let
                        maybeRaw =
                            case e of
                                TOpt.Function lam _ _ _ ->
                                    lam

                                TOpt.TrackedFunction lam _ _ _ ->
                                    lam

                                _ ->
                                    Nothing

                        next =
                            case maybeRaw of
                                Just raw ->
                                    case Dict.get (Id.toComparable raw) table of
                                        Nothing ->
                                            ( ordinal + 1, Dict.insert (Id.toComparable raw) ( owner, ordinal ) table )

                                        Just prior ->
                                            if prior == ( owner, ordinal ) then
                                                ( ordinal + 1, table )

                                            else
                                                System.Crash.crash "Source lambda id has conflicting owner/local ordinal"

                                Nothing ->
                                    ( ordinal, table )
                    in
                    case next of
                        ( nextOrdinal, nextTable ) -> expr owner (FreeLocals.children e ++ rest) nextOrdinal nextTable

        bodies node =
            case node of
                TOpt.Define e _ _ ->
                    [ e ]

                TOpt.TrackedDefine _ e _ _ ->
                    [ e ]

                TOpt.PortIncoming e _ _ ->
                    [ e ]

                TOpt.PortOutgoing e _ _ ->
                    [ e ]

                TOpt.Cycle _ values funcs _ ->
                    List.map Tuple.second values ++ List.concatMap defBodies funcs

                _ ->
                    []

        defBodies def =
            case def of
                TOpt.Def _ _ body _ ->
                    [ body ]

                TOpt.TailDef _ _ _ body _ _ ->
                    [ body ]
    in
    DMap.foldl
        (\(TOpt.Global home name) node table ->
            case node of
                TOpt.Cycle _ values funcs _ ->
                    let
                        walkNamed ( localName, body ) acc =
                            expr (Mono.Global home localName) [ body ] 0 acc

                        namedDef def =
                            case def of
                                TOpt.Def _ localName body _ ->
                                    ( localName, body )

                                TOpt.TailDef _ localName _ body _ _ ->
                                    ( localName, body )
                    in
                    List.foldl walkNamed (List.foldl walkNamed table values) (List.map namedDef funcs)

                _ ->
                    expr (Mono.Global home name) (bodies node) 0 table
        )
        Dict.empty
        nodes
