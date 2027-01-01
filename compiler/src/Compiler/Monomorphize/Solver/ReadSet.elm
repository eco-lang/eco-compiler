module Compiler.Monomorphize.Solver.ReadSet exposing
    ( guardFor
    , interfaceHash, signatureHash
    , Reader, Table, reader, readerAt, withBodiesOf, globalsByName, targetsIn, targetsKey, targetAnnotations, programOf, staticHash, loggedHash
    , addHashed, known, signatureFact
    , rows
    )

{-| A specialization (_spec_) translated in one build need not be translated
again in the next if nothing its translation read has changed. This module names
what a translation reads of the program and gives each such thing a hash, so
that the two builds can be compared.

A translation starts from the spec's _filing key_, its global and the type it
was created for. What it reads of the program beside that key is its _read set_,
a list of _facts_. A fact has a name and a value. The value is a hash, written
so that it does not depend on the ids handed out during the build.

The _static facts_ follow from the spec's definition `g`, whatever the type in
the key:

  - `body g`: its node, its annotation and those of the globals its body refers
    to, with the super classes of the type variables met
    (`BodyHash.hashDefinition`).
  - `iface h`, for `g` itself and each global its body refers to: what may be
    read of the node of `h` without reading its body (`interfaceHash`).
  - `sig h`, for the same globals: the lambda-set signature of `h`
    (`signatureHash`).
  - `karity k`, for each kernel its body refers to: the arities that the aliases
    of `k` in the program declare.

The _logged facts_ depend on the type in the key as well. A translation notes
them as it reads them (`Engine.noteRead`), while the run keeps facts
(`Engine.StaleLog`):

  - `union T`: the declaration of the custom type `T`, or that there is none.
  - `target h`: a global that was the one member of a called local function's
    lambda set, and so a candidate for a direct call. Its value covers the
    annotation, the interface and the signature of `h`.
  - `karity k`: as above, for a kernel that was such a member and is called
    directly.

`staticHash` and `loggedHash` each join one kind into a single hash. `Reader` is
the program they read, and `Table` keeps what they have computed, since the
specs of one definition share its static facts.

The list of facts can be checked. `guardFor` gives a guard for translating a
spec again, under which a guarded read of the program (`Engine.ReadGuard`) stops
the compiler when the read set does not cover it.


# The check

@docs guardFor


# Facts

@docs interfaceHash, signatureHash
@docs Reader, Table, reader, readerAt, withBodiesOf, globalsByName, targetsIn, targetsKey, targetAnnotations, programOf, staticHash, loggedHash


# Facts computed before

@docs addHashed, known, signatureFact


# Dump

@docs rows

-}

import Array
import Compiler.Core.Index as Index
import Compiler.Core.StableHash as SH
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Typed.BodyHash as BodyHash
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.Stub as Stub
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Compiler.Monomorphize.Solver.Engine as Engine exposing (S)
import Compiler.Monomorphize.Solver.LssInfer as LssInfer
import Compiler.Monomorphize.Solver.MonoKeys as MonoKeys
import Data.Map as DMap
import Dict exposing (Dict)
import Kv



-- ====== THE FACTS OF ONE SPEC ======


{-| Returns the lookups in the program of `s` that `BodyHash.hashDefinition`
needs.
-}
programOf : S -> BodyHash.Program
programOf s =
    { node = \g -> Engine.nodeOf g s.env
    , annotation = \g -> Engine.annotationOf g s.env
    , classOf = \mid -> Engine.classOf mid s.env
    }


{-| Returns the globals of the `target` facts among `reads`, in the order of
`reads`. `byName` gives the global for a name, and a name it does not have is
left out.
-}
targetsIn : Dict String TOpt.Global -> List String -> List TOpt.Global
targetsIn byName reads =
    List.filterMap
        (\fact ->
            if String.startsWith "target " fact then
                Dict.get (String.dropLeft 7 fact) byName

            else
                Nothing
        )
        reads


