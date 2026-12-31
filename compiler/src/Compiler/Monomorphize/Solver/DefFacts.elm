module Compiler.Monomorphize.Solver.DefFacts exposing
    ( Source, moduleKey
    , Settled, settle
    , encode
    , linesOf
    , differences
    , guards
    )

{-| The definitions file of an entry point: for each module of the last build,
what the solver computed of its definitions before the work loop, their
lambda-set signatures and the hashes of the facts the state file's records are
checked against (`Compiler.Monomorphize.Solver.ReadSet`), so that a build infers
and hashes only the modules an edit reached.

**What is reused, and when.** The unit is a module. Its entry says what it was
computed from:

  - the hash of its _artefact_, the bytes of the typed graph the front end made
    of it (its `.ecot` file; for a module of a package, the artefacts of all the
    packages together). Its nodes, its annotations and the solver roots that say
    which of them share an id are a function of these bytes, up to the numbering
    of ids;
  - the _foreign_ globals: every global of another module that a body of it names,
    before the pre-mono passes or after them, with one joint hash of what can be
    read of each: its _interface_, and its signature.

The entry holds when both are what they were. The interface of a global covers
what the pre-mono passes read of it (`EtaExpand.runWithFacts`; the chain of
references that `AliasForward` and `TypedKernelValues` follow from an alias), its
annotation and its relation to the other annotations of its module
(`BodyHash.hashAnnotations`), and `ReadSet.interfaceHash`. The kernels' aliases,
which any module of the program can add to, are hashed whole for the file.

So with an entry that holds, the pre-mono passes, the hashing of a definition and
the inference of its signature would read only things that are the same, and they
are functions: their results are the stored ones. What is stored of a module is
its definitions' interfaces and signatures too, which are again what other
modules' entries are checked against; modules are settled imports first. Modules
that name each other in a cycle (Elm has none) are never reused.

A change of a position or a comment changes the artefact: the module is computed
anew, with the same results, so the entries of the modules that import it and the
records of its specs still hold.

@docs Source, moduleKey


# Settling a program

@docs Settled, settle


# The file

@docs encode


# For another hash

@docs linesOf


# Checks

@docs differences, guards

-}

import Array exposing (Array)
import Bytes exposing (Bytes)
import Bytes.Decode as BD
import Bytes.Encode as BE
import Compiler.Core.StableHash as SH
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.IR.Typed.BodyHash as BodyHash
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.Monomorphize.Solver.Engine as Engine exposing (S)
import Compiler.Monomorphize.Solver.LssInfer as LssInfer
import Compiler.Monomorphize.Solver.MonoKeys as MonoKeys
import Compiler.Monomorphize.Solver.ReadSet as ReadSet
import Compiler.Monomorphize.Solver.SpecCodec as Codec exposing (Row, Val(..))
import Dict exposing (Dict)
import Utils.Bytes.Encode as UE



-- ====== IN ======


{-| What the build gives: the hash of each module's artefact, given its
`moduleKey` (an empty one for a module to compute anew in every build); a global's node with its ids
but before the pre-mono passes; what the η-expansion reads of a global
(`EtaExpand.runWithFacts`); and the file of the last build.
-}
type alias Source =
    { artefact : String -> String
    , node : TOpt.Global -> Maybe (TOpt.Node TypeIds.MVarId)
    , eta : TOpt.Global -> List Int
    , bytes : Maybe Bytes
    }


{-| The name of a module.
-}
moduleKey : ModuleName.Canonical -> String
moduleKey (ModuleName.Canonical ( author, project ) moduleName) =
    author ++ "/" ++ project ++ "/" ++ moduleName


homeOf : TOpt.Global -> String
homeOf (TOpt.Global home _) =
    moduleKey home



-- ====== A MODULE ======


{-| What is known of a module: what it was computed from, and its definitions in
the order of their names. `artefact` is empty for a module that must not be
reused.
-}
type alias Module =
    { home : ModuleName.Canonical
    , artefact : String
    , foreign : List TOpt.Global
    , seen : ( Int, Int )
    , defs : List Def
    }


