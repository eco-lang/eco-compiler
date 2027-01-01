module Compiler.Facts.Rows exposing
    ( SourceRow, InlineRow, OptimizeRow, ClosuresRow, membersOfClosures, EmitRow
    , GraphRow, LambdaRow, ChainRow, chainOf, factsFrom, Decided
    , MadeRow, madeE, madeD
    , sourceE, inlineE, optimizeE, closuresE, emitE, graphE, chainE, decidedE
    , Said(..), absorbs, answersE
    , sourceD, inlineD, optimizeD, closuresD, emitD, graphD, chainD
    , context, bySymbol
    , homeTypeHash, hashOf, originText, nullableText, taggedText, flag
    )

{-| The rows that a build keeps of each specialization for the next one, and how they are written
and read. There is one row for each step of the compiler that looks at other specializations:

  - `SourceRow` is for the choice of the representations, from the node as the monomorphizer made it.
  - `InlineRow` is for the inliner.
  - `OptimizeRow` and `ClosuresRow` are for global optimization.
  - `EmitRow` is for code generation.

Two more are for what is settled for the whole program in every build: `GraphRow` for the homes of lambdas and for
recursion, and `ChainRow` for the forms in which code generation makes functions.

Each row is a function of the node of the specialization alone, as it is at that step. What a
step settles with the rows of several specializations is made from these rows anew.

A row in memory has the numbers of the build. When it is written, they go: a type, a member of a
lambda set, a specialization and a closure are written as numbers of the row's own, and the lists of the
item (`SpecCodec.Item`) lead from these to stable names. No source position is written, and
lists that are in the order of the build's numbers are sorted by stable names first.


# Rows

@docs SourceRow, InlineRow, OptimizeRow, ClosuresRow, membersOfClosures, EmitRow
@docs GraphRow, LambdaRow, ChainRow, chainOf, factsFrom, Decided
@docs MadeRow, madeE, madeD


# Writing

@docs sourceE, inlineE, optimizeE, closuresE, emitE, graphE, chainE, decidedE


# Reading

@docs Said, absorbs, answersE
@docs sourceD, inlineD, optimizeD, closuresD, emitD, graphD, chainD


# Order

@docs context, bySymbol


# Text

@docs homeTypeHash, hashOf, originText, nullableText, taggedText, flag

-}

import Bytes exposing (Bytes)
import Bytes.Decode as BD
import Compiler.Core.Annotation as A
import Compiler.Core.StableHash as StableHash
import Compiler.Elm.ModuleName as ModuleName
import Compiler.GenerateMlir.ConstThunks as ConstThunks
import Compiler.GenerateMlir.Context as Ctx
import Compiler.GenerateMlir.HashedSpine as HashedSpine
import Compiler.GenerateMlir.ParamSplit as ParamSplit
import Compiler.GenerateMlir.SpecFacts as SpecFacts
import Compiler.GenerateMlir.StructReturn as StructReturn
import Compiler.GenerateMlir.Types as Types
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.MonoOpt.AbiCloning as AbiCloning
import Compiler.MonoOpt.CallStaging as CallStaging
import Compiler.MonoOpt.EraseWrappers as EraseWrappers
import Compiler.MonoOpt.InlineSimplify as InlineSimplify
import Compiler.MonoOpt.Instances as Instances
import Compiler.MonoOpt.KnownCtorCase as KnownCtorCase
import Compiler.MonoOpt.LambdaHome as LambdaHome
import Compiler.MonoOpt.ListTemplate as ListTemplate
import Compiler.Monomorphize.LambdaFacts as LambdaFacts
import Compiler.Monomorphize.RepresentationMeets as RepresentationMeets
import Compiler.Monomorphize.Solver.SpecCodec as Codec exposing (Acc, bool, containerE, exprE, homeE, int, lambdaE, lst, may, memberE, paramE, specE, stampE, str, typeE)
import Dict exposing (Dict)
import Eco.Hash
import Kv
import Set



-- ====== ROWS ======


{-| What the choice of the representations takes from a node: its meets and the constructor it is, and the
type of the specialization as `Mono.HomeType` has it.
-}
type alias SourceRow =
    { meets : RepresentationMeets.NodeFacts
    , ctor : Maybe EraseWrappers.CtorSpec
    , homeType : Maybe Mono.HomeType
    }


{-| What the inliner takes from a node, and the lambdas in it. `calls` are its call edges, `Nothing` when the graph has none
for it.
-}
type alias InlineRow =
    { summary : InlineSimplify.Summary
    , constructor : Maybe KnownCtorCase.KnownCtor
    }


{-| What the choice of the homes of lambdas and the search for recursive functions take from a node: the lambdas it holds, and
the calls it makes, if they are known.
-}
type alias GraphRow =
    { lambdas : List LambdaRow
    , calls : Maybe (List Mono.SpecId)
    }


{-| A lambda with a member that a node holds, whether the key of the member says all that the code of the lambda depends on, and how it gets its
home by what the node says.
-}
type alias LambdaRow =
    { member : Int
    , complete : Bool
    , verdict : LambdaHome.Verdict
    }


{-| What global optimization takes from a node when it works on one that refers to it. `split` says whether the definition is split in
two. `signature` is of the node before calls are stamped, and `own`, its arity, and `callee` are of the node after that.
-}
type alias OptimizeRow =
    { split : Bool
    , signature : Maybe AbiCloning.Signature
    , own : Result String Int
    , callee : CallStaging.Callee
    }


{-| What global optimization takes from the closures in a node when it asks for a member of a lambda set. `instances` are of the node
before calls are stamped, and `closures` of that after it. `stamp` is what the node itself was stamped with.
-}
type alias ClosuresRow =
    { instances : Instances.Facts
    , closures : List ( Int, Int )
    , stamp : Maybe Mono.CallbackStamp
    }