{-| Returns, by name, the globals that have a node and those that a lambda-set
member stands for (`Engine.SourceGlobal`). A member can stand for a global with
no node, and that it has none is then what is read of it.
-}
globalsByName : S -> Dict String TOpt.Global
globalsByName s =
    let
        add : TOpt.Global -> Dict String TOpt.Global -> Dict String TOpt.Global
        add g acc =
            Dict.insert (BodyHash.globalName g) g acc
    in
    Kv.foldUnordered
        (\_ source acc ->
            case source of
                Engine.SourceGlobal g ->
                    add g acc

                _ ->
                    acc
        )
        (List.foldl add Dict.empty (Engine.nodeGlobals s.env))
        s.lssMemberTable.sources


{-| Returns, for a run `s` that has translated its specs, the guard for
translating spec `specId` of `global` again. The guard covers the static facts
of the definition and the logged facts `s` holds for the spec. For a record
accessor it covers nothing.

`firstFresh` is the key of the first type variable id the run made itself, its
`nextMVarId` at the start. The table of globals by name is built once, when the
first two arguments are given.

-}
guardFor : Int -> S -> Int -> Mono.Global -> Engine.ReadGuard
guardFor firstFresh s =
    let
        byName : Dict String TOpt.Global
        byName =
            globalsByName s
    in
    \specId global ->
        let
            reads : List String
            reads =
                Maybe.withDefault [] (Dict.get specId s.staleLog.readsOf)

            targets : List TOpt.Global
            targets =
                targetsIn byName reads

            units : List String -> Dict String ()
            units names =
                Dict.fromList (List.map (\n -> ( n, () )) names)

            logged : Dict String ()
            logged =
                units reads
        in
        case global of
            Mono.Accessor field ->
                { spec = "." ++ field, nodes = Dict.empty, globals = Dict.empty, kernels = Dict.empty, unions = Dict.empty, vars = Dict.empty, lambdas = Dict.empty, firstFresh = firstFresh }

            Mono.Global home name ->
                let
                    g : TOpt.Global
                    g =
                        TOpt.Global home name

                    ( def, _ ) =
                        BodyHash.hashDefinition (programOf s) targets g BodyHash.noAliases
                in
                { spec = BodyHash.globalName g
                , nodes = units def.nodes
                , globals = units (Dict.keys def.refs ++ List.map BodyHash.globalName targets)
                , kernels =
                    units
                        (List.map Engine.kernelText def.kernels
                            ++ List.filterMap
                                (\fact ->
                                    if String.startsWith "karity " fact then
                                        Just (String.dropLeft 7 fact)

                                    else
                                        Nothing
                                )
                                reads
                        )
                , unions = logged
                , vars = def.vars
                , lambdas = def.lambdas
                , firstFresh = firstFresh
                }



-- ====== VALUES ======


{-| Returns the hash of what a translation may read of a global's node without
reading its body (`Engine.ifaceOf`): the kind of the node, or that there is
none; its declared arity (`LssInfer.declaredArityOf`); and the kernel it is an
alias of, if it is one. For a link the kinds of the nodes it leads to are hashed
too, up to eight links on. `Define` and `TrackedDefine` count as one kind.
-}
interfaceHash : S -> TOpt.Global -> ( Int, Int )
interfaceHash s g =
    let
        kind : TOpt.Node TypeIds.MVarId -> Int
        kind node =
            case node of
                TOpt.Define _ _ _ ->
                    1

                TOpt.TrackedDefine _ _ _ _ ->
                    1

                TOpt.Ctor _ _ _ ->
                    2

                TOpt.Enum _ _ ->
                    3

                TOpt.Box _ ->
                    4

                TOpt.Link _ ->
                    5

                TOpt.Cycle _ _ _ _ ->
                    6

                TOpt.Manager ->
                    7

                TOpt.PortIncoming _ ->
                    8

                TOpt.PortOutgoing _ ->
                    9

        kinds : Int -> TOpt.Global -> SH.Wide -> SH.Wide
        kinds fuel at h =
            case Engine.slotOf at s.env of
                Nothing ->
                    SH.wordW 0 h

                -- The numbers of `kind`: a definition on its own, or a group.
                Just (Engine.NotDecoded (Stub.Group _)) ->
                    SH.wordW 6 h

                Just (Engine.NotDecoded _) ->
                    SH.wordW 1 h

                Just (Engine.There (TOpt.Link target)) ->
                    if fuel <= 0 then
                        SH.wordW 5 h

                    else
                        kinds (fuel - 1) target (SH.wordW 5 h)

                Just (Engine.There node) ->
                    SH.wordW (kind node) h

        alias : String
        alias =
            Maybe.withDefault "" (Maybe.map Engine.kernelText (LssInfer.kernelAliasOf g s))
    in
    SH.initW
        |> kinds 8 g
        |> SH.intW (LssInfer.declaredArityOf g s)
        |> SH.stringW alias
        |> SH.finishW


