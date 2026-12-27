module Compiler.Pipeline.StageDump exposing (isOn, Mentioned, items, unions, types, summaries, results)

{-| Writes what the passes after monomorphization read of the program besides the node
they rewrite, so that a script can check a rule about it.

The rule: the final node of a specialization (_spec_), and what code generation reads for
it, are the same in two builds if its monomorphized node is, and nothing that this node
_mentions_ was decided otherwise. It mentions the specs it refers to, the custom types in
its types and the lambda-set members in them, and all that the bodies copied into it
mention. If the rule holds, a build after an edit need not rebuild such a spec.

The rows are written under the value 128 of `test.loopCheck`, to files named after
`test.loopDump`. Their columns are separated by tabs. Specs, types and members are written
as numbers of the build, and rows of their own say what a number stands for in every build.

@docs isOn, Mentioned, items, unions, types, summaries, results

-}

import Array exposing (Array)
import Bytes.Encode as BE
import Compiler.Config as Config
import Compiler.Elm.ModuleName as ModuleName
import Compiler.GenerateMlir.Context as Ctx
import Compiler.GenerateMlir.Slices as Slices
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Compiler.MonoOpt.AbiCloning as AbiCloning
import Compiler.MonoOpt.EraseWrappers as EraseWrappers
import Compiler.MonoOpt.GlobalOptimize as GlobalOptimize
import Compiler.MonoOpt.InlineSimplify as InlineSimplify
import Compiler.MonoOpt.MemberArity as MemberArity
import Compiler.MonoOpt.RepresentationChoice as RepresentationChoice
import Compiler.Monomorphize.Analysis as Analysis
import Compiler.Monomorphize.Contribution as Contribution
import Compiler.Monomorphize.RepresentationMeets as RepresentationMeets
import Dict exposing (Dict)
import Hash
import Kv exposing (Kv)
import Set exposing (Set)