{-| What code generation takes from a node, but for its `ChainRow`. `body` is there when another function may copy it, if this
one is not recursive, and `thunkBody` when it may be a constant thunk.
-}
type alias EmitRow =
    { signature : Ctx.FuncSignature
    , constructor : Maybe SpecFacts.Constructor
    , copyable : Bool
    , thunkBody : Maybe Mono.MonoExpr
    , body : Maybe ( List ( String, Mono.MonoType ), Mono.MonoExpr )
    }


{-| What the registry says of a specialization that a step after the monomorphizer made: its symbol, its global and its type, and the module
that its code belongs to, if that is not the one of the global. A build that makes only a part of the program gives such a specialization of the
other parts its place with this.
-}
type alias MadeRow =
    { symbol : String
    , global : Mono.Global
    , tipe : Mono.MonoType
    , unit : Maybe ModuleName.Canonical
    }


{-| Adds a `MadeRow`.
-}
madeE : Codec.Ctx -> MadeRow -> Acc -> Acc
madeE ctx row acc =
    (case row.global of
        Mono.Global home name ->
            acc |> int 0 |> homeE home |> str name

        Mono.Accessor field ->
            acc |> int 1 |> str field
    )
        |> str row.symbol
        |> typeE ctx row.tipe
        |> may homeE row.unit


{-| Reads a `MadeRow`.
-}
madeD : Codec.Env -> BD.Decoder MadeRow
madeD env =
    BD.succeed (\global symbol tipe unit -> { symbol = symbol, global = global, tipe = tipe, unit = unit })
        |> ap
            (tagged env
                [ ( 0, BD.map2 Mono.Global (Codec.homeD env) (Codec.strD env) )
                , ( 1, BD.map Mono.Accessor (Codec.strD env) )
                ]
            )
        |> ap (Codec.strD env)
        |> ap (Codec.typeD env)
        |> ap (Codec.mayD (Codec.homeD env))


{-| What decides, with the rows of all other nodes, in which form code generation makes the function of a node. The search
for the largest or smallest solution begins anew in each build, so it needs these rows of the whole program.

A constructor has a row that says which it is, as the search asks for that. `stamp` is what a `List` function was stamped with.
The last two are in the `EmitRow` and the `ClosuresRow` too, but those are in the parts, and these are read for the whole program.

-}
type alias ChainRow =
    { constructor : Maybe SpecFacts.Constructor
    , stamp : Maybe Mono.CallbackStamp
    , structReturn : Maybe StructReturn.Row
    , paramSplit : Maybe ParamSplit.Row
    , thunk : Maybe (List ConstThunks.Ask)
    , hashed : Maybe HashedSpine.Row
    , listTemplate : Maybe ListTemplate.Row
    }


{-| Returns the chain row that is in the facts of a node, or `Nothing` when it says nothing.

Every function has a row for `List` templates. It matters only for one that a template is made of, which
`isTemplate` tells of the node, and for one that hands on a function that it is given.

-}
chainOf : { isTemplate : Bool, stamp : Maybe Mono.CallbackStamp } -> SpecFacts.Facts -> Maybe ChainRow
chainOf { isTemplate, stamp } facts =
    let
        stamped : Maybe Mono.CallbackStamp
        stamped =
            if isTemplate then
                stamp

            else
                Nothing

        listTemplate : Maybe ListTemplate.Row
        listTemplate =
            case facts.listTemplate of
                Just row ->
                    if isTemplate || List.any (List.isEmpty >> not) row.hints then
                        facts.listTemplate

                    else
                        Nothing

                Nothing ->
                    Nothing
    in
    case ( ( facts.structReturn, facts.paramSplit, facts.constructor ), ( facts.thunk, facts.hashed, listTemplate ) ) of
        ( ( Nothing, Nothing, Nothing ), ( Nothing, Nothing, Nothing ) ) ->
            Nothing

        _ ->
            Just
                { constructor = facts.constructor
                , stamp = stamped
                , structReturn = facts.structReturn
                , paramSplit = facts.paramSplit
                , thunk = Maybe.map .asks facts.thunk
                , hashed = facts.hashed
                , listTemplate = listTemplate
                }


{-| What code generation decided for a specialization with the help of others: whether it has a `$sret` worker, which of its parameters
a `$psplit` worker splits, whether it is a constant thunk, the template of its `$hashed` worker, and the op it becomes as a `List` function.
-}
type alias Decided =
    { structReturn : Bool
    , paramSplit : List Bool
    , thunk : Bool
    , hashed : Maybe HashedSpine.Template
    , listTemplate : Maybe ListTemplate.Info
    }


{-| Adds what was decided. It is never read again, only compared by its hash.
-}
decidedE : Codec.Ctx -> Decided -> Acc -> Acc
decidedE ctx decided acc =
    acc
        |> bool decided.structReturn
        |> lst bool decided.paramSplit
        |> bool decided.thunk
        |> may (templateE ctx) decided.hashed
        |> may
            (\info a ->
                a |> str (ListTemplate.opName info.op) |> int info.elemKind |> int info.resultKind |> may (stampE ctx) info.callee
            )
            decided.listTemplate


{-| Returns the facts that two rows were made from, given the closures of the node. A thunk needs both rows.
-}
factsFrom : EmitRow -> Maybe ChainRow -> List ( Int, Maybe Int ) -> SpecFacts.Facts
factsFrom row chain closures =
    { signature = row.signature
    , constructor = row.constructor
    , structReturn = Maybe.andThen .structReturn chain
    , paramSplit = Maybe.andThen .paramSplit chain
    , thunk = Maybe.map2 (\asks body -> { asks = asks, body = body }) (Maybe.andThen .thunk chain) row.thunkBody
    , hashed = Maybe.andThen .hashed chain
    , listTemplate = Maybe.andThen .listTemplate chain
    , closures = closures
    , copyable = row.copyable
    }



-- ====== ORDER ======