{-| Returns the hash of a global's lambda-set signature, with members written by
their stable keys (`MonoKeys.memberKey`), and the memo of those keys to carry on
with.

A signature that was not inferred gives `( 0, 0 )`, and a trivial one gives 1
and its number of arrows. A global with no node counts as not inferred, whether
or not `s` holds a signature for it: it gets one only once something asks for
it, so that would depend on what the run has done.

-}
signatureHash : S -> TOpt.Global -> Engine.MonoKeys -> ( ( Int, Int ), Engine.MonoKeys )
signatureHash s g mk0 =
    case Engine.slotOf g s.env |> Maybe.andThen (\_ -> Engine.globalIdOf g s) |> Maybe.andThen (\id -> Engine.lssSignatureOf id s) of
        Just sig ->
            if sig.trivial then
                ( ( 1, Array.length sig.arrows ), mk0 )

            else
                Array.foldl
                    (\fact ( h, mk ) ->
                        let
                            ( members, mk1 ) =
                                List.foldl
                                    (\m ( ks, k0 ) ->
                                        case MonoKeys.memberKey s.registry m k0 of
                                            ( k, k1 ) ->
                                                ( k :: ks, k1 )
                                    )
                                    ( [], mk )
                                    fact.members

                            h1 : SH.Wide
                            h1 =
                                h
                                    |> SH.intW fact.rep
                                    |> SH.intW
                                        (if fact.top then
                                            1 + fact.topKind

                                         else
                                            0
                                        )
                                    |> SH.wordW (List.length members)
                        in
                        ( List.foldl SH.intW (List.foldl SH.pairW h1 (List.sort members)) (List.sort fact.sources), mk1 )
                    )
                    ( SH.initW, mk0 )
                    sig.arrows
                    |> Tuple.mapFirst SH.finishW

        Nothing ->
            ( ( 0, 0 ), mk0 )


{-| Returns the hash of the arities listed for the kernel `k` in `arities`, or
of the empty list when it has no entry.
-}
kernelArityHash : String -> Dict String (List Int) -> ( Int, Int )
kernelArityHash k arities =
    let
        distinct : List Int
        distinct =
            Maybe.withDefault [] (Dict.get k arities)
    in
    SH.finishW (List.foldl SH.intW (SH.wordW (List.length distinct) SH.initW) distinct)


{-| Returns the arities that the aliases of each kernel declare, by the kernel's
name, in ascending order without repeats. A kernel has several when its aliases
disagree, and no entry when it has no alias.
-}
kernelArities : S -> Dict String (List Int)
kernelArities s =
    Dict.foldl
        (\k aliases acc ->
            Dict.insert (Engine.kernelText k) (Dict.keys (Dict.fromList (List.map (\( _, a ) -> ( a, () )) aliases))) acc
        )
        Dict.empty
        s.env.kernelAliasArities


{-| Returns the hash of each custom type declaration in `env`, by the name of
its fact (`Engine.unionFact`).
-}
unionHashes : TypeEnv.GlobalTypeEnv -> Dict String ( Int, Int )
unionHashes env =
    DMap.foldl
        (\home menv acc ->
            Dict.foldl (\n union a -> Dict.insert (Engine.unionFact home n) (unionHash union) a) acc menv.unions
        )
        Dict.empty
        env