{-| A definition: the hash of its interface, of its signature, and of its static
facts (`ReadSet.staticHash`).
-}
type alias Def =
    { name : String
    , interface : ( Int, Int )
    , signature : ( Int, Int )
    , static : ( Int, Int )
    }


{-| A stored signature: the number of arrows of a trivial one, or the facts of
each arrow, with the rows of its members.
-}
type StoredSignature
    = NoSignature
    | Trivial Int
    | Arrows (List StoredArrow)


type alias StoredArrow =
    { rep : Int, top : Bool, topKind : Int, members : List Int, sources : List Int }


type alias StoredModule =
    { mod : Module
    , signatures : List StoredSignature
    }


type alias File =
    { header : String
    , strings : Array String
    , rows : List Row
    , modules : List StoredModule
    }


{-| A program whose definitions are settled: every module, in the order of their
names; which were computed anew; whether the file would be another; and the
hashes, for `ReadSet.reader`.
-}
type alias Settled =
    { modules : List Module
    , header : String
    , computed : List String
    , changed : Bool
    , table : ReadSet.Table
    }



-- ====== SETTLING ======


type Progress
    = Waiting
    | Open
    | Done Module


type alias State =
    { s : S
    , t : ReadSet.Table
    , progress : Dict String Progress
    , interfaces : Dict String ( Int, Int )
    , computed : List String
    , cyclic : Dict String ()
    }


type alias Env =
    { source : Source
    , reader : ReadSet.Reader
    , globals : Dict String (List TOpt.Global)
    , stored : Dict String StoredModule
    , vals : Array Val
    }


{-| Gives every global with a node its signature, as inferring them all does, and
every definition its hashes, taking from the source's file what holds.
-}
settle : Source -> S -> ( Settled, S )
settle source s0 =
    let
        header : String
        header =
            headerOf s0

        file : Maybe File
        file =
            source.bytes
                |> Maybe.andThen parse
                |> Maybe.andThen
                    (\f ->
                        if f.header == header then
                            Just f

                        else
                            Nothing
                    )

        ( vals, s1 ) =
            case file of
                Just f ->
                    importRows (rawIds s0) f.strings f.rows s0

                Nothing ->
                    ( Array.empty, s0 )

        s2 : S
        s2 =
            MonoKeys.drainLogs s1

        ( reader, table0 ) =
            ReadSet.reader Nothing s2

        globals : Dict String (List TOpt.Global)
        globals =
            globalsByModule s2

        env : Env
        env =
            { source = source
            , reader = reader
            , globals = globals
            , stored =
                case file of
                    Just f ->
                        List.foldl (\m acc -> Dict.insert (moduleKey m.mod.home) m acc) Dict.empty f.modules

                    Nothing ->
                        Dict.empty
            , vals = vals
            }

        done : State
        done =
            List.foldl (settleModule env)
                { s = s2, t = table0, progress = Dict.empty, interfaces = Dict.empty, computed = [], cyclic = Dict.empty }
                (Dict.keys globals)

        modules : List Module
        modules =
            Dict.values done.progress
                |> List.filterMap
                    (\p ->
                        case p of
                            Done m ->
                                Just m

                            _ ->
                                Nothing
                    )
    in
    ( { modules = modules
      , header = header
      , computed = List.reverse done.computed
      , changed = not (List.isEmpty done.computed) || Dict.size env.stored /= List.length modules
      , table = done.t
      }
    , { s = done.s, keys = done.t.keys } |> withKeys
    )


withKeys : { s : S, keys : Engine.MonoKeys } -> S
withKeys r =
    let
        s : S
        s =
            r.s
    in
    { s | monoKeys = r.keys }


{-| What holds for a whole file: its layout, the entry module, and the aliases of
every kernel with the arities they declare.
-}
headerOf : S -> String
headerOf s =
    let
        aliases : SH.Wide
        aliases =
            Dict.foldl
                (\k names h ->
                    List.foldl (\( g, arity ) a -> a |> SH.stringW g |> SH.intW arity)
                        (h |> SH.stringW (Engine.kernelText k) |> SH.wordW (List.length names))
                        (List.sort names)
                )
                SH.initW
                s.env.kernelAliasArities
    in
    String.join " " [ "definitions 1", moduleKey s.env.currentModule, MonoKeys.showKey (SH.finishW aliases) ]