{-| Returns what the encoders read of the program: its registry, and the hashes of its lambda-set members, which only the graph of the
monomorphizer has.
-}
context : Dict Int Int -> Mono.SpecializationRegistry -> Codec.Ctx
context memberHashes registry =
    { reg = registry, sources = Kv.empty, classes = Dict.empty, memberHashes = Just memberHashes }


{-| Sorts by the symbols of specializations.
-}
bySymbol : Codec.Ctx -> (a -> Mono.SpecId) -> List a -> List a
bySymbol ctx specOf items =
    case items of
        [] ->
            []

        [ _ ] ->
            items

        _ ->
            List.sortBy (\item -> StableNames.symbolOf ctx.reg (specOf item)) items


byMember : Codec.Ctx -> (a -> Int) -> List a -> List a
byMember ctx memberOf items =
    case items of
        [] ->
            []

        [ _ ] ->
            items

        _ ->
            List.sortBy
                (\item -> Maybe.withDefault -1 (Maybe.andThen (Dict.get (memberOf item)) ctx.memberHashes))
                items


{-| Returns a hash of bytes, as text.
-}
hashOf : Bytes -> String
hashOf =
    Eco.Hash.bytes128


{-| Returns in words what a member of a lambda set stands for that is no lambda.
-}
originText : Mono.MemberOrigin -> String
originText origin =
    let
        inModule : ModuleName.Canonical -> List String
        inModule (ModuleName.Canonical ( author, project ) moduleName) =
            [ author, project, moduleName ]
    in
    String.join " "
        (case origin of
            Mono.OriginGlobal home name ->
                "global" :: inModule home ++ [ name ]

            Mono.OriginKernel prefix home name ->
                [ "kernel", prefix, home, name ]

            Mono.OriginCtor home name ->
                "constructor" :: inModule home ++ [ name ]

            Mono.OriginAccessor name ->
                [ "accessor", name ]

            Mono.OriginPap home name held fixed ->
                "partial" :: inModule home ++ [ name, String.fromInt held, flag fixed ]
        )


{-| Returns the form of a nullable type in words.
-}
nullableText : Mono.NullableInfo -> String
nullableText form =
    String.join " " [ form.nullCtor, form.valueCtor, String.fromInt form.nullWord.index, flag form.nullWord.nullCons, flag form.nullFirst ]


{-| Returns the form of a tagged union in words.
-}
taggedText : List ( String, Mono.TagForm ) -> String
taggedText form =
    String.join " "
        (List.map
            (\( name, tag ) ->
                case tag of
                    Mono.TagNullary ->
                        name ++ " nullary"

                    Mono.TagBare ->
                        name ++ " bare"

                    Mono.TagBoxed ->
                        name ++ " boxed"
            )
            form
        )


{-| Returns `1` or `0`.
-}
flag : Bool -> String
flag b =
    if b then
        "1"

    else
        "0"



-- ====== THE SOURCE ======


{-| Adds a `SourceRow`.
-}
sourceE : Codec.Ctx -> SourceRow -> Acc -> Acc
sourceE ctx row acc =
    acc
        |> typeE ctx (Tuple.first row.meets.nodeType)
        |> viaE (Tuple.second row.meets.nodeType)
        |> lst (\( specId, t ) a -> a |> specE specId |> typeE ctx t) row.meets.uses
        |> lst (meetE ctx) row.meets.meets
        |> may (ctorSpecE ctx) row.ctor
        |> may homeTypeE row.homeType


{-| Reads a `SourceRow`.
-}
sourceD : Codec.Env -> BD.Decoder SourceRow
sourceD env =
    BD.succeed (\t via uses meets ctor homeType -> { meets = { nodeType = ( t, via ), uses = uses, meets = meets }, ctor = ctor, homeType = homeType })
        |> ap (Codec.typeD env)
        |> ap (viaD env)
        |> ap (Codec.listD (BD.map2 Tuple.pair (Codec.specD env) (Codec.typeD env)))
        |> ap (Codec.listD (meetD env))
        |> ap (Codec.mayD (ctorSpecD env))
        |> ap (Codec.mayD (homeTypeD env))


viaE : RepresentationMeets.Via -> Acc -> Acc
viaE via acc =
    case via of
        RepresentationMeets.ViaOther ->
            int 0 acc

        RepresentationMeets.ViaKernelAlias home name ->
            acc |> int 1 |> str home |> str name


viaD : Codec.Env -> BD.Decoder RepresentationMeets.Via
viaD env =
    tagged env
        [ ( 0, BD.succeed RepresentationMeets.ViaOther )
        , ( 1, BD.map2 RepresentationMeets.ViaKernelAlias (Codec.strD env) (Codec.strD env) )
        ]


meetE : Codec.Ctx -> RepresentationMeets.Meet -> Acc -> Acc
meetE ctx meet acc =
    acc |> typeE ctx meet.a |> typeE ctx meet.b |> bool meet.root |> str meet.site |> viaE meet.via


{-| Reads a meet. Its `spec` is set by `RepresentationMeets.ofFacts`.
-}
meetD : Codec.Env -> BD.Decoder RepresentationMeets.Meet
meetD env =
    BD.succeed (\a b root site via -> { a = a, b = b, root = root, spec = -1, site = site, via = via })
        |> ap (Codec.typeD env)
        |> ap (Codec.typeD env)
        |> ap Codec.boolD
        |> ap (Codec.strD env)
        |> ap (viaD env)


ctorSpecE : Codec.Ctx -> EraseWrappers.CtorSpec -> Acc -> Acc
ctorSpecE ctx ( home, shape, t ) acc =
    acc |> homeE home |> shapeE ctx shape |> typeE ctx t


ctorSpecD : Codec.Env -> BD.Decoder EraseWrappers.CtorSpec
ctorSpecD env =
    BD.map3 (\home shape t -> ( home, shape, t )) (Codec.homeD env) (shapeD env) (Codec.typeD env)