{-| Returns the hash of a custom type's declaration: its representation option,
its type variables, its constructor count, and its constructors in order, each
with its name, index and argument types.
-}
unionHash : Can.Union -> ( Int, Int )
unionHash (Can.Union u) =
    let
        opts : Int
        opts =
            case u.opts of
                Can.Normal ->
                    1

                Can.Enum ->
                    2

                Can.Unbox ->
                    3

        ctor : Can.Ctor -> SH.Wide -> SH.Wide
        ctor (Can.Ctor c) h =
            List.foldl declTypeW (h |> SH.stringW c.name |> SH.intW (Index.toMachine c.index) |> SH.wordW (List.length c.args)) c.args
    in
    List.foldl ctor (List.foldl SH.stringW (SH.initW |> SH.wordW opts |> SH.intW u.numAlts |> SH.wordW (List.length u.vars)) u.vars) u.alts
        |> SH.finishW


{-| Folds a type from a declaration into the hash. Type variables are written by
name. A `Filled` alias is written by its body, and a `Holey` one by its body and
its arguments; the alias's own name is left out.
-}
declTypeW : Can.Type String -> SH.Wide -> SH.Wide
declTypeW t h =
    case t of
        Can.TLambda _ a b ->
            declTypeW b (declTypeW a (SH.wordW 1 h))

        Can.TVar v ->
            SH.stringW v (SH.wordW 2 h)

        Can.TType home n args ->
            List.foldl declTypeW (SH.wordW (List.length args) (SH.stringW (typeName home n) (SH.wordW 3 h))) args

        Can.TRecord fields ext ->
            Dict.foldl (\k (Can.FieldType i ft) a -> declTypeW ft (SH.intW i (SH.stringW k a)))
                (SH.stringW (Maybe.withDefault "" ext) (SH.wordW (Dict.size fields) (SH.wordW 4 h)))
                fields

        Can.TUnit ->
            SH.wordW 5 h

        Can.TTuple a b c ->
            List.foldl declTypeW (SH.wordW 6 h) (a :: b :: Maybe.withDefault [] (Maybe.map List.singleton c))

        Can.TAlias _ _ args aliasType ->
            case aliasType of
                Can.Holey inner ->
                    List.foldl (\( v, at ) a -> declTypeW at (SH.stringW v a)) (declTypeW inner (SH.wordW 7 h)) args

                Can.Filled inner ->
                    declTypeW inner (SH.wordW 8 h)


{-| Returns `name` in the module `home` as text, in the form
`BodyHash.globalName` gives.
-}
typeName : ModuleName.Canonical -> String -> String
typeName home name =
    BodyHash.globalName (TOpt.Global home name)



-- ====== FACTS AS THEY ARE NEEDED ======


{-| A program to read facts of: the state of a run, with the parts of it that
facts look up by name.

`unions` holds the hash of each declaration by the name of its fact, and
`arities` what `kernelArities` returns.

-}
type alias Reader =
    { s : S
    , byName : Dict String TOpt.Global
    , unions : Dict String ( Int, Int )
    , arities : Dict String (List Int)
    }


{-| Returns the reader of the run `s`, and a table to start with, which
holds what `before` does (a table of the same program) or nothing. The signatures
of `s` should all have been inferred, since a `sig` fact does not infer one that
is missing.

The table starts with one fact, `entry`, the name of the entry module. It
belongs to the whole program: neither `staticHash` nor `loggedHash` covers it.

-}
reader : Maybe Table -> S -> ( Reader, Table )
reader before s =
    ( { s = s, byName = globalsByName s, unions = unionHashes s.env.globalTypeEnv, arities = kernelArities s }
    , case before of
        Just t ->
            { t | keys = s.monoKeys }

        Nothing ->
            { facts = Dict.singleton "entry" (SH.finishW (SH.stringW (typeName s.env.currentModule "") SH.initW))
            , defs = Dict.empty
            , aliases = BodyHash.noAliases
            , keys = s.monoKeys
            , targets = Dict.empty
            , targetBodies = 0
            }
    )


{-| The reader of the same program at a later state of its run, which has more
signatures. Its logged facts may be asked for only of members known before.
-}
readerAt : S -> Reader -> Reader
readerAt s r =
    { r | s = s }