{-| Every global with a node or an annotation, by module, in the order of their
names.
-}
globalsByModule : S -> Dict String (List TOpt.Global)
globalsByModule s =
    Array.foldr
        (\g acc ->
            case g of
                Mono.Global home name ->
                    Dict.update (moduleKey home) (\old -> Just (TOpt.Global home name :: Maybe.withDefault [] old)) acc

                Mono.Accessor _ ->
                    acc
        )
        Dict.empty
        s.env.globalIds.globals
        |> Dict.map (\_ gs -> List.sortBy BodyHash.globalName gs)


{-| Returns, for each of the globals named in `wanted` (`BodyHash.globalName`) that a
module of the program defines, a line with the hashes of its definition and whether
`isConstructor` holds for it.
-}
linesOf : Dict String () -> (TOpt.Global -> Bool) -> Settled -> Dict String String
linesOf wanted isConstructor settled =
    let
        add : ModuleName.Canonical -> String -> Def -> Dict String String -> Dict String String
        add home key def acc =
            let
                name : String
                name =
                    key ++ "." ++ def.name
            in
            if Dict.member name wanted then
                Dict.insert name
                    (String.join " "
                        [ MonoKeys.showKey def.interface
                        , MonoKeys.showKey def.signature
                        , MonoKeys.showKey def.static
                        , if isConstructor (TOpt.Global home def.name) then
                            "ctor"

                          else
                            "-"
                        ]
                    )
                    acc

            else
                acc
    in
    List.foldl (\m acc -> List.foldl (add m.home (moduleKey m.home)) acc m.defs) Dict.empty settled.modules


rawIds : S -> Dict String Int
rawIds s =
    Dict.foldl (\raw holder acc -> Dict.insert holder raw acc) Dict.empty s.monoKeys.holders


importRows : Dict String Int -> Array String -> List Row -> S -> ( Array Val, S )
importRows rawOf strings rows s0 =
    List.foldl
        (\row ( vals, s ) ->
            case Codec.importRow rawOf strings vals row s of
                ( val, s1 ) ->
                    ( Array.push val vals, s1 )
        )
        ( Array.empty, s0 )
        rows


settleModule : Env -> String -> State -> State
settleModule env key st0 =
    case Maybe.withDefault Waiting (Dict.get key st0.progress) of
        Done _ ->
            st0

        Open ->
            -- Met again while it is being settled: every module still open is in the cycle or waits for it.
            { st0
                | cyclic =
                    Dict.foldl
                        (\k p acc ->
                            if p == Open then
                                Dict.insert k () acc

                            else
                                acc
                        )
                        st0.cyclic
                        st0.progress
            }

        Waiting ->
            case Dict.get key env.globals of
                Nothing ->
                    -- No global of it has a node or an annotation.
                    st0

                Just globals ->
                    let
                        st1 : State
                        st1 =
                            { st0 | progress = Dict.insert key Open st0.progress }

                        artefact : String
                        artefact =
                            env.source.artefact key
                    in
                    case Dict.get key env.stored of
                        Just stored ->
                            if artefact /= "" && stored.mod.artefact == artefact then
                                reuse env key globals stored (settleHomes env stored.mod.foreign st1)

                            else
                                compute env key artefact globals st1

                        Nothing ->
                            compute env key artefact globals st1


settleHomes : Env -> List TOpt.Global -> State -> State
settleHomes env globals st =
    List.foldl (settleModule env) st (Dict.keys (List.foldl (\g acc -> Dict.insert (homeOf g) () acc) Dict.empty globals))


finish : String -> Module -> State -> State
finish key m st =
    { st
        | progress = Dict.insert key (Done m) st.progress
        , interfaces = List.foldl (\d acc -> Dict.insert (key ++ "." ++ d.name) d.interface acc) st.interfaces m.defs
    }