{-| Tells whether the rows are written.
-}
isOn : Config.EcoConfig -> Bool
isOn ecoConfig =
    modBy 2 (ecoConfig.test.loopCheck // 128) == 1 && not (String.isEmpty ecoConfig.test.loopDump)


{-| Returns one row: its kind, then its columns.
-}
row : List String -> String
row =
    String.join "\t"


{-| Returns a hash of the strings, which are first joined by a character that none holds.
-}
digest : List String -> String
digest parts =
    Slices.hashBytes (BE.encode (BE.string (String.join "\u{0001}" parts)))


ints : List Int -> String
ints ns =
    String.join "," (List.map String.fromInt ns)


{-| Applies `f` to each spec that has a node, in order of SpecId.
-}
perSpec : (Int -> Mono.MonoNode -> acc -> acc) -> acc -> Array (Maybe Mono.MonoNode) -> acc
perSpec f acc0 nodes =
    Array.foldl
        (\entry ( specId, acc ) ->
            ( specId + 1
            , case entry of
                Just node ->
                    f specId node acc

                Nothing ->
                    acc
            )
        )
        ( 0, acc0 )
        nodes
        |> Tuple.second



-- ====== WHAT A MONOMORPHIZED NODE MENTIONS ======


{-| The types that the nodes of a graph mention, each at the position that stands for it in the
rows of `items`: the custom types, and the function types that have a lambda set.
-}
type alias Mentioned =
    { customs : List Mono.MonoType
    , arrows : List Mono.MonoType
    }


{-| Returns, for a graph fresh from monomorphization, a row `sym <spec> <symbol>` for each
spec, a row `item <spec> <specs> <types> <members>` with what its node mentions, and a row
`mem <member> <hash>` for each member mentioned. A type is written as its position in
`customs` of the types that are returned too. A member is written as `<member>:<arrow>` for
each function type in whose lambda set it is, by its position in `arrows`, and with -1 where a
closure has it.
-}
items : Mono.MonoGraph -> ( List String, Mentioned )
items (Mono.MonoGraph g) =
    let
        step : Int -> Mono.MonoNode -> Mentions -> Mentions
        step specId node acc0 =
            let
                part : Contribution.Part
                part =
                    Contribution.ofNode node

                customs : List Mono.MonoType
                customs =
                    List.foldl Analysis.collectCustomTypesFromMonoType Analysis.noCustomTypes (part.printed ++ part.customs)
                        |> Mono.layoutMapFoldl (\t _ acc -> t :: acc) []

                ( numbers, types1 ) =
                    List.foldl numberOf ( [], acc0.types ) customs

                ( inTypes, flows ) =
                    Tuple.second (Traverse.mapNodeTypesMaybe visit ( Set.empty, acc0.flows ) node)

                members : Set ( Int, Int )
                members =
                    List.foldl (\c acc -> Set.insert ( c.member, -1 ) acc) inTypes part.closures
            in
            { types = types1
            , flows = flows
            , members = Set.foldl (\( m, _ ) acc -> Set.insert m acc) acc0.members members
            , rows =
                row
                    [ "item"
                    , String.fromInt specId
                    , ints (Set.toList (Set.fromList part.refs))
                    , ints (List.sort numbers)
                    , String.join "," (List.map (\( m, arrow ) -> String.fromInt m ++ ":" ++ String.fromInt arrow) (Set.toList members))
                    ]
                    :: row [ "sym", String.fromInt specId, StableNames.symbolOf g.registry specId ]
                    :: acc0.rows
            }

        visit : Mono.MonoType -> ( Set ( Int, Int ), Flows ) -> ( Maybe Mono.MonoType, ( Set ( Int, Int ), Flows ) )
        visit t ( acc, flows ) =
            case membersOfType t flows of
                ( ms, flows1 ) ->
                    ( Nothing, ( Set.union ms acc, flows1 ) )

        found : Mentions
        found =
            perSpec step { rows = [], types = noNumbers, flows = { memo = Kv.empty, arrows = noNumbers }, members = Set.empty } g.nodes

        memberRow : Int -> String
        memberRow m =
            row
                [ "mem"
                , String.fromInt m
                , Dict.get m g.lssMemberHashes |> Maybe.map String.fromInt |> Maybe.withDefault "-"
                ]
    in
    ( List.map memberRow (Set.toList found.members) ++ List.reverse found.rows
    , { customs = List.reverse found.types.list, arrows = List.reverse found.flows.arrows.list }
    )


{-| Returns, for a graph fresh from monomorphization, a row `union <kind> <hash> <count>` for each
thing that some node adds to what the whole program is decided from, with the number of specs that add
it, and a row `adds <spec> <hash>` of all that a spec adds. An edit that leaves the first rows as they
were leaves those decisions as they were. The kinds are:

  - `custom`, a custom type of a node;
  - `closure`, a closure's member, number of parameters and result;
  - `meet`, two types with different keys that one value is viewed at;
  - `kernel`, a type that a kernel can see;
  - `ctor`, a constructor that is a spec.

Types are compared without their lambda sets.

-}
unions : Mono.MonoGraph -> List String
unions (Mono.MonoGraph g) =
    let
        key : Mono.MonoType -> String
        key =
            Mono.toComparableLayoutType

        facts : Array (Maybe RepresentationChoice.Facts)
        facts =
            Array.map (Maybe.map RepresentationChoice.factsOfNode) g.nodes

        meetKey : RepresentationMeets.Meet -> Maybe ( String, String )
        meetKey m =
            let
                ( ka, kb ) =
                    ( key m.a, key m.b )
            in
            if ka == kb then
                Nothing

            else
                Just
                    ( "meet"
                    , digest
                        [ ka
                        , kb
                        , if m.root then
                            "root"

                          else
                            "in"
                        ]
                    )

        meetsOf : Dict Int (List ( String, String ))
        meetsOf =
            List.foldl (\m acc -> Maybe.withDefault acc (Maybe.map (\k -> add m.spec k acc) (meetKey m)))
                Dict.empty
                (RepresentationMeets.ofFacts False (Array.map (Maybe.map .meets) facts))

        closureKey : Contribution.Closure -> ( String, String )
        closureKey c =
            ( "closure"
            , digest
                [ Dict.get c.member g.lssMemberHashes |> Maybe.map String.fromInt |> Maybe.withDefault "-"
                , String.fromInt c.params
                , key c.result
                ]
            )

        addedBy : Int -> Mono.MonoNode -> Set ( String, String )
        addedBy specId node =
            let
                part : Contribution.Part
                part =
                    Contribution.ofNode node

                ofFacts : RepresentationChoice.Facts -> List ( String, String )
                ofFacts f =
                    List.map (\( _, t ) -> ( "kernel", digest [ key t ] )) f.kernel.roots
                        ++ (case f.ctor of
                                Just ( ModuleName.Canonical _ home, shape, t ) ->
                                    [ ( "ctor", digest (home :: shape.name :: key t :: List.map key shape.fieldTypes) ) ]

                                Nothing ->
                                    []
                           )
            in
            List.map (\t -> ( "custom", digest [ key t ] )) part.customs
                ++ List.map closureKey part.closures
                ++ Maybe.withDefault [] (Dict.get specId meetsOf)
                ++ Maybe.withDefault [] (Maybe.map ofFacts (Array.get specId facts |> Maybe.andThen identity))
                |> Set.fromList

        step : Int -> Mono.MonoNode -> ( List String, Dict ( String, String ) Int ) -> ( List String, Dict ( String, String ) Int )
        step specId node ( rows, counts ) =
            let
                added : Set ( String, String )
                added =
                    addedBy specId node
            in
            ( row [ "adds", String.fromInt specId, digest (List.map (\( kind, k ) -> kind ++ k) (Set.toList added)) ] :: rows
            , Set.foldl (\k -> Dict.update k (\n -> Just (1 + Maybe.withDefault 0 n))) counts added
            )

        ( addRows, all ) =
            perSpec step ( [], Dict.empty ) g.nodes
    in
    List.reverse addRows
        ++ List.map (\( ( kind, k ), n ) -> row [ "union", kind, k, String.fromInt n ]) (Dict.toList all)


{-| What `items` has collected: the rows, newest first, the custom types, the function types,
and the members.
-}
type alias Mentions =
    { rows : List String
    , types : Numbers
    , flows : Flows
    , members : Set Int
    }


{-| Types numbered in the order they were met. `list` has the newest first. Types that differ
only in lambda sets count as one.
-}
type alias Numbers =
    { list : List Mono.MonoType
    , numbers : Mono.LayoutMap Int
    , count : Int
    }


noNumbers : Numbers
noNumbers =
    { list = [], numbers = Mono.layoutMapEmpty, count = 0 }


{-| The function types met that have members, and, for each type looked into, its members, each
with the function type it is in.
-}
type alias Flows =
    { memo : Kv Mono.MonoType (Set ( Int, Int ))
    , arrows : Numbers
    }


{-| Conses the number of a type, a new one if it has none.
-}
numberOf : Mono.MonoType -> ( List Int, Numbers ) -> ( List Int, Numbers )
numberOf t ( ns, acc ) =
    case Mono.layoutMapGet t acc.numbers of
        Just n ->
            ( n :: ns, acc )

        Nothing ->
            ( acc.count :: ns
            , { list = t :: acc.list
              , numbers = Mono.layoutMapInsert t acc.count acc.numbers
              , count = acc.count + 1
              }
            )


{-| Returns the members in the lambda sets of a type, each with the number of the function type
it is in, those of the types in it included.
-}
membersOfType : Mono.MonoType -> Flows -> ( Set ( Int, Int ), Flows )
membersOfType t flows0 =
    let
        children : List (Hash.Hashed Mono.MonoType)
        children =
            case t of
                Mono.MList e ->
                    [ e ]

                Mono.MTuple shape ->
                    Mono.tupleToList shape

                Mono.MRecord fields ->
                    Dict.values fields

                Mono.MCustom _ _ args ->
                    args

                Mono.MFunction _ args result ->
                    result :: args

                _ ->
                    []

        own : List Int
        own =
            case t of
                Mono.MFunction (Mono.LSet ms) _ _ ->
                    ms

                Mono.MFunction (Mono.LPartial ms) _ _ ->
                    ms

                _ ->
                    []
    in
    if List.isEmpty children then
        ( Set.empty, flows0 )

    else
        case Kv.get t flows0.memo of
            Just ms ->
                ( ms, flows0 )

            Nothing ->
                let
                    ( ofOwn, flows1 ) =
                        if List.isEmpty own then
                            ( Set.empty, flows0 )

                        else
                            case numberOf t ( [], flows0.arrows ) of
                                ( ns, arrows ) ->
                                    ( Set.fromList (List.concatMap (\n -> List.map (\m -> ( m, n )) own) ns), { flows0 | arrows = arrows } )

                    ( all, flows2 ) =
                        List.foldl
                            (\c ( acc, flows ) -> Tuple.mapFirst (Set.union acc) (membersOfType (Hash.value c) flows))
                            ( ofOwn, flows1 )
                            children
                in
                ( all, { flows2 | memo = Kv.insert t all flows2.memo } )


{-| Returns the key under which a function type and the specs it can stand for are compared: its
parameters, those of the functions it returns included, and what is returned in the end. A call
is given a spec only if the two agree on these (`AbiCloning.peelStages`).
-}
flatKey : List Mono.MonoType -> Mono.MonoType -> String
flatKey params result =
    case result of
        Mono.MFunction _ more final ->
            flatKey (params ++ List.map Hash.value more) (Hash.value final)

        _ ->
            digest (List.map Mono.toComparableLayoutType (result :: params))



-- ====== WHAT IS DECIDED ON A TYPE ======


{-| Returns a row `type <type> <key> <digest>` for each custom type that `items` gave, and a row
`arrow <arrow> <key>` for each function type, with its `flatKey` after the erasure.
The key is a hash of the type. The digest is of what is known and decided on it: its
constructors, what it is replaced by when wrapper types are erased, and how that is
represented. `before` is the graph that the representation passes were given and `after`
the one they made.
-}
types : Config.EcoConfig -> TypeEnv.GlobalTypeEnv -> Mono.MonoGraph -> Mono.MonoGraph -> Mentioned -> List String
types ecoConfig typeEnv (Mono.MonoGraph before) after mentioned =
    let
        program : RepresentationChoice.Program
        program =
            { ctorShapes = before.ctorShapes, flagsType = before.flagsType, flagsDecoder = before.flagsDecoder }

        facts : Array (Maybe RepresentationChoice.Facts)
        facts =
            Array.map (Maybe.map RepresentationChoice.factsOfNode) before.nodes

        choices : RepresentationChoice.Choices
        choices =
            RepresentationChoice.choose ecoConfig
                typeEnv
                program
                (RepresentationChoice.inputsOf program facts)
                (Array.map (Maybe.andThen .ctor) facts)

        ctx : Ctx.Context
        ctx =
            contextOf after

        shape : Mono.CtorShape -> String
        shape s =
            s.name ++ " " ++ String.fromInt s.tag ++ " " ++ String.join " " (List.map Mono.toComparableLayoutType s.fieldTypes)

        erase : Mono.MonoType -> Mono.MonoType
        erase t =
            if ecoConfig.repr.eraseWrappers then
                EraseWrappers.eraseType choices.plan.erasable t

            else
                t

        arrowRow : Int -> Mono.MonoType -> String
        arrowRow n t =
            row [ "arrow", String.fromInt n, flatKey [] (erase t) ]

        step : Mono.MonoType -> ( Int, List String, Slices.Memo ) -> ( Int, List String, Slices.Memo )
        step t ( n, rows, memo ) =
            let
                ( decided, memo1 ) =
                    Slices.nestedDigest ctx (erase t) memo

                shapes : List String
                shapes =
                    Mono.layoutMapGet t before.ctorShapes |> Maybe.map (List.map shape) |> Maybe.withDefault [ "none" ]
            in
            ( n + 1
            , row [ "type", String.fromInt n, digest [ Mono.toComparableLayoutType t ], digest (decided :: shapes) ] :: rows
            , memo1
            )
    in
    case List.foldl step ( 0, [], Slices.emptyMemo ) mentioned.customs of
        ( _, rows, _ ) ->
            List.reverse rows ++ List.indexedMap arrowRow mentioned.arrows


{-| Returns a context with the registry of a graph, its types and the names its closures would
have if it were the final one, and no other table. Without those names a digest would hold the
number of a closure in this build.
-}
contextOf : Mono.MonoGraph -> Ctx.Context
contextOf (Mono.MonoGraph g) =
    Ctx.initContext g.registry Array.empty g.ctorShapes
        |> Ctx.withReprInfo g.repr
        |> Ctx.withLambdaSymbols (StableNames.lambdaSymbols g.registry g.nodes).symbols



-- ====== WHAT OTHERS SEE OF A SPEC ======


{-| Returns a row `seen <spec> <digest>` for each spec of the graph that the inliner is
given: a hash of what the rewriting of another spec can read of it. That is its body only
if it can be copied.
-}
summaries : Config.InlineConfig -> Mono.MonoGraph -> List String
summaries inlineConfig ((Mono.MonoGraph g) as graph) =
    let
        ctx : Ctx.Context
        ctx =
            contextOf graph

        views : Array (Maybe InlineSimplify.View)
        views =
            InlineSimplify.viewsOf inlineConfig graph

        step : Int -> Mono.MonoNode -> ( List String, Slices.Memo ) -> ( List String, Slices.Memo )
        step specId node ( rows, memo ) =
            case Array.get specId views |> Maybe.andThen identity of
                Nothing ->
                    ( rows, memo )

                Just view ->
                    let
                        ( body, memo1 ) =
                            if view.copied then
                                Slices.nodeDigest ctx node memo

                            else
                                ( "-", memo )
                    in
                    ( row [ "seen", String.fromInt specId, digest [ body, view.rest ] ] :: rows, memo1 )
    in
    perSpec step ( [], Slices.emptyMemo ) g.nodes
        |> Tuple.first
        |> List.reverse


{-| Returns, for the graph that global optimization is given:

  - a row `callee <spec> <digest>` for each spec, of what its callers can read of it;
  - a row `refs <spec> <specs>` for each spec, of the specs its node names, by which the prune
    before this found it;
  - a row `member <member> <digest> <origin>` for each member, of its closures, of the arities
    known for it and of what kind of function it is. The origin names what it stands for, if
    that is a global, an accessor or a kernel function, and how many arguments it holds;
  - a row `origin <origin> <key> <digest>` for each origin of a member and each `flatKey` that a
    spec of that function has, of these specs.

A type counts with how it is represented, since a call that is given a target is given the
types of the target too, and its own spec need not mention them.

-}
results : Mono.MonoGraph -> List String
results ((Mono.MonoGraph g) as graph) =
    let
        ctx : Ctx.Context
        ctx =
            contextOf graph

        names : AbiCloning.PrintNames
        names =
            AbiCloning.stableNames graph

        typesText : List Mono.MonoType -> Slices.Memo -> ( String, Slices.Memo )
        typesText ts memo =
            List.foldl (\t ( acc, m ) -> Tuple.mapFirst (\d -> d :: acc) (Slices.nestedDigest ctx t m)) ( [], memo ) ts
                |> Tuple.mapFirst (String.join " ")

        closureText : AbiCloning.Row -> Slices.Memo -> ( String, Slices.Memo )
        closureText r memo0 =
            let
                ( captures, memo1 ) =
                    typesText r.instance.captureTypes memo0

                ( params, memo2 ) =
                    typesText (r.instance.returnType :: r.instance.paramTypes) memo1

                ( printed, memo3 ) =
                    typesText (List.map Hash.value r.instance.print.types) memo2
            in
            ( digest
                [ Tuple.first r.instance.owner
                , String.fromInt (Tuple.second r.instance.owner)
                , if r.adopted then
                    "adopted"

                  else
                    "own"
                , captures
                , params
                , r.instance.print.text
                , printed
                ]
            , memo3
            )

        step : Int -> Mono.MonoNode -> Results -> Results
        step specId node acc =
            let
                symbol : String
                symbol =
                    StableNames.symbolOf g.registry specId

                signature : Maybe ( List Mono.MonoType, Mono.MonoType )
                signature =
                    AbiCloning.signatureOf node

                ( signatureText, memo1 ) =
                    case signature of
                        Just ( params, result ) ->
                            typesText (result :: params) acc.memo

                        Nothing ->
                            ( "none", acc.memo )

                facts : MemberArity.Facts
                facts =
                    MemberArity.factsOfNode node

                arity : String
                arity =
                    case facts.own of
                        Ok n ->
                            String.fromInt n

                        Err why ->
                            why

                forwards : Maybe AbiCloning.Forwarder
                forwards =
                    AbiCloning.forwarderOf node

                own : String
                own =
                    digest
                        [ symbol
                        , signatureText
                        , GlobalOptimize.calleeText (GlobalOptimize.calleeOf node)
                        , arity
                        , Maybe.withDefault "-" (Maybe.map (\f -> kernelText f.kernel) forwards)
                        ]

                seen : Origin
                seen =
                    { signature = signature, digest = own, arity = arity }

                ( closures, memo2 ) =
                    List.foldl
                        (\r ( dict, m ) -> Tuple.mapFirst (\text -> add r.member text dict) (closureText r m))
                        ( acc.closures, memo1 )
                        (AbiCloning.rowsOfNode names symbol specId node)
            in
            { rows = row [ "callee", String.fromInt specId, own ] :: acc.rows
            , closures = closures
            , arities = List.foldl (\( m, n ) -> add m (String.fromInt n)) acc.arities facts.closures
            , origins =
                (case Array.get specId g.registry.reverseMapping |> Maybe.andThen identity of
                    Just ( Mono.Global home name, _ ) ->
                        add (globalText home name) seen acc.origins

                    Just ( Mono.Accessor field, _ ) ->
                        add ("." ++ field) seen acc.origins

                    Nothing ->
                        acc.origins
                )
                    |> (\origins -> Maybe.withDefault origins (Maybe.map (\f -> add (kernelText f.kernel) seen origins) forwards))
            , memo = memo2
            }

        found : Results
        found =
            perSpec step { rows = [], closures = Dict.empty, arities = Dict.empty, origins = Dict.empty, memo = Slices.emptyMemo } g.nodes

        listed : comparable -> Dict comparable (List a) -> List a
        listed key dict =
            Maybe.withDefault [] (Dict.get key dict)

        -- What a member stands for, how many arguments it holds, and the name `origins` has it under.
        originOf : Int -> ( String, Int, String )
        originOf m =
            case Dict.get m g.lssMemberOrigins of
                Just (Mono.OriginGlobal home name) ->
                    ( "global", 0, globalText home name )

                Just (Mono.OriginCtor home name) ->
                    ( "ctor", 0, globalText home name )

                Just (Mono.OriginPap home name n) ->
                    ( "pap", n, globalText home name )

                Just (Mono.OriginKernel prefix home name) ->
                    ( "kernel", 0, kernelText ( prefix, home, name ) )

                Just (Mono.OriginAccessor field) ->
                    ( "accessor", 0, "." ++ field )

                Nothing ->
                    ( "lambda", 0, "" )

        -- The specs that each origin named by a member can stand for.
        known : Dict ( String, Int ) { arities : List String, byKey : Dict String (List String) }
        known =
            List.foldl
                (\m acc ->
                    case originOf m of
                        ( _, held, name ) ->
                            if Dict.member ( name, held ) acc then
                                acc

                            else
                                Dict.insert ( name, held ) (knownOf held (listed name found.origins)) acc
                )
                Dict.empty
                members

        knownOf : Int -> List Origin -> { arities : List String, byKey : Dict String (List String) }
        knownOf held specs =
            { arities = Set.toList (Set.fromList (List.map .arity specs))
            , byKey =
                List.foldl
                    (\o acc ->
                        case o.signature of
                            Just ( params, result ) ->
                                add (flatKey (List.drop held params) result) o.digest acc

                            Nothing ->
                                acc
                    )
                    Dict.empty
                    specs
            }

        originName : ( String, Int ) -> String
        originName ( name, held ) =
            name ++ "/" ++ String.fromInt held

        memberRow : Int -> String
        memberRow m =
            let
                ( kind, held, name ) =
                    originOf m
            in
            row
                [ "member"
                , String.fromInt m
                , digest
                    (List.sort (listed m found.closures)
                        ++ ("arities" :: Set.toList (Set.fromList (listed m found.arities)))
                        ++ ("origin" :: Maybe.withDefault [] (Maybe.map .arities (Dict.get ( name, held ) known)))
                        ++ [ kind
                           , if Dict.member m g.lssBlockedMembers then
                                "blocked"

                             else
                                "free"
                           ]
                    )
                , originName ( name, held )
                ]

        refsRows : List String
        refsRows =
            Traverse.collectSpecEdges g.nodes
                |> Array.indexedMap (\specId edges -> Maybe.map (\refs -> row [ "refs", String.fromInt specId, ints refs ]) edges)
                |> Array.toList
                |> List.filterMap identity

        originRows : List String
        originRows =
            Dict.foldr
                (\origin k acc ->
                    Dict.foldr (\key digests a -> row [ "origin", originName origin, key, digest (List.sort digests) ] :: a) acc k.byKey
                )
                []
                known

        members : List Int
        members =
            List.foldl Set.insert Set.empty (Dict.keys found.closures ++ Dict.keys found.arities ++ Dict.keys g.lssMemberOrigins)
                |> Set.toList
    in
    List.reverse found.rows ++ refsRows ++ List.map memberRow members ++ originRows


{-| Adds a value to the list under `key`.
-}
add : comparable -> a -> Dict comparable (List a) -> Dict comparable (List a)
add key value dict =
    Dict.insert key (value :: Maybe.withDefault [] (Dict.get key dict)) dict


{-| What `results` collects: its rows, newest first, texts by member, and specs by the global,
accessor or kernel function that they are specs of or only call.
-}
type alias Results =
    { rows : List String
    , closures : Dict Int (List String)
    , arities : Dict Int (List String)
    , origins : Dict String (List Origin)
    , memo : Slices.Memo
    }


{-| A spec that a member can stand for.
-}
type alias Origin =
    { signature : Maybe ( List Mono.MonoType, Mono.MonoType )
    , digest : String
    , arity : String
    }


globalText : ModuleName.Canonical -> String -> String
globalText (ModuleName.Canonical ( author, project ) moduleName) name =
    author ++ "/" ++ project ++ " " ++ moduleName ++ "." ++ name


kernelText : ( String, String, String ) -> String
kernelText ( prefix, home, name ) =
    prefix ++ "." ++ home ++ "." ++ name