{-| The reader with the bodies that are decoded in a later state of its run. It reads everything else as before.
-}
withBodiesOf : S -> Reader -> Reader
withBodiesOf s r =
    if s.env.bodies.count == r.s.env.bodies.count then
        r

    else
        let
            old : S
            old =
                r.s

            env : Engine.Env
            env =
                old.env
        in
        { r | s = { old | env = { env | nodesById = s.env.nodesById, bodies = s.env.bodies, superStatic = Dict.union s.env.superStatic env.superStatic } } }


{-| What has been computed so far from one `Reader`, to be passed from each call
to the next.

`facts` holds values by the name of the fact. `defs` holds, by the name of a
definition, the names of its static facts and their joint hash. `aliases` and
`keys` are the memos that hashing definitions and lambda-set members fills.

`targets` holds, by `targetsKey`, the hashes of the annotations that the `target` facts of a spec need. They are in
the numbering of ids that the body of the spec's definition starts, so computing them reads that body;
`targetBodies` counts how often that was done.

-}
type alias Table =
    { facts : Dict String ( Int, Int )
    , defs : Dict String ( List String, ( Int, Int ) )
    , aliases : BodyHash.Aliases
    , keys : Engine.MonoKeys
    , targets : Dict String (List ( Int, Int ))
    , targetBodies : Int
    }


{-| Adds the facts `sig h` and `iface h` of the global `h`, unless the table has
them.
-}
addGlobal : Reader -> TOpt.Global -> Table -> Table
addGlobal r h t =
    let
        name : String
        name =
            BodyHash.globalName h
    in
    if Dict.member ("iface " ++ name) t.facts then
        t

    else
        case signatureFact r h t of
            ( _, t1 ) ->
                { t1 | facts = Dict.insert ("iface " ++ name) (interfaceHash r.s h) t1.facts }


{-| Returns the value of the fact `sig h` (`signatureHash`), computed once.
-}
signatureFact : Reader -> TOpt.Global -> Table -> ( ( Int, Int ), Table )
signatureFact r h t =
    let
        fact : String
        fact =
            "sig " ++ BodyHash.globalName h
    in
    case Dict.get fact t.facts of
        Just sig ->
            ( sig, t )

        Nothing ->
            case signatureHash r.s h t.keys of
                ( sig, keys ) ->
                    ( sig, { t | keys = keys, facts = Dict.insert fact sig t.facts } )


{-| Adds what an earlier build found of a definition, given by its name: the hash
of its signature and that of its static facts.
-}
known : String -> ( Int, Int ) -> ( Int, Int ) -> Table -> Table
known name signature static t =
    { t | facts = Dict.insert ("sig " ++ name) signature t.facts, defs = Dict.insert name ( [], static ) t.defs }


{-| Adds the fact `karity k` of the kernel named `k`.
-}
addKernel : Reader -> String -> Table -> Table
addKernel r k t =
    { t | facts = Dict.insert ("karity " ++ k) (kernelArityHash k r.arities) t.facts }


{-| Folds each of the facts `names` into the hash in order, its name and then
its value. A fact that `facts` does not have counts as `( 0, 0 )`.
-}
combined : Dict String ( Int, Int ) -> List String -> SH.Wide -> SH.Wide
combined facts names h =
    List.foldl (\n acc -> SH.pairW (Maybe.withDefault ( 0, 0 ) (Dict.get n facts)) (SH.stringW n acc)) h names


{-| Adds the static facts of a definition and their joint hash, unless the table
has them.
-}
addDefinition : Reader -> TOpt.Global -> Table -> Table
addDefinition r g t0 =
    let
        name : String
        name =
            BodyHash.globalName g
    in
    if Dict.member name t0.defs then
        t0

    else
        case BodyHash.hashDefinition (programOf r.s) [] g t0.aliases of
            ( def, aliases ) ->
                addHashed r g def { t0 | aliases = aliases }