{-| Takes a module from the file when what it names of other modules, which are
settled, is what it was, and computes it otherwise.
-}
reuse : Env -> String -> List TOpt.Global -> StoredModule -> State -> State
reuse env key globals stored st0 =
    let
        ( seen, st1 ) =
            seenOf env stored.mod.foreign st0

        signatures : Maybe (List (Maybe Engine.LssSignature))
        signatures =
            readSignatures env.vals stored.signatures []
    in
    case ( Dict.member key st1.cyclic, seen == stored.mod.seen, signatures ) of
        ( False, True, Just sigs ) ->
            if List.map (\(TOpt.Global _ name) -> name) globals == List.map .name stored.mod.defs then
                let
                    t : ReadSet.Table
                    t =
                        st1.t
                in
                finish key
                    stored.mod
                    { st1
                        | s = List.foldl install st1.s (List.map2 Tuple.pair globals sigs)
                        , t = List.foldl (\d acc -> ReadSet.known (key ++ "." ++ d.name) d.signature d.static acc) t stored.mod.defs
                    }

            else
                compute env key stored.mod.artefact globals st1

        _ ->
            compute env key stored.mod.artefact globals st1


install : ( TOpt.Global, Maybe Engine.LssSignature ) -> S -> S
install ( g, maybeSig ) s0 =
    case maybeSig of
        Just sig ->
            case Engine.globalRef g s0 of
                ( ref, s1 ) ->
                    Engine.putLssSignature ref.id sig s1

        Nothing ->
            s0


{-| Infers the signatures of a module's definitions and hashes them, after the
modules it names.
-}
compute : Env -> String -> String -> List TOpt.Global -> State -> State
compute env key artefact globals st0 =
    let
        ( hashedRev, aliases1 ) =
            List.foldl
                (\g ( acc, aliases ) ->
                    case BodyHash.hashDefinition (ReadSet.programOf st0.s) [] g aliases of
                        ( def, next ) ->
                            ( ( g, def ) :: acc, next )
                )
                ( [], st0.t.aliases )
                globals

        hashed : List ( TOpt.Global, BodyHash.Definition )
        hashed =
            List.reverse hashedRev

        named : Dict String TOpt.Global
        named =
            List.foldl (\( g, def ) acc -> namedBefore env.source g (Dict.union def.refs acc)) Dict.empty hashed

        foreign : List TOpt.Global
        foreign =
            List.filter (\g -> homeOf g /= key) (Dict.values named)

        t0 : ReadSet.Table
        t0 =
            st0.t

        st1 : State
        st1 =
            settleHomes env foreign { st0 | t = { t0 | aliases = aliases1 } }

        ( annotations, aliases2 ) =
            BodyHash.hashAnnotations (ReadSet.programOf st1.s) globals st1.t.aliases

        s2 : S
        s2 =
            { s = st1.s, keys = st1.t.keys }
                |> withKeys
                |> inferred globals
                |> MonoKeys.drainLogs

        reader : ReadSet.Reader
        reader =
            ReadSet.readerAt s2 env.reader

        t1 : ReadSet.Table
        t1 =
            st1.t

        t2 : ReadSet.Table
        t2 =
            List.foldl (\( g, def ) t -> ReadSet.addHashed reader g def t) { t1 | aliases = aliases2, keys = s2.monoKeys } hashed

        ( defsRev, t3 ) =
            List.foldl
                (\( g, ( _, annotation ) ) ( acc, t ) ->
                    let
                        (TOpt.Global _ name) =
                            g

                        ( static, tA ) =
                            ReadSet.staticHash reader (monoGlobal g) t

                        ( signature, tB ) =
                            ReadSet.signatureFact reader g tA
                    in
                    ( { name = name
                      , interface = interfaceOf env.source s2 g annotation
                      , signature = signature
                      , static = static
                      }
                        :: acc
                    , tB
                    )
                )
                ( [], t2 )
                (List.map2 Tuple.pair globals annotations)

        ( seen, st2 ) =
            seenOf env foreign { st1 | s = s2, t = t3, computed = key :: st1.computed }
    in
    finish key
        { home = homeName globals
        , artefact =
            if Dict.member key st2.cyclic then
                ""

            else
                artefact
        , foreign = foreign
        , seen = seen
        , defs = List.reverse defsRev
        }
        st2