shapeE : Codec.Ctx -> Mono.CtorShape -> Acc -> Acc
shapeE ctx shape acc =
    acc |> str shape.name |> int shape.tag |> lst (typeE ctx) shape.fieldTypes


shapeD : Codec.Env -> BD.Decoder Mono.CtorShape
shapeD env =
    BD.map3 (\name tag fieldTypes -> { name = name, tag = tag, fieldTypes = fieldTypes })
        (Codec.strD env)
        (Codec.intD env)
        (Codec.listD (Codec.typeD env))


{-| Adds a home type. The type variables of a part are only compared with those of the other parts, so they are numbered
from 0 in the order they are met.
-}
homeTypeE : Mono.HomeType -> Acc -> Acc
homeTypeE homeType acc =
    case homeType of
        Mono.Unfixed ->
            int 0 acc

        Mono.Parts parts ->
            acc |> int 1 |> lst (\part a -> a |> bool part.arrow |> bool part.declaredArrow |> lst int part.vars) (LambdaFacts.renumbered parts)


{-| Adds the hash of a home type.
-}
homeTypeHash : Mono.HomeType -> StableHash.Wide -> StableHash.Wide
homeTypeHash homeType h0 =
    case homeType of
        Mono.Unfixed ->
            StableHash.intW -1 h0

        Mono.Parts parts ->
            List.foldl
                (\part h ->
                    List.foldl StableHash.intW (h |> StableHash.stringW (flag part.arrow ++ flag part.declaredArrow) |> StableHash.intW (List.length part.vars)) part.vars
                )
                (StableHash.intW (List.length parts) h0)
                (LambdaFacts.renumbered parts)


homeTypeD : Codec.Env -> BD.Decoder Mono.HomeType
homeTypeD env =
    tagged env
        [ ( 0, BD.succeed Mono.Unfixed )
        , ( 1
          , Codec.listD
                (BD.map3 (\arrow declaredArrow vars -> { arrow = arrow, declaredArrow = declaredArrow, vars = Set.fromList vars })
                    Codec.boolD
                    Codec.boolD
                    (Codec.listD (Codec.intD env))
                )
                |> BD.map Mono.Parts
          )
        ]


-- ====== THE INLINER ======


{-| Adds an `InlineRow`.
-}
inlineE : Codec.Ctx -> InlineRow -> Acc -> Acc
inlineE ctx row acc =
    acc
        |> may (inlineBodyE ctx) row.summary.inline
        |> arityE row.summary.arity
        |> may (loopifyE ctx) row.summary.loopify
        |> may (\known a -> a |> str known.name |> int known.arity) row.constructor


{-| Reads an `InlineRow`.
-}
inlineD : Codec.Env -> BD.Decoder InlineRow
inlineD env =
    BD.succeed (\inline arity loopify constructor -> { summary = { inline = inline, arity = arity, loopify = loopify }, constructor = constructor })
        |> ap (Codec.mayD (inlineBodyD env))
        |> ap (arityD env)
        |> ap (Codec.mayD (loopifyD env))
        |> ap (Codec.mayD (BD.map2 (\name arity -> { name = name, arity = arity }) (Codec.strD env) (Codec.intD env)))


{-| Adds a `GraphRow`.
-}
graphE : Codec.Ctx -> GraphRow -> Acc -> Acc
graphE ctx row acc =
    acc
        |> lst (lambdaRowE ctx) (byMember ctx .member row.lambdas)
        |> may (\calls -> lst specE (bySymbol ctx identity calls)) row.calls


lambdaRowE : Codec.Ctx -> LambdaRow -> Acc -> Acc
lambdaRowE ctx lambda acc =
    acc |> memberE ctx lambda.member |> bool lambda.complete |> verdictE lambda.verdict


{-| Reads a `GraphRow`.
-}
graphD : Codec.Env -> BD.Decoder GraphRow
graphD env =
    BD.map2 GraphRow
        (Codec.listD (BD.map3 LambdaRow (Codec.memberD env) Codec.boolD (verdictD env)))
        (Codec.mayD (Codec.listD (Codec.specD env)))


inlineBodyE : Codec.Ctx -> InlineSimplify.InlineBody -> Acc -> Acc
inlineBodyE ctx inline acc =
    acc |> lst (paramE ctx) inline.params |> exprE ctx inline.body |> may (memberE ctx) inline.member |> int inline.cost |> bool inline.hofAdmitted


inlineBodyD : Codec.Env -> BD.Decoder InlineSimplify.InlineBody
inlineBodyD env =
    BD.succeed (\params body member cost hofAdmitted -> { params = params, body = body, member = member, cost = cost, hofAdmitted = hofAdmitted })
        |> ap (Codec.listD (Codec.paramD env))
        |> ap (Codec.exprD env)
        |> ap (Codec.mayD (Codec.memberD env))
        |> ap (Codec.intD env)
        |> ap Codec.boolD


arityE : InlineSimplify.Arity -> Acc -> Acc
arityE arity acc =
    case arity of
        InlineSimplify.UnknownArity ->
            int 0 acc

        InlineSimplify.Takes n ->
            acc |> int 1 |> int n

        InlineSimplify.AliasOf specId ->
            acc |> int 2 |> specE specId


arityD : Codec.Env -> BD.Decoder InlineSimplify.Arity
arityD env =
    tagged env
        [ ( 0, BD.succeed InlineSimplify.UnknownArity )
        , ( 1, BD.map InlineSimplify.Takes (Codec.intD env) )
        , ( 2, BD.map InlineSimplify.AliasOf (Codec.specD env) )
        ]


loopifyE : Codec.Ctx -> InlineSimplify.LoopifyInfo -> Acc -> Acc
loopifyE ctx info acc =
    acc |> lst (paramE ctx) info.params |> exprE ctx info.body |> lst (\( i, n ) a -> a |> int i |> int n) (Dict.toList info.flatParams)