{-| `addDefinition` for a definition whose own hash is computed (`def`) and which
the table does not have.
-}
addHashed : Reader -> TOpt.Global -> BodyHash.Definition -> Table -> Table
addHashed r g def t0 =
        let
            name : String
            name =
                BodyHash.globalName g

            t1 : Table
            t1 =
                Dict.foldl (\_ h t -> addGlobal r h t) { t0 | facts = Dict.insert ("body " ++ name) def.hash t0.facts } def.refs

            kernels : List String
            kernels =
                List.map Engine.kernelText def.kernels

            t2 : Table
            t2 =
                List.foldl (addKernel r) t1 kernels

            names : List String
            names =
                ("body " ++ name)
                    :: List.map (\h -> "iface " ++ h) (Dict.keys def.refs)
                    ++ List.map (\h -> "sig " ++ h) (Dict.keys def.refs)
                    ++ List.map (\k -> "karity " ++ k) kernels
        in
        { t2 | defs = Dict.insert name ( names, SH.finishW (combined t2.facts names SH.initW) ) t2.defs }


{-| Adds the logged facts `reads` of a spec of `g`, and returns their names in
the form the table uses. A `target` fact whose global `r` does not know is not
added, but its name is returned.

A `target` fact goes in under its own name followed by the word `in` and the
name of `g`. The annotation in it is hashed in the numbering of ids that the
fact `body g` starts, so its value can differ from one reading definition to
another. A union with no declaration has the value `( 0, 0 )`.

-}
addLogged : Reader -> TOpt.Global -> List String -> Table -> ( List String, Table )
addLogged r g reads t0 =
    let
        targets : List TOpt.Global
        targets =
            targetsIn r.byName reads

        ( extras, tT ) =
            if List.isEmpty targets then
                ( [], t0 )

            else
                case targetAnnotations r g targets t0 of
                    ( annotations, tA ) ->
                        ( List.map2 (\h anno -> ( BodyHash.globalName h, anno )) targets annotations, List.foldl (addGlobal r) tA targets )

        targetValue : Dict String ( Int, Int ) -> String -> ( Int, Int ) -> ( Int, Int )
        targetValue facts h anno =
            SH.finishW (combined facts [ "iface " ++ h, "sig " ++ h ] (SH.pairW anno SH.initW))

        suffix : String
        suffix =
            " in " ++ BodyHash.globalName g

        tX : Table
        tX =
            { tT | facts = List.foldl (\( h, anno ) acc -> Dict.insert ("target " ++ h ++ suffix) (targetValue tT.facts h anno) acc) tT.facts extras }
    in
    List.foldl
        (\fact ( names, t ) ->
            if String.startsWith "target " fact then
                ( (fact ++ suffix) :: names, t )

            else if String.startsWith "karity " fact then
                ( fact :: names, addKernel r (String.dropLeft 7 fact) t )

            else
                ( fact :: names
                , { t | facts = Dict.insert fact (Maybe.withDefault ( 0, 0 ) (Dict.get fact r.unions)) t.facts }
                )
        )
        ( [], tX )
        reads
        |> Tuple.mapFirst List.reverse


{-| Returns the hash of the annotation of each of `targets` in the numbering of ids that the definition of `g` starts.

If the table does not have them, the module of `g` has to be decoded in the state of the reader (`withBodiesOf`): the compiler
stops if it is not, and does not decode it here, since nobody would see that.
-}
targetAnnotations : Reader -> TOpt.Global -> List TOpt.Global -> Table -> ( List ( Int, Int ), Table )
targetAnnotations r g targets t =
    let
        key : String
        key =
            targetsKey g targets
    in
    case Dict.get key t.targets of
        Just annotations ->
            ( annotations, t )

        Nothing ->
            case BodyHash.hashDefinition (programOf r.s) targets g t.aliases of
                ( def, aliases ) ->
                    let
                        annotations : List ( Int, Int )
                        annotations =
                            List.map Tuple.second def.extras
                    in
                    ( annotations, { t | aliases = aliases, targets = Dict.insert key annotations t.targets, targetBodies = t.targetBodies + 1 } )


{-| Returns the name of an entry of `Table.targets`: the definition, and the globals of its `target` facts in the order of the facts.
-}
targetsKey : TOpt.Global -> List TOpt.Global -> String
targetsKey g targets =
    String.join " " (List.map BodyHash.globalName (g :: targets))


