module Compiler.Monomorphize.Solver.ReadSet exposing
    ( guardFor
    , interfaceHash, signatureHash
    , Reader, Table, reader, staticHash, loggedHash
    , rows
    )

{-| What each spec's record says its translation read of the program beside its
filing key (plans/incremental-front-end-05-skip-global-phase.md, S1;
design\_docs/incremental-builds/stable-ids/m3-global-phase-reuse-design.md,
section 1.2). A record can stand for a translation in a later build when its
filing key and every fact it names are unchanged.

A _fact_ has a name and a value, a hash. The static facts are those of the
definition, whatever the filing key:

  - `body g`: its node, its annotation and those of the globals its body refers
    to, with the class of every type variable (`BodyHash.hashDefinition`);
  - `iface h`, for the definition and each global its body refers to: what is
    read of its node without reading its body (`interfaceHash`);
  - `sig h`, for the same: its lambda-set signature (`signatureHash`);
  - `karity k`, for each kernel its body refers to: the arity that kernel's
    aliases, anywhere in the program, declare.

The logged facts depend on the key too, so a translation notes each one as it
reads it (`Engine.noteRead`):

  - `union T`: the declaration of a custom type, or that there is none;
  - `target h`: a global that a lambda-set member named, called in place of a
    local function: its annotation in the numbering of `body g`, its interface
    and its signature;
  - `karity k`: as above, of a kernel that a member named.

One more fact, `entry`, the entry module, is read by every translation and
belongs to the whole program.

`Engine.ReadGuard` checks that this list is complete.


# The check

@docs guardFor


# Facts

@docs interfaceHash, signatureHash
@docs Reader, Table, reader, staticHash, loggedHash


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
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Compiler.Monomorphize.Solver.Engine as Engine exposing (S)
import Compiler.Monomorphize.Solver.LssInfer as LssInfer
import Compiler.Monomorphize.Solver.MonoKeys as MonoKeys
import Data.Map as DMap
import Dict exposing (Dict)
import Kv



-- ====== THE FACTS OF ONE SPEC ======


{-| The program as `BodyHash.hashDefinition` looks it up.
-}
programOf : S -> BodyHash.Program
programOf s =
    { node = \g -> Engine.nodeOf g s.env
    , annotation = \g -> Engine.annotationOf g s.env
    , classOf = \mid -> Engine.classOf mid s.env
    }


{-| The globals among the logged facts `reads` that a lambda-set member named,
in the order of their names.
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


{-| Every global that has a node or that a lambda-set member names, by name. A
member can name a global with no node; that it has none is what is read of it.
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
translating spec `specId` of `global` again: it allows the reads the record of
that spec names and no other. An accessor's record names none.

`s.nextMVarId` before the run is `firstFresh`. The globals are looked up once,
when the first argument is given.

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


{-| The hash of what a translation reads of a global's node without reading its
body: what kind of node it is and, links followed, whether it is a constructor
or has a body, its declared arity, and the kernel it is an alias of; or that
there is no node. These are the uses of `Engine.ifaceNodeOf`.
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
            case Engine.nodeOf at s.env of
                Nothing ->
                    SH.wordW 0 h

                Just (TOpt.Link target) ->
                    if fuel <= 0 then
                        SH.wordW 5 h

                    else
                        kinds (fuel - 1) target (SH.wordW 5 h)

                Just node ->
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


{-| The hash of a global's lambda-set signature, its members by their keys, or
`( 0, 0 )` when it was not inferred. A global with no node counts as not
inferred: its signature is the trivial one, but only the first translation that
asks for it makes it so.
-}
signatureHash : S -> TOpt.Global -> Engine.MonoKeys -> ( ( Int, Int ), Engine.MonoKeys )
signatureHash s g mk0 =
    case Engine.nodeOf g s.env |> Maybe.andThen (\_ -> Engine.globalIdOf g s) |> Maybe.andThen (\id -> Engine.lssSignatureOf id s) of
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


{-| The hash of the arities a kernel's aliases declare, in ascending order
without repeats: none, one, or several when they disagree.
-}
kernelArityHash : String -> Dict String (List Int) -> ( Int, Int )
kernelArityHash k arities =
    let
        distinct : List Int
        distinct =
            Maybe.withDefault [] (Dict.get k arities)
    in
    SH.finishW (List.foldl SH.intW (SH.wordW (List.length distinct) SH.initW) distinct)


{-| The arities that the aliases of each kernel declare, by the kernel's name.
-}
kernelArities : S -> Dict String (List Int)
kernelArities s =
    Dict.foldl
        (\k aliases acc ->
            Dict.insert (Engine.kernelText k) (Dict.keys (Dict.fromList (List.map (\( _, a ) -> ( a, () )) aliases))) acc
        )
        Dict.empty
        s.env.kernelAliasArities


{-| The hash of every custom type's declaration, by the name of its fact.
-}
unionHashes : TypeEnv.GlobalTypeEnv -> Dict String ( Int, Int )
unionHashes env =
    DMap.foldl
        (\home menv acc ->
            Dict.foldl (\n union a -> Dict.insert (Engine.unionFact home n) (unionHash union) a) acc menv.unions
        )
        Dict.empty
        env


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


typeName : ModuleName.Canonical -> String -> String
typeName home name =
    BodyHash.globalName (TOpt.Global home name)



-- ====== FACTS AS THEY ARE NEEDED ======


{-| A program to read facts of: the run's state, its globals and its unions by
name, and the arities its kernel aliases declare.
-}
type alias Reader =
    { s : S
    , byName : Dict String TOpt.Global
    , unions : Dict String ( Int, Int )
    , arities : Dict String (List Int)
    }


{-| Returns the reader of a run whose signatures are all inferred, with an empty
table.
-}
reader : S -> ( Reader, Table )
reader s =
    ( { s = s, byName = globalsByName s, unions = unionHashes s.env.globalTypeEnv, arities = kernelArities s }
    , { facts = Dict.singleton "entry" (SH.finishW (SH.stringW (typeName s.env.currentModule "") SH.initW))
      , defs = Dict.empty
      , aliases = BodyHash.noAliases
      , keys = s.monoKeys
      }
    )


{-| What has been computed so far: the values of the facts met, by name, the
static facts of each definition with their joint hash, and the memos of the
hashes.
-}
type alias Table =
    { facts : Dict String ( Int, Int )
    , defs : Dict String ( List String, ( Int, Int ) )
    , aliases : BodyHash.Aliases
    , keys : Engine.MonoKeys
    }


addGlobal : Reader -> TOpt.Global -> Table -> Table
addGlobal r h t =
    let
        name : String
        name =
            BodyHash.globalName h
    in
    if Dict.member ("sig " ++ name) t.facts then
        t

    else
        case signatureHash r.s h t.keys of
            ( sig, keys ) ->
                { t
                    | keys = keys
                    , facts = t.facts |> Dict.insert ("sig " ++ name) sig |> Dict.insert ("iface " ++ name) (interfaceHash r.s h)
                }


addKernel : Reader -> String -> Table -> Table
addKernel r k t =
    { t | facts = Dict.insert ("karity " ++ k) (kernelArityHash k r.arities) t.facts }


combined : Dict String ( Int, Int ) -> List String -> SH.Wide -> SH.Wide
combined facts names h =
    List.foldl (\n acc -> SH.pairW (Maybe.withDefault ( 0, 0 ) (Dict.get n facts)) (SH.stringW n acc)) h names


{-| Adds the static facts of a definition and their joint hash.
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
        let
            ( def, aliases ) =
                BodyHash.hashDefinition (programOf r.s) [] g t0.aliases

            t1 : Table
            t1 =
                Dict.foldl (\_ h t -> addGlobal r h t) { t0 | aliases = aliases, facts = Dict.insert ("body " ++ name) def.hash t0.facts } def.refs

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


{-| Adds the logged facts `reads` of a spec of `g`, and returns their names as the
rows write them.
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
                case BodyHash.hashDefinition (programOf r.s) targets g t0.aliases of
                    ( def, aliases ) ->
                        ( def.extras, List.foldl (addGlobal r) { t0 | aliases = aliases } targets )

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


{-| Returns the joint hash of a definition's static facts. An accessor has none:
it reads only its key.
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
names and values, or `( 0, 0 )` when there are none.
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


{-| The read sets of a run that has translated its specs and inferred every
signature, for test/scripts/check-read-set.py:

  - `fact <name> <hash>`, every fact some record names;
  - `def <definition> <hash> <names>`, its static facts;
  - `read <global> <filing key> <hash> <names>`, one per spec: the hash of its
    whole read set and the names of its logged facts;
  - `rec <global> <filing key> <record hash> <references>`, one per spec.

A `target` fact is hashed in the numbering of the definition that reads it, so
its name ends with ` in <definition>`.

-}
rows : S -> List String
rows s =
    let
        ( r, table0 ) =
            reader s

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
                    -- An accessor reads only its key.
                    ( ("read\t" ++ start ++ MonoKeys.showKey ( 0, 0 ) ++ "\t") :: rec :: acc, t0 )

        ( specRows, table ) =
            Dict.foldl specRow ( [], table0 ) s.monoKeys.records
    in
    List.map (\( n, h ) -> "fact\t" ++ n ++ "\t" ++ MonoKeys.showKey h) (Dict.toList table.facts)
        ++ List.map (\( n, ( names, h ) ) -> "def\t" ++ n ++ "\t" ++ MonoKeys.showKey h ++ "\t" ++ String.join "," names) (Dict.toList table.defs)
        ++ List.sort specRows