loopifyD : Codec.Env -> BD.Decoder InlineSimplify.LoopifyInfo
loopifyD env =
    BD.map3 (\params body flatParams -> { params = params, body = body, flatParams = Dict.fromList flatParams })
        (Codec.listD (Codec.paramD env))
        (Codec.exprD env)
        (Codec.listD (BD.map2 Tuple.pair (Codec.intD env) (Codec.intD env)))


verdictE : LambdaHome.Verdict -> Acc -> Acc
verdictE verdict =
    int
        (case verdict of
            LambdaHome.Proven ->
                1

            LambdaHome.Standard ->
                2

            LambdaHome.Without ->
                3
        )


verdictD : Codec.Env -> BD.Decoder LambdaHome.Verdict
verdictD env =
    tagged env
        [ ( 1, BD.succeed LambdaHome.Proven )
        , ( 2, BD.succeed LambdaHome.Standard )
        , ( 3, BD.succeed LambdaHome.Without )
        ]



-- ====== GLOBAL OPTIMIZATION ======


{-| Adds an `OptimizeRow`.
-}
optimizeE : Codec.Ctx -> OptimizeRow -> Acc -> Acc
optimizeE ctx row acc =
    acc
        |> bool row.split
        |> may (\( params, result ) a -> a |> lst (typeE ctx) params |> typeE ctx result) row.signature
        |> resultE row.own
        |> calleeE row.callee


{-| Reads an `OptimizeRow`.
-}
optimizeD : Codec.Env -> BD.Decoder OptimizeRow
optimizeD env =
    BD.map4 OptimizeRow
        Codec.boolD
        (Codec.mayD (BD.map2 Tuple.pair (Codec.listD (Codec.typeD env)) (Codec.typeD env)))
        (resultD env)
        (calleeD env)


{-| Returns the members of lambda sets that a row says something of, each once and in order. What the whole program says of such a member is made
from the rows of all specializations that hold it.
-}
membersOfClosures : ClosuresRow -> List Int
membersOfClosures row =
    List.map Tuple.first row.instances.homed
        ++ List.map .member row.instances.copies
        ++ List.map Tuple.first row.instances.adopted
        ++ List.map Tuple.first row.closures
        |> Set.fromList
        |> Set.toList


{-| Adds a `ClosuresRow`.
-}
closuresE : Codec.Ctx -> ClosuresRow -> Acc -> Acc
closuresE ctx row acc =
    acc
        |> lst (homedE ctx) (byMember ctx Tuple.first row.instances.homed)
        |> lst (copyE ctx) row.instances.copies
        |> lst (adoptedE ctx) row.instances.adopted
        |> lst (memberArityE ctx) row.closures
        |> may (stampE ctx) row.stamp


homedE : Codec.Ctx -> ( Int, Dict String (List Instances.LayoutGroup) ) -> Acc -> Acc
homedE ctx ( member, buckets ) acc =
    acc |> memberE ctx member |> lst (\( key, groups ) b -> b |> str key |> lst (groupE ctx) groups) (Dict.toList buckets)


adoptedE : Codec.Ctx -> ( Int, Mono.LambdaId ) -> Acc -> Acc
adoptedE ctx ( member, lambdaId ) acc =
    acc |> memberE ctx member |> lambdaE lambdaId


memberArityE : Codec.Ctx -> ( Int, Int ) -> Acc -> Acc
memberArityE ctx ( member, n ) acc =
    acc |> memberE ctx member |> int n


{-| What an entry of a row says of a member of a lambda set, as far as the program as a whole reads it. Of three kinds of entry the tables of the whole
program keep less than who says it and how often:

  - `Carried n`: a closure with `n` parameters carries the member. The table of the arities has the set of these numbers for each member
    (`Compiler.MonoOpt.MemberArityRun.byMemberAndGlobal`).
  - `CopiedHomeless`: the member has a closure in this specialization and has no home in the program. Its entry in the index of the instances is then the
    empty one, however many such closures there are and whatever their types (`Compiler.MonoOpt.AbiCloningRun.indexFrom`).
  - `Held complete verdict`: the specialization holds the lambda of the member, with a key that says all or not, and says this of how the lambda gets
    its home. The verdict of a member is the most cautious one that any holder has, and with `LambdaHome.Without` the member has no home whoever else
    holds it (`Compiler.MonoOpt.LambdaHomeRun.addHolder`, `addHome`). The key of a member says all when it does so in every holder
    (`Compiler.Monomorphize.LambdaFacts.markCompleteWith`).

`Whole` is any other entry: the tables read all of it.

-}
type Said
    = Carried Int
    | CopiedHomeless
    | Held Bool LambdaHome.Verdict
    | Whole


{-| Tells whether the tables of the whole program say the same of a member with and without an entry `other`, in a program in which a specialization
has the entry `has` of that member: one more closure with a number of parameters that is in the set already, one more closure of a member that is known
to have no home, and one more holder, with any verdict, of a lambda that has no home because of another holder. For the last, the key of the member must
also say all as often as before: the other holder's key says all, or the key of the one that is there does not.

It never holds for `Whole`.

-}
absorbs : Said -> Said -> Bool
absorbs has other =
    case ( has, other ) of
        ( Carried a, Carried b ) ->
            a == b

        ( CopiedHomeless, CopiedHomeless ) ->
            True

        ( Held complete LambdaHome.Without, Held alsoComplete _ ) ->
            alsoComplete || not complete

        _ ->
            False