homeName : List TOpt.Global -> ModuleName.Canonical
homeName globals =
    case globals of
        (TOpt.Global home _) :: _ ->
            home

        [] ->
            -- `globalsByModule` makes no empty module.
            ModuleName.Canonical ( "", "" ) ""


monoGlobal : TOpt.Global -> Mono.Global
monoGlobal (TOpt.Global home name) =
    Mono.Global home name


inferred : List TOpt.Global -> S -> S
inferred globals s0 =
    if s0.env.lss.enabled then
        List.foldl
            (\g s ->
                case Engine.nodeOf g s.env of
                    Just _ ->
                        Tuple.second (LssInfer.signatureFor g s)

                    Nothing ->
                        s
            )
            s0
            globals

    else
        s0


{-| Adds the globals that the node of `g` names before the pre-mono passes. One
that is an alias may be gone after them.
-}
namedBefore : Source -> TOpt.Global -> Dict String TOpt.Global -> Dict String TOpt.Global
namedBefore source g acc =
    case source.node g of
        Just node ->
            Dict.foldl (\_ h a -> Dict.insert (BodyHash.globalName h) h a) acc (LssInfer.globalsOfNode node)

        Nothing ->
            acc


{-| The hash of what other modules' definitions can read of a global, but for its
signature.
-}
interfaceOf : Source -> S -> TOpt.Global -> ( Int, Int ) -> ( Int, Int )
interfaceOf source s g annotation =
    SH.initW
        |> SH.pairW annotation
        |> SH.pairW (ReadSet.interfaceHash s g)
        |> (\h -> List.foldl SH.intW h (source.eta g))
        |> aliasW source 1000 g
        |> SH.finishW


{-| Writes the chain of bare references that starts at a global, which the pre-mono
passes follow from a reference to it: the name of each global on it with what the
η-expansion read of that global, since an expanded one ends the chain for the
passes after; and the kernel at its end, with the type the last definition gives
it. The type of a reference to a global is left out, as no pass reads it.
-}
aliasW : Source -> Int -> TOpt.Global -> SH.Wide -> SH.Wide
aliasW source fuel g h =
    let
        body : Maybe (TOpt.Expr TypeIds.MVarId)
        body =
            case source.node g of
                Just (TOpt.Define e _ _) ->
                    Just e

                Just (TOpt.TrackedDefine _ e _ _) ->
                    Just e

                _ ->
                    Nothing
    in
    case body of
        Just (TOpt.VarGlobal _ target _) ->
            if fuel <= 0 then
                SH.wordW 3 h

            else
                aliasW source (fuel - 1) target (List.foldl SH.intW (h |> SH.wordW 1 |> SH.stringW (BodyHash.globalName target)) (source.eta target))

        Just (TOpt.VarKernel _ prefix home name meta) ->
            h |> SH.wordW 2 |> SH.stringW (Engine.kernelText ( prefix, home, name )) |> SH.pairW (BodyHash.hashType meta.tipe)

        _ ->
            SH.wordW 0 h


{-| The joint hash of the names, interfaces and signatures of `globals`, whose
modules are settled. A global that no module has is only a name.
-}
seenOf : Env -> List TOpt.Global -> State -> ( ( Int, Int ), State )
seenOf env globals st0 =
    List.foldl
        (\g ( h, st ) ->
            let
                name : String
                name =
                    BodyHash.globalName g

                ( signature, t1 ) =
                    ReadSet.signatureFact (ReadSet.readerAt st.s env.reader) g st.t
            in
            ( h
                |> SH.stringW name
                |> SH.pairW (Maybe.withDefault ( 0, 0 ) (Dict.get name st.interfaces))
                |> SH.pairW signature
            , { st | t = t1 }
            )
        )
        ( SH.initW, st0 )
        globals
        |> Tuple.mapFirst SH.finishW