{-| Returns the joint hash of the static facts of `global`'s definition, their
names and values, and the table with them added. An accessor has none and gives
`( 0, 0 )`.
-}
staticHash : Reader -> Mono.Global -> Table -> ( ( Int, Int ), Table )
staticHash r global t =
    case global of
        Mono.Accessor _ ->
            ( ( 0, 0 ), t )

        Mono.Global home name ->
            let
                g : TOpt.Global
                g =
                    TOpt.Global home name

                t1 : Table
                t1 =
                    addDefinition r g t
            in
            ( Maybe.withDefault ( 0, 0 ) (Maybe.map Tuple.second (Dict.get (BodyHash.globalName g) t1.defs)), t1 )


{-| Returns the joint hash of the logged facts `reads` of a spec of `global`,
their names and values, and the table `addLogged` gives. The hash is `( 0, 0 )`
when `reads` is empty or `global` is an accessor. It depends on the order of
`reads`.
-}
loggedHash : Reader -> Mono.Global -> List String -> Table -> ( ( Int, Int ), Table )
loggedHash r global reads t =
    case ( global, reads ) of
        ( Mono.Global home name, _ :: _ ) ->
            case addLogged r (TOpt.Global home name) reads t of
                ( names, t1 ) ->
                    ( SH.finishW (combined t1.facts names SH.initW), t1 )

        _ ->
            ( ( 0, 0 ), t )



-- ====== THE DUMP ======


{-| Returns the read sets of a run that has translated its specs and inferred
its signatures, as lines of text whose fields are separated by tabs. The script
`test/scripts/check-read-set.py` reads these lines, so their format is an
interface.

  - `fact <name> <hash>`: one for each fact in the table at the end.
  - `def <definition> <hash> <names>`: the joint hash of a definition's static
    facts, and their names.
  - `read <global> <filing key> <hash> <names>`: one for each record in
    `s.monoKeys`, with a hash of the spec's static and logged facts and the names
    of the logged ones.
  - `rec <global> <filing key> <record hash> <references>`: one for each of the
    same records, with the filing keys of the specs its node refers to.

The name of a `target` fact ends with the word `in` and the definition that read
it, because its value can depend on that definition.

-}
rows : S -> List String
rows s =
    let
        ( r, table0 ) =
            reader Nothing s

        specRow : Int -> Engine.MonoKeysRecord -> ( List String, Table ) -> ( List String, Table )
        specRow specId record ( acc, t0 ) =
            let
                start : String
                start =
                    record.global ++ "\t" ++ MonoKeys.showKey record.key ++ "\t"

                rec : String
                rec =
                    "rec\t" ++ start ++ MonoKeys.showKey record.hash ++ "\t" ++ String.join "," (List.map MonoKeys.showKey record.refs)
            in
            case Registry.lookupSpecKey specId s.registry of
                Just ( Mono.Global home name, _ ) ->
                    let
                        g : TOpt.Global
                        g =
                            TOpt.Global home name

                        ( names, t1 ) =
                            addLogged r g (Maybe.withDefault [] (Dict.get specId s.staleLog.readsOf)) (addDefinition r g t0)

                        static : ( Int, Int )
                        static =
                            Maybe.withDefault ( 0, 0 ) (Maybe.map Tuple.second (Dict.get (BodyHash.globalName g) t1.defs))

                        whole : ( Int, Int )
                        whole =
                            SH.finishW (combined t1.facts names (SH.pairW static SH.initW))
                    in
                    ( ("read\t" ++ start ++ MonoKeys.showKey whole ++ "\t" ++ String.join "," names) :: rec :: acc, t1 )

                _ ->
                    -- An accessor has no facts.
                    ( ("read\t" ++ start ++ MonoKeys.showKey ( 0, 0 ) ++ "\t") :: rec :: acc, t0 )

        ( specRows, table ) =
            Dict.foldl specRow ( [], table0 ) s.monoKeys.records
    in
    List.map (\( n, h ) -> "fact\t" ++ n ++ "\t" ++ MonoKeys.showKey h) (Dict.toList table.facts)
        ++ List.map (\( n, ( names, h ) ) -> "def\t" ++ n ++ "\t" ++ MonoKeys.showKey h ++ "\t" ++ String.join "," names) (Dict.toList table.defs)
        ++ List.sort specRows