{-| Returns the entries of the two rows that say something of a member of a lambda set, each with the member, what it is to the program as a whole, and
written on its own.
-}
answersE : Codec.Ctx -> Maybe ClosuresRow -> Maybe GraphRow -> List ( Int, Said, Acc -> Acc )
answersE ctx maybeClosures maybeGraph =
    let
        entries : (a -> Int) -> (a -> Said) -> Int -> (a -> Acc -> Acc) -> List a -> List ( Int, Said, Acc -> Acc )
        entries memberOf saidOf kind write =
            List.map (\item -> ( memberOf item, saidOf item, int kind >> write item ))

        whole : a -> Said
        whole _ =
            Whole
    in
    (case maybeClosures of
        Just row ->
            entries Tuple.first whole 0 (homedE ctx) row.instances.homed
                ++ entries .member
                    (\copy ->
                        if copy.homeless then
                            CopiedHomeless

                        else
                            Whole
                    )
                    1
                    (copyE ctx)
                    row.instances.copies
                ++ entries Tuple.first whole 2 (adoptedE ctx) row.instances.adopted
                ++ entries Tuple.first (Tuple.second >> Carried) 3 (memberArityE ctx) row.closures

        Nothing ->
            []
    )
        ++ (case maybeGraph of
                Just row ->
                    entries .member (\lambda -> Held lambda.complete lambda.verdict) 4 (lambdaRowE ctx) row.lambdas

                Nothing ->
                    []
           )


{-| Reads a `ClosuresRow`.
-}
closuresD : Codec.Env -> BD.Decoder ClosuresRow
closuresD env =
    BD.map5 (\homed copies adopted closures stamp -> { instances = { homed = homed, copies = copies, adopted = adopted }, closures = closures, stamp = stamp })
        (Codec.listD (BD.map2 Tuple.pair (Codec.memberD env) (BD.map Dict.fromList (Codec.listD (BD.map2 Tuple.pair (Codec.strD env) (Codec.listD (groupD env)))))))
        (Codec.listD (copyD env))
        (Codec.listD (BD.map2 Tuple.pair (Codec.memberD env) (Codec.lambdaD env)))
        (Codec.listD (BD.map2 Tuple.pair (Codec.memberD env) (Codec.intD env)))
        (Codec.mayD (Codec.stampD env))


{-| Adds a layout group. What its fingerprints were made for is settled within the node, so that they are not
written.
-}
groupE : Codec.Ctx -> Instances.LayoutGroup -> Acc -> Acc
groupE ctx group acc =
    acc
        |> lambdaE group.rep.lambdaId
        |> lst (typeE ctx) group.rep.captureTypes
        |> lst str group.rep.captureNames
        |> lst (typeE ctx) group.rep.paramTypes
        |> typeE ctx group.rep.returnType
        |> may specE group.rep.topLevelSpec
        |> int group.paramCount
        |> bool group.unanimous
        |> bool group.charFree
        |> bool group.multi
        |> bool group.fpUnanimous
        |> int group.count


groupD : Codec.Env -> BD.Decoder Instances.LayoutGroup
groupD env =
    BD.succeed
        (\lambdaId captureTypes captureNames paramTypes returnType topLevelSpec paramCount unanimous charFree multi fpUnanimous count ->
            { rep =
                { lambdaId = lambdaId
                , captureTypes = captureTypes
                , captureNames = captureNames
                , paramTypes = paramTypes
                , returnType = returnType
                , print = \() -> Reads.known { text = "", types = [] }
                , topLevelSpec = topLevelSpec
                }
            , paramCount = paramCount
            , unanimous = unanimous
            , charFree = charFree
            , multi = multi
            , fpUnanimous = fpUnanimous
            , repPrint = Nothing
            , count = count
            }
        )
        |> ap (Codec.lambdaD env)
        |> ap (Codec.listD (Codec.typeD env))
        |> ap (Codec.listD (Codec.strD env))
        |> ap (Codec.listD (Codec.typeD env))
        |> ap (Codec.typeD env)
        |> ap (Codec.mayD (Codec.specD env))
        |> ap (Codec.intD env)
        |> ap Codec.boolD
        |> ap Codec.boolD
        |> ap Codec.boolD
        |> ap Codec.boolD
        |> ap (Codec.intD env)


copyE : Codec.Ctx -> Instances.Copy -> Acc -> Acc
copyE ctx copy acc =
    acc
        |> memberE ctx copy.member
        |> bool copy.homeless
        |> lst (typeE ctx) copy.params
        |> typeE ctx copy.result
        |> lst (\( name, t ) a -> a |> may str name |> typeE ctx t) copy.captures


copyD : Codec.Env -> BD.Decoder Instances.Copy
copyD env =
    BD.succeed (\member homeless params result captures -> { member = member, homeless = homeless, params = params, result = result, captures = captures })
        |> ap (Codec.memberD env)
        |> ap Codec.boolD
        |> ap (Codec.listD (Codec.typeD env))
        |> ap (Codec.typeD env)
        |> ap (Codec.listD (BD.map2 Tuple.pair (Codec.mayD (Codec.strD env)) (Codec.typeD env)))


resultE : Result String Int -> Acc -> Acc
resultE result acc =
    case result of
        Ok n ->
            acc |> int 1 |> int n

        Err why ->
            acc |> int 0 |> str why


resultD : Codec.Env -> BD.Decoder (Result String Int)
resultD env =
    tagged env
        [ ( 0, BD.map Err (Codec.strD env) )
        , ( 1, BD.map Ok (Codec.intD env) )
        ]


calleeE : CallStaging.Callee -> Acc -> Acc
calleeE callee acc =
    acc
        |> int
            (case callee.model of
                Mono.FlattenedExternal ->
                    1

                Mono.StageCurried ->
                    2
            )
        |> may int callee.rootArity
        |> may (lst int) callee.bodyArities


calleeD : Codec.Env -> BD.Decoder CallStaging.Callee
calleeD env =
    BD.map3 (\model rootArity bodyArities -> { model = model, rootArity = rootArity, bodyArities = bodyArities })
        (tagged env [ ( 1, BD.succeed Mono.FlattenedExternal ), ( 2, BD.succeed Mono.StageCurried ) ])
        (Codec.mayD (Codec.intD env))
        (Codec.mayD (Codec.listD (Codec.intD env)))



-- ====== CODE GENERATION ======