{-| The signatures of a module read into the run; `Nothing` when a member of one
is gone, or a value is not one `storeSignature` makes.
-}
readSignatures : Array Val -> List StoredSignature -> List (Maybe Engine.LssSignature) -> Maybe (List (Maybe Engine.LssSignature))
readSignatures vals stored acc =
    case stored of
        [] ->
            Just (List.reverse acc)

        NoSignature :: rest ->
            readSignatures vals rest (Nothing :: acc)

        (Trivial n) :: rest ->
            readSignatures vals rest (Just (LssInfer.signatureOf (List.map (\i -> { rep = i, members = [], top = False, topKind = Mono.tkLegacy, sources = [] }) (List.range 0 (n - 1)))) :: acc)

        (Arrows arrows) :: rest ->
            let
                memberOf : Int -> Maybe Int
                memberOf i =
                    case Array.get i vals of
                        Just (VMember m) ->
                            Just m

                        _ ->
                            Nothing

                facts : List ( List Int, Engine.ArrowFact )
                facts =
                    List.map
                        (\a ->
                            ( a.members
                            , { rep = a.rep, members = List.sort (List.filterMap memberOf a.members), top = a.top, topKind = a.topKind, sources = a.sources }
                            )
                        )
                        arrows
            in
            if List.all (\( rows, fact ) -> List.length rows == List.length fact.members) facts then
                readSignatures vals rest (Just (LssInfer.signatureOf (List.map Tuple.second facts)) :: acc)

            else
                Nothing



-- ====== THE FILE ======


{-| The file of a settled program, for a run `s` that has its signatures. It
depends on the program alone, whatever was reused.
-}
encode : Settled -> S -> Bytes
encode settled s =
    let
        ctx : Codec.Ctx
        ctx =
            { reg = s.registry, sources = s.lssMemberTable.sources, classes = s.env.superStatic, memberHashes = Nothing }

        step : Module -> ( List BE.Encoder, Codec.Tables ) -> ( List BE.Encoder, Codec.Tables )
        step m ( acc, t0 ) =
            let
                (ModuleName.Canonical ( author, project ) moduleName) =
                    m.home

                ( homeE, t1 ) =
                    stringsE [ author, project, moduleName ] t0

                ( foreignE, t2 ) =
                    listE globalE m.foreign t1

                ( defsE, t3 ) =
                    listE (defE ctx s m.home) m.defs t2
            in
            ( BE.sequence [ homeE, textE m.artefact, foreignE, hashE m.seen, defsE ] :: acc, t3 )

        ( modulesRev, tables ) =
            List.foldl step ( [], Codec.emptyTables s.monoKeys ) settled.modules
    in
    BE.encode
        (BE.sequence
            [ textE settled.header
            , Codec.listE textE (List.reverse tables.strings)
            , Codec.listE Codec.rowEncoder (List.reverse tables.rows)
            , UE.uintV (List.length modulesRev)
            , BE.sequence (List.reverse modulesRev)
            ]
        )


textE : String -> BE.Encoder
textE x =
    BE.sequence [ UE.uintV (BE.getStringWidth x), BE.string x ]


textD : BD.Decoder String
textD =
    Codec.tok |> BD.andThen BD.string


hashE : ( Int, Int ) -> BE.Encoder
hashE ( a, b ) =
    -- Both parts are below 2^52, so a float holds each exactly.
    BE.sequence [ BE.float64 Bytes.LE (toFloat a), BE.float64 Bytes.LE (toFloat b) ]


hashD : BD.Decoder ( Int, Int )
hashD =
    BD.map2 (\a b -> ( floor a, floor b )) (BD.float64 Bytes.LE) (BD.float64 Bytes.LE)


stringsE : List String -> Codec.Tables -> ( BE.Encoder, Codec.Tables )
stringsE xs t0 =
    List.foldl
        (\x ( acc, t ) ->
            case Codec.addString x t of
                ( i, t1 ) ->
                    ( UE.uintV i :: acc, t1 )
        )
        ( [], t0 )
        xs
        |> Tuple.mapFirst (\es -> BE.sequence (List.reverse es))