{-| Adds an `EmitRow`.
-}
emitE : Codec.Ctx -> EmitRow -> Acc -> Acc
emitE ctx row acc =
    acc
        |> lst (typeE ctx) row.signature.paramTypes
        |> typeE ctx row.signature.returnType
        |> bool row.signature.evaluatorBoxesAll
        |> may (constructorE ctx) row.constructor
        |> bool row.copyable
        |> may (exprE ctx) row.thunkBody
        |> may (\( params, expr ) a -> a |> lst (paramE ctx) params |> exprE ctx expr) row.body


{-| Reads an `EmitRow`.
-}
emitD : Codec.Env -> BD.Decoder EmitRow
emitD env =
    BD.succeed
        (\paramTypes returnType evaluatorBoxesAll constructor copyable thunkBody body ->
            { signature = { paramTypes = paramTypes, returnType = returnType, evaluatorBoxesAll = evaluatorBoxesAll }
            , constructor = constructor
            , copyable = copyable
            , thunkBody = thunkBody
            , body = body
            }
        )
        |> ap (Codec.listD (Codec.typeD env))
        |> ap (Codec.typeD env)
        |> ap Codec.boolD
        |> ap (Codec.mayD (constructorD env))
        |> ap Codec.boolD
        |> ap (Codec.mayD (Codec.exprD env))
        |> ap (Codec.mayD (BD.map2 Tuple.pair (Codec.listD (Codec.paramD env)) (Codec.exprD env)))


{-| Adds a `ChainRow`.
-}
chainE : Codec.Ctx -> ChainRow -> Acc -> Acc
chainE ctx row acc =
    acc
        |> may (constructorE ctx) row.constructor
        |> may (stampE ctx) row.stamp
        |> may (structReturnE ctx) row.structReturn
        |> may (lst (may (splitParamE ctx))) row.paramSplit
        |> may (lst (askE ctx)) row.thunk
        |> may (hashedE ctx) row.hashed
        |> may (listTemplateE ctx) row.listTemplate


{-| Reads a `ChainRow`.
-}
chainD : Codec.Env -> BD.Decoder ChainRow
chainD env =
    BD.succeed ChainRow
        |> ap (Codec.mayD (constructorD env))
        |> ap (Codec.mayD (Codec.stampD env))
        |> ap (Codec.mayD (structReturnD env))
        |> ap (Codec.mayD (Codec.listD (Codec.mayD (splitParamD env))))
        |> ap (Codec.mayD (Codec.listD (askD env)))
        |> ap (Codec.mayD (hashedD env))
        |> ap (Codec.mayD (listTemplateD env))


constructorE : Codec.Ctx -> SpecFacts.Constructor -> Acc -> Acc
constructorE ctx constructor acc =
    case constructor of
        SpecFacts.Ctor home shape t ->
            acc |> int 1 |> ctorSpecE ctx ( home, shape, t )

        SpecFacts.Enum tag ->
            acc |> int 2 |> int tag


constructorD : Codec.Env -> BD.Decoder SpecFacts.Constructor
constructorD env =
    tagged env
        [ ( 1, BD.map (\( home, shape, t ) -> SpecFacts.Ctor home shape t) (ctorSpecD env) )
        , ( 2, BD.map SpecFacts.Enum (Codec.intD env) )
        ]


tupleE : Codec.Ctx -> Mono.TupleShape Mono.MonoType -> Acc -> Acc
tupleE ctx shape =
    lst (typeE ctx) (Mono.tupleToList shape)


tupleD : Codec.Env -> BD.Decoder (Mono.TupleShape Mono.MonoType)
tupleD env =
    Codec.listD (Codec.typeD env)
        |> BD.andThen
            (\types ->
                case types of
                    [ a, b ] ->
                        BD.succeed (Mono.T2 a b)

                    [ a, b, c ] ->
                        BD.succeed (Mono.T3 a b c)

                    _ ->
                        BD.fail
            )


{-| Adds the row for a `$sret` worker. The layout of the result follows from the types of its parts.
-}
structReturnE : Codec.Ctx -> StructReturn.Row -> Acc -> Acc
structReturnE ctx row acc =
    let
        leaves : Maybe (List StructReturn.LeafCall)
        leaves =
            case row.spine of
                StructReturn.Unfit ->
                    Nothing

                StructReturn.Fit calls ->
                    Just calls
    in
    acc
        |> bool row.tailFunc
        |> tupleE ctx (Mono.tupleMap Tuple.first row.info.layout.elements)
        |> may (shapeE ctx) row.info.ctor
        |> may (lst (\call a -> a |> specE call.callee |> int call.args)) leaves


structReturnD : Codec.Env -> BD.Decoder StructReturn.Row
structReturnD env =
    BD.map4
        (\tailFunc types ctor leaves ->
            let
                layout : Types.TupleLayout
                layout =
                    Types.computeTupleLayout types
            in
            { tailFunc = tailFunc
            , info = { layout = layout, slotTypes = Types.tupleSlotTypes layout, ctor = ctor }
            , spine = Maybe.withDefault StructReturn.Unfit (Maybe.map StructReturn.Fit leaves)
            }
        )
        Codec.boolD
        (tupleD env)
        (Codec.mayD (shapeD env))
        (Codec.mayD (Codec.listD (BD.map2 (\callee args -> { callee = callee, args = args }) (Codec.specD env) (Codec.intD env))))


splitParamE : Codec.Ctx -> ParamSplit.Param -> Acc -> Acc
splitParamE ctx param acc =
    let
        planE : Acc -> Acc
        planE a =
            case param.plan.spec of
                Ctx.SplitTuple layout ->
                    a |> int 1 |> tupleE ctx (Mono.tupleMap Tuple.first layout.elements)

                Ctx.SplitCtor layout ->
                    a |> int 2 |> shapeE ctx { name = layout.name, tag = layout.tag, fieldTypes = List.map .monoType layout.fields }
    in
    acc
        |> containerE param.kind
        |> planE
        |> lst (\( specId, i ) a -> a |> specE specId |> int i) (bySymbol ctx Tuple.first (Set.toList param.needs))


splitParamD : Codec.Env -> BD.Decoder ParamSplit.Param
splitParamD env =
    BD.map3 (\kind plan needs -> { kind = kind, plan = plan, needs = Set.fromList needs })
        (Codec.containerD env)
        (tagged env
            [ ( 1
              , BD.map
                    (\types ->
                        let
                            layout : Types.TupleLayout
                            layout =
                                Types.computeTupleLayout types
                        in
                        { spec = Ctx.SplitTuple layout, slotTypes = Mono.tupleToList (Types.tupleSlotTypes layout) }
                    )
                    (tupleD env)
              )
            , ( 2
              , BD.map
                    (\shape ->
                        let
                            layout : Types.CtorLayout
                            layout =
                                Types.computeCtorLayout shape
                        in
                        { spec = Ctx.SplitCtor layout, slotTypes = Types.ctorSlotTypes layout }
                    )
                    (shapeD env)
              )
            ]
        )
        (Codec.listD (BD.map2 Tuple.pair (Codec.specD env) (Codec.intD env)))


askE : Codec.Ctx -> ConstThunks.Ask -> Acc -> Acc
askE ctx ask acc =
    case ask of
        ConstThunks.Constant specId ->
            acc |> int 1 |> specE specId

        ConstThunks.PureCall specId args result ->
            acc |> int 2 |> specE specId |> lst (typeE ctx) args |> typeE ctx result


askD : Codec.Env -> BD.Decoder ConstThunks.Ask
askD env =
    tagged env
        [ ( 1, BD.map ConstThunks.Constant (Codec.specD env) )
        , ( 2, BD.map3 ConstThunks.PureCall (Codec.specD env) (Codec.listD (Codec.typeD env)) (Codec.typeD env) )
        ]


{-| Adds the row for `$hashed` workers. A template is written as the call it stands for, with an argument of no meaning, as only
the description of the call is needed. Its position is left out; it is used for the message of an error alone.
-}
hashedE : Codec.Ctx -> HashedSpine.Row -> Acc -> Acc
hashedE ctx row acc =
    acc
        |> lst (\( specId, template ) a -> a |> specE specId |> templateE ctx template) row.seeds
        |> may
            (\eligible a ->
                a
                    |> typeE ctx eligible.resultType
                    |> lst (\leaf b -> b |> specE leaf.callee |> int leaf.args |> bool leaf.direct) eligible.leaves
            )
            row.eligible


templateE : Codec.Ctx -> HashedSpine.Template -> Acc -> Acc
templateE ctx template =
    exprE ctx (Mono.MonoCall A.zero template.func [] template.resultType template.callInfo)


hashedD : Codec.Env -> BD.Decoder HashedSpine.Row
hashedD env =
    let
        templateD : BD.Decoder HashedSpine.Template
        templateD =
            Codec.exprD env
                |> BD.andThen
                    (\expr ->
                        case expr of
                            Mono.MonoCall region func [] resultType callInfo ->
                                BD.succeed { region = region, func = func, resultType = resultType, callInfo = callInfo }

                            _ ->
                                BD.fail
                    )
    in
    BD.map2 (\seeds eligible -> { seeds = seeds, eligible = eligible })
        (Codec.listD (BD.map2 Tuple.pair (Codec.specD env) templateD))
        (Codec.mayD
            (BD.map2 (\resultType leaves -> { resultType = resultType, leaves = leaves })
                (Codec.typeD env)
                (Codec.listD (BD.map3 (\callee args direct -> { callee = callee, args = args, direct = direct }) (Codec.specD env) (Codec.intD env) Codec.boolD))
            )
        )


listTemplateE : Codec.Ctx -> ListTemplate.Row -> Acc -> Acc
listTemplateE ctx row acc =
    acc
        |> lst (typeE ctx) row.params
        |> int row.resultElem
        |> lst (lst (hintE ctx)) row.hints


listTemplateD : Codec.Env -> BD.Decoder ListTemplate.Row
listTemplateD env =
    BD.map3 (\params resultElem hints -> { params = params, resultElem = resultElem, hints = hints })
        (Codec.listD (Codec.typeD env))
        (Codec.intD env)
        (Codec.listD (Codec.listD (hintD env)))


hintE : Codec.Ctx -> ListTemplate.Hint -> Acc -> Acc
hintE ctx hint acc =
    case hint of
        ListTemplate.Applied n stamp ->
            acc |> int 1 |> int n |> stampE ctx stamp

        ListTemplate.Passed stamp ->
            acc |> int 2 |> stampE ctx stamp

        ListTemplate.Into specId positions ->
            acc |> int 3 |> specE specId |> lst int positions


hintD : Codec.Env -> BD.Decoder ListTemplate.Hint
hintD env =
    tagged env
        [ ( 1, BD.map2 ListTemplate.Applied (Codec.intD env) (Codec.stampD env) )
        , ( 2, BD.map ListTemplate.Passed (Codec.stampD env) )
        , ( 3, BD.map2 ListTemplate.Into (Codec.specD env) (Codec.listD (Codec.intD env)) )
        ]



-- ====== DECODERS ======


{-| Applies a decoded function to what the next decoder reads.
-}
ap : BD.Decoder a -> BD.Decoder (a -> b) -> BD.Decoder b
ap d f =
    BD.map2 (<|) f d


{-| Reads a number and then with the decoder that the list has for it. It fails for any other number.
-}
tagged : Codec.Env -> List ( Int, BD.Decoder a ) -> BD.Decoder a
tagged env decoders =
    Codec.intD env
        |> BD.andThen
            (\k ->
                case List.filter (\( tag, _ ) -> tag == k) decoders of
                    ( _, decoder ) :: _ ->
                        decoder

                    [] ->
                        BD.fail
            )