listE : (a -> Codec.Tables -> ( BE.Encoder, Codec.Tables )) -> List a -> Codec.Tables -> ( BE.Encoder, Codec.Tables )
listE f xs t0 =
    List.foldl
        (\x ( acc, t ) ->
            case f x t of
                ( e, t1 ) ->
                    ( e :: acc, t1 )
        )
        ( [], t0 )
        xs
        |> Tuple.mapFirst (\es -> BE.sequence (UE.uintV (List.length xs) :: List.reverse es))


globalE : TOpt.Global -> Codec.Tables -> ( BE.Encoder, Codec.Tables )
globalE (TOpt.Global (ModuleName.Canonical ( author, project ) moduleName) name) =
    stringsE [ author, project, moduleName, name ]


defE : Codec.Ctx -> S -> ModuleName.Canonical -> Def -> Codec.Tables -> ( BE.Encoder, Codec.Tables )
defE ctx s home d t0 =
    let
        ( nameE, t1 ) =
            stringsE [ d.name ] t0

        g : TOpt.Global
        g =
            TOpt.Global home d.name

        signature : Maybe Engine.LssSignature
        signature =
            Engine.nodeOf g s.env
                |> Maybe.andThen (\_ -> Engine.globalIdOf g s)
                |> Maybe.andThen (\id -> Engine.lssSignatureOf id s)

        ( sigE, t2 ) =
            signatureE ctx signature t1
    in
    ( BE.sequence [ nameE, hashE d.interface, hashE d.signature, hashE d.static, sigE ], t2 )


signatureE : Codec.Ctx -> Maybe Engine.LssSignature -> Codec.Tables -> ( BE.Encoder, Codec.Tables )
signatureE ctx signature t0 =
    case signature of
        Nothing ->
            ( UE.uintV 0, t0 )

        Just sig ->
            if sig.trivial then
                ( UE.uintV (Array.length sig.arrows + 2), t0 )

            else
                listE (arrowE ctx) (Array.toList sig.arrows) t0
                    |> Tuple.mapFirst (\e -> BE.sequence [ UE.uintV 1, e ])


arrowE : Codec.Ctx -> Engine.ArrowFact -> Codec.Tables -> ( BE.Encoder, Codec.Tables )
arrowE ctx fact t0 =
    case Codec.memberRows ctx fact.members t0 of
        ( rows, t1 ) ->
            ( BE.sequence
                [ UE.uintV fact.rep
                , UE.uintV
                    (if fact.top then
                        1

                     else
                        0
                    )
                , UE.uintV fact.topKind
                , Codec.listE UE.uintV rows
                , Codec.listE UE.uintV fact.sources
                ]
            , t1
            )


{-| Reads a file; `Nothing` for bytes that `encode` does not write.
-}
parse : Bytes -> Maybe File
parse bytes =
    BD.decode
        (BD.map3 (\header strings rows -> ( header, Array.fromList strings, rows ))
            textD
            (Codec.listD textD)
            (Codec.listD Codec.rowDecoder)
            |> BD.andThen
                (\( header, strings, rows ) ->
                    BD.map (File header strings rows) (Codec.listD (moduleD strings))
                )
        )
        bytes


moduleD : Array String -> BD.Decoder StoredModule
moduleD strings =
    let
        textAt : Int -> String
        textAt i =
            Maybe.withDefault "" (Array.get i strings)

        nameD : BD.Decoder String
        nameD =
            BD.map textAt Codec.tok

        homeD : BD.Decoder ModuleName.Canonical
        homeD =
            BD.map3 (\a p m -> ModuleName.Canonical ( a, p ) m) nameD nameD nameD

        foreignD : BD.Decoder TOpt.Global
        foreignD =
            BD.map2 TOpt.Global homeD nameD

        defD : BD.Decoder ( Def, StoredSignature )
        defD =
            BD.map2 Tuple.pair (BD.map4 Def nameD hashD hashD hashD) signatureD
    in
    BD.map5
        (\home artefact foreign seen defs ->
            { mod = { home = home, artefact = artefact, foreign = foreign, seen = seen, defs = List.map Tuple.first defs }
            , signatures = List.map Tuple.second defs
            }
        )
        homeD
        textD
        (Codec.listD foreignD)
        hashD
        (Codec.listD defD)


signatureD : BD.Decoder StoredSignature
signatureD =
    let
        arrowD : BD.Decoder StoredArrow
        arrowD =
            BD.map5 (\rep top topKind members sources -> { rep = rep, top = top == 1, topKind = topKind, members = members, sources = sources })
                Codec.tok
                Codec.tok
                Codec.tok
                (Codec.listD Codec.tok)
                (Codec.listD Codec.tok)
    in
    Codec.tok
        |> BD.andThen
            (\tag ->
                if tag == 0 then
                    BD.succeed NoSignature

                else if tag == 1 then
                    BD.map Arrows (Codec.listD arrowD)

                else
                    BD.succeed (Trivial (tag - 2))
            )



-- ====== CHECKS ======


{-| How a program settled with a file differs from the same program settled with
none: the definitions whose hashes are not the same, which must be none
(`names.specState = verify`).
-}
differences : Settled -> Settled -> List String
differences reused computed =
    let
        ofModule : Module -> Module -> List String
        ofModule a b =
            let
                key : String
                key =
                    moduleKey b.home

                same : Def -> Def -> Maybe String
                same x y =
                    if x == y then
                        Nothing

                    else
                        Just ("the definitions file: " ++ key ++ "." ++ y.name)
            in
            if ( a.home, a.artefact, List.map BodyHash.globalName a.foreign ) /= ( b.home, b.artefact, List.map BodyHash.globalName b.foreign ) || a.seen /= b.seen || List.length a.defs /= List.length b.defs then
                [ "the definitions file: module " ++ key ]

            else
                List.filterMap identity (List.map2 same a.defs b.defs)
    in
    if List.length reused.modules /= List.length computed.modules then
        [ "the definitions file: the modules" ]

    else
        List.concat (List.map2 ofModule reused.modules computed.modules)


{-| Infers the signature of every unit again, from a state `s` that has them all,
with its reads checked (`Engine.ReadGuard`): beside its own nodes it may read of
the globals its bodies name only what a module's entry covers, and no custom
type. Returns the definitions whose signature came out different. A read that is
not covered stops the compiler. The first type variable made by the solver is
`firstFresh`.
-}
guards : Int -> S -> List String
guards firstFresh s =
    let
        kernels : Dict String ()
        kernels =
            Dict.foldl (\k _ acc -> Dict.insert (Engine.kernelText k) () acc) Dict.empty s.env.kernelAliasArities

        units : List String -> Dict String ()
        units names =
            Dict.fromList (List.map (\n -> ( n, () )) names)

        check : TOpt.Global -> List String -> List String
        check g wrong =
            let
                ( def, _ ) =
                    BodyHash.hashDefinition (ReadSet.programOf s) [] g BodyHash.noAliases

                members : List TOpt.Global
                members =
                    LssInfer.unitOf g s

                guard : Engine.ReadGuard
                guard =
                    { spec = "signature of " ++ BodyHash.globalName g
                    , nodes = units def.nodes
                    , globals = units (Dict.keys def.refs ++ def.nodes ++ List.map BodyHash.globalName members)
                    , kernels = Dict.union (units (List.map Engine.kernelText def.kernels)) kernels
                    , unions = Dict.empty
                    , vars = def.vars
                    , lambdas = def.lambdas
                    , firstFresh = firstFresh
                    }

                again : S
                again =
                    MonoKeys.drainLogs (LssInfer.inferAgain guard g s)

                same : TOpt.Global -> Bool
                same m =
                    Tuple.first (ReadSet.signatureHash again m again.monoKeys) == Tuple.first (ReadSet.signatureHash s m s.monoKeys)
            in
            if List.all same members then
                wrong

            else
                BodyHash.globalName g :: wrong
    in
    List.foldl check [] (Engine.nodeGlobals s.env)
