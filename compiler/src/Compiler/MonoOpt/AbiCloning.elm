module Compiler.MonoOpt.AbiCloning exposing
    ( AbiCloningStats, emptyStats, renderCallbackCensus
    , Tables, Candidate, Settings, StampCtx, Forwarder, startState, stampNode, listCallback
    , calledHomes, templateNameOf
    , peelStages, Signature, signatureOf, nodeExprs
    )

{-| Lets a call through a function value jump straight to that function's code
when the pass can prove which function arrives there. A call it proves nothing
about is left as it was.

Each arrow in a monomorphized type carries a lambda-set annotation, which says
what is known about the functions, called _members_, that may flow through it
(see `Compiler.IR.Mono`). Where the outermost arrow of a function value's type
has an `LSet` of exactly one member, only that member can arrive. A call whose
callee has such a type is a _singleton site_.

Knowing the member is not yet enough to call its code. One source lambda can
become many closures in the graph, its _instances_, and they may differ in the
types of their parameters, return value and captures. The pass looks for an
instance that whatever arrives must be interchangeable with, and _stamps_ the
call: it writes what it proved into the fields of the call's `CallInfo` that
`Compiler.IR.Mono` describes. Code generation trusts a stamp without a check
when the program runs, so a wrong one calls the wrong code. The pass therefore
declines where its rules do not prove that the instances are interchangeable.

The pass works on one node at a time. What it asks about anything else is in its `Tables`, and
`Compiler.MonoOpt.AbiCloningRun` makes these for a program.


# The instances

What the instances of a member are (`Compiler.MonoOpt.Instances`) is a fact of the whole program. Only those in the member's
_home_ count, one specialization. They are divided into _layout groups_, whose instances have the
same parameter and return types apart from arrow annotations (`Mono.eqLayout`).
A stamp names a group's _representative_. A group is good for a stamp only while its instances agree with
the representative on their capture types, apart from arrow annotations, and on their
_fingerprint_, a rendering of the closure that leaves out or renumbers details in which copies
of the same code differ. For a call, unlike a callback,
the representative must also have no `Char` capture. A member that is _blocked_ gets no stamp.
What the program has for its members (`Tables`, `members`) is called the _index_ below.


# The decisions

At a singleton site whose member is in the index, the argument count is compared with the callee's type. A call that
supplies exactly the parameters of a group can be stamped with its representative,
directly or after flattening a curried callee type. A call that supplies more
can be stamped for its first stage alone, and a callee that is an instance
partially applied can be stamped as such.

A member that is not in the index can have an origin in the graph's
`lssMemberOrigins`, which says what it stands for, and _post-settle_ resolution
works from that. A call through a local variable to a global function, a
constructor or a record accessor can be rewritten to call a specialization
directly, and one to a kernel function to call the kernel. A call through a
partial application of a global can be stamped with the global's
specialization. Except for a kernel, one specialization must be singled out by
its type, since two specializations of one global with the same layout can
compute different functions.


# Callbacks

Code generation can replace a call of some kernel functions, and the body of
some elm/core `List` functions, by a _template_: code that calls the function
argument directly. Where the pass can prove which code that is, it names it, with a
`Mono.CallbackStamp` in the kernel call's `CallInfo`, or in the graph's
`listCallbacks` for a `List` function.

For a callback that is a kernel function the pass makes a new specialization,
a _forwarder_, that only passes its own parameters on to the kernel.


# The census

A good part of the module counts what the pass decided, in `AbiCloningStats`.
The counts change no decision.


# API

@docs AbiCloningStats, emptyStats, renderCallbackCensus
@docs Tables, Candidate, Settings, StampCtx, Forwarder, startState, stampNode, listCallback
@docs calledHomes, templateNameOf
@docs peelStages, Signature, signatureOf, nodeExprs

-}

import Compiler.Core.Annotation as A exposing (Region)
import Compiler.Core.Name exposing (Name)
import Compiler.Core.StableHash as StableHash
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.IR.Mono.Traverse as MonoTraverse
import Compiler.MonoOpt.Instances as Instances
import Compiler.MonoOpt.ListCombinators as ListCombinators
import Data.NonEmptyList as NE
import Dict exposing (Dict)
import Hash exposing (Hashed)
import System.Crash exposing (crash)



-- ====== STATS ======


{-| The counts the pass reports about the calls it saw and what it did with them.

A definition with no singleton site and no call that is given a function with a
one-member set is not looked at, so its calls are not counted. Every count is
zero when `abiCloningPass` returns the graph unchanged for want of members.

Stamps: `dispatchUpgraded` counts sites stamped with an instance whose
parameters the call supplies exactly, either as the callee type's first stage
or after flattening a curried callee type (the latter also counted in
`instQual.flatStamped`). `stampedStaged` counts sites supplying more arguments
than the first stage, stamped for that stage. `stampedPapPrefix` counts sites
whose callee is an instance partially applied, and `stampedPapGlobal` sites
whose callee is a global partially applied.

Declines at a member in the index (one with instances, or one that is blocked):
`declinedBlocked` for a blocked member. `declinedShape` for a site that supplies
too few arguments, that no layout group fits, or that a `Char` capture or a
`Char` held by a partial application rules out. It is split into `declinedShapeArity` (itself
split into `Under` and `Over` by how the argument count compares with the callee
type's first stage), `declinedShapeBucketMiss`, `declinedShapeLayout` and
`declinedShapeChar`, which add up to the whole. `declinedAbiMismatch` counts
sites whose group's capture types disagree, and `declinedBodyMismatch` sites
whose group's fingerprints disagree.

Sites whose member is not in the index: `devirtPost.fn` and `devirtPost.ctor`
count calls rewritten to call a specialization directly, `ctor` those of a
constructor. `declinedNoInstance` counts the others that were not stamped.
Among them, `devirtPost.noSpec` and `devirtPost.ambiguous` count the `PsNoSpec`
and `PsAmbiguous` verdicts of `postSettleTarget`, and `siteDeclines` its
`PsNotCandidate` ones, by reason (`reasonKey`).

`devirtPost.partialDeclined` counts calls whose callee type has an `LPartial` as
its head annotation.

`multiInstanceGroups` counts layout groups with more than one instance.
`blockedMembers` lists the blocked members in ascending order, each with an
adopted closure that blocked it, or `Nothing` when the graph listed it as
blocked.

Collected only when the pass runs with `report`: `declineByMember` counts the
declines at each member in the index, and `memberReps` gives the group
representatives of the members in the index that appear there or in
`multiSetMembers`. `multiSetSiteHist` counts sites by the size of a set that is
not a singleton, and `multiSetMembers` counts each member's appearances in such
sets. `topSiteShapes` and `varSiteShapes` count `LTop` and `LVar` sites by the
form of the callee expression.

`instQual` holds tallies keyed by text, filled only when the pass runs with
`census`: `byHost` counts outcomes by the global containing the site, `shape`
the declines, at a member in the index, of calls that supply more than the first
stage, `niGuard` the
reasons for `siteDeclines` by global, `absentL` rows about single sites and
members, and `multiSites` the make-up of sets of other than one member. Its
`flatStamped` is counted whether or not `census` is on.

Callback arguments of template kernel calls (`stampCallbackArg`):
`callbackStamped` counts those stamped with a closure instance, `callbackSpec`
those stamped with a global's specialization, partially applied or not, and
`callbackDeclined` the rest. `templateCallbacks` counts the same callbacks, and
those of the `List` functions of `listCallback`, by
`<template>|<outcome>` (`CallbackVerdict`).

-}
type alias AbiCloningStats =
    { dispatchUpgraded : Int
    , stampedPapPrefix : Int
    , stampedPapGlobal : Int
    , stampedStaged : Int
    , declinedBlocked : Int
    , declinedNoInstance : Int
    , declinedShape : Int
    , declinedShapeArity : Int
    , declinedShapeArityUnder : Int
    , declinedShapeArityOver : Int
    , declinedShapeBucketMiss : Int
    , declinedShapeLayout : Int
    , declinedShapeChar : Int
    , declinedAbiMismatch : Int
    , declinedBodyMismatch : Int
    , devirtPost : { fn : Int, ctor : Int, noSpec : Int, partialDeclined : Int, ambiguous : Int }
    , multiInstanceGroups : Int
    , declineByMember : Dict Int Int
    , memberReps : Dict Int (List Mono.LambdaId)
    , multiSetSiteHist : Dict Int Int
    , multiSetMembers : Dict Int Int
    , topSiteShapes : Dict String Int
    , varSiteShapes : Dict String Int
    , instQual : { byHost : Dict String Int, flatStamped : Int, shape : Dict String Int, niGuard : Dict String Int, absentL : Dict String Int, multiSites : Dict String Int }
    , blockedMembers : List ( Int, Maybe Mono.LambdaId )
    , callbackStamped : Int
    , callbackSpec : Int
    , callbackDeclined : Int
    , templateCallbacks : Dict String Int
    , siteDeclines : Dict String Int
    }


{-| Statistics with every count zero and every tally empty.
-}
emptyStats : AbiCloningStats
emptyStats =
    { dispatchUpgraded = 0
    , stampedPapPrefix = 0
    , stampedPapGlobal = 0
    , stampedStaged = 0
    , declinedBlocked = 0
    , declinedNoInstance = 0
    , declinedShape = 0
    , declinedShapeArity = 0
    , declinedShapeArityUnder = 0
    , declinedShapeArityOver = 0
    , declinedShapeBucketMiss = 0
    , declinedShapeLayout = 0
    , declinedShapeChar = 0
    , declinedAbiMismatch = 0
    , declinedBodyMismatch = 0
    , devirtPost = { fn = 0, ctor = 0, noSpec = 0, partialDeclined = 0, ambiguous = 0 }
    , multiInstanceGroups = 0
    , declineByMember = Dict.empty
    , memberReps = Dict.empty
    , multiSetSiteHist = Dict.empty
    , multiSetMembers = Dict.empty
    , topSiteShapes = Dict.empty
    , varSiteShapes = Dict.empty
    , instQual = { byHost = Dict.empty, flatStamped = 0, shape = Dict.empty, niGuard = Dict.empty, absentL = Dict.empty, multiSites = Dict.empty }
    , blockedMembers = []
    , callbackStamped = 0
    , callbackSpec = 0
    , callbackDeclined = 0
    , templateCallbacks = Dict.empty
    , siteDeclines = Dict.empty
    }


{-| Returns the expression a definition, tail function or port node holds, or
nothing for the other kinds of node.
-}
nodeExprs : Mono.MonoNode -> List Mono.MonoExpr
nodeExprs node =
    case node of
        Mono.MonoDefine expr _ ->
            [ expr ]

        Mono.MonoTailFunc _ expr _ ->
            [ expr ]

        Mono.MonoPortIncoming expr _ ->
            [ expr ]

        Mono.MonoPortOutgoing expr _ ->
            [ expr ]

        Mono.MonoCtor _ _ _ ->
            []

        Mono.MonoEnum _ _ _ _ ->
            []

        Mono.MonoExtern _ ->
            []

        Mono.MonoManagerLeaf _ _ ->
            []



-- ====== STAMPING ======


{-| What the pass knows of other specializations, of members and of globals.

  - `members`: what the instances of a member are. A member without a closure in the program has no row, and one that is
    blocked or has no home has one without instances.
  - `origins`: what a member stands for, the graph's `lssMemberOrigins`.
  - `kinds`: the number of a member's closure kind, the graph's `lssMemberHashes`.
  - `candidates`: _all_ the specializations of a global. One is only taken when it is the one that fits, so a row must have
    every one that the program has.
  - `signatures`: the parameters and return of a specialization whose node is callable (`signatureOf`).
  - `templates`: the specializations of elm/core's `Elm.JsArray` and `List`, which can stand for template kernels
    (`templateNameOf`).
  - `texts`: the interned key of a member (`lssMemberKinds`), for the report. It has rows only when one is made.
  - `closuresOf`: for each source lambda the members of its closures, for the census. It has rows only when one is made.

-}
type alias Tables =
    { members : Reads.MemberTable Instances.MemberInfo
    , origins : Reads.MemberTable Mono.MemberOrigin
    , kinds : Reads.MemberTable Int
    , candidates : Reads.GlobalTable (List Candidate)
    , signatures : Reads.SpecTable Signature
    , templates : Reads.SpecTable ( Name, Name )
    , texts : Reads.MemberTable String
    , closuresOf : Reads.MemberTable (List (Maybe Int))
    }


{-| A specialization of a global, with its type in the registry. What its node says is not here, since this can be known
of a specialization whose node is not loaded.
-}
type alias Candidate =
    { specId : Mono.SpecId
    , tipe : Mono.MonoType
    }


{-| What is counted, and how closure kinds are numbered.

`census` turns on the tallies in `AbiCloningStats.instQual`, and `report` the
per-member and per-shape tallies (`declineByMember` through `varSiteShapes`).
Neither changes a stamping decision. The table `texts` was filled only with `report` on, and is asked only then.

`stableKinds` says that the program gives every member a number in `kinds`: the setting `names.stable`. Without it a member gets the next unused
number when it is first stamped, so the numbers depend on the nodes that came before.

-}
type alias Settings =
    { census : Bool
    , report : Bool
    , stableKinds : Bool
    }


{-| The state threaded through the walk: what the pass asked for and did not get, the statistics, the closure kinds given out
so far, the forwarders made so far, and the node being walked.

`hostGlobal` names the global of that node, and `hostSpecId` is its SpecId. Both are for the census.

-}
type alias StampCtx =
    { tables : Tables
    , settings : Settings
    , notes : Reads.Notes
    , stats : AbiCloningStats
    , kinds : GivenKinds
    , forwarders : Forwarders
    , hostGlobal : String -- "?" off census
    , hostSpecId : Int
    , charOk : Bool -- a partial application may hold a Char: True for template callbacks
    }


{-| The closure kinds given out so far: the member that each number was given to, so that two members with one number crash
instead of sharing a kind (`kindIdFor`), and, without `stableKinds`, the number of each member.
-}
type alias GivenKinds =
    { owners : Dict Int Int
    , numbers : Dict Int Int
    }


{-| The forwarders made so far, by `forwarderKey` and as a list with the most recent first, and the SpecId and the lambda id
that the next one gets. These two only have to be unused. A forwarder's name in the output is its symbol.
`kept` has, by symbol, the SpecIds that forwarders of an earlier build are known by in this one. One of those that is made again takes that
number and none of the new ones.
-}
type alias Forwarders =
    { byKey : Dict String Forwarder
    , made : List Forwarder
    , kept : Dict String Mono.SpecId
    , nextSpec : Mono.SpecId
    , nextLambda : Int
    }


{-| Returns the state before the first node, with these statistics to start from. `nextSpec` and `nextLambda` are the first
SpecId and lambda id that nothing in the program has.
-}
startState : Settings -> Tables -> { nextSpec : Mono.SpecId, nextLambda : Int, kept : Dict String Mono.SpecId } -> AbiCloningStats -> StampCtx
startState settings tables { nextSpec, nextLambda, kept } stats =
    { tables = tables
    , settings = settings
    , notes = Reads.noNotes
    , stats = stats
    , kinds = { owners = Dict.empty, numbers = Dict.empty }
    , forwarders = { byKey = Dict.empty, made = [], kept = kept, nextSpec = nextSpec, nextLambda = nextLambda }
    , hostGlobal = "?"
    , hostSpecId = -1
    , charOk = False
    }


{-| Writes down what was asked for and is not loaded.
-}
noteMiss : Reads.Miss -> StampCtx -> StampCtx
noteMiss miss ctx =
    { ctx | notes = Reads.note miss ctx.notes }


{-| Returns the homes of the lambdas
that the pass may make this node refer to: of the one member in the set of a callee's
type, of the callback of a template kernel call, and, for a `List` function that is
compiled to a template (`listCallback`), of its function parameter. `listFunction` is the node's own type when it is such a
function.

When inlining has copied a home's body into all its callers, only these references still
need it, and nothing else ever refers to a home made for a lambda. So a prune before the
pass must follow them.

-}
calledHomes : { homes : Reads.MemberTable Mono.SpecId, templates : Reads.SpecTable ( Name, Name ) } -> Maybe Mono.MonoType -> Mono.MonoNode -> Reads.Noted (List Mono.SpecId)
calledHomes { homes, templates } listFunction node =
    let
        ofType : Mono.MonoType -> Reads.Noted (List Mono.SpecId) -> Reads.Noted (List Mono.SpecId)
        ofType tipe acc =
            case Mono.singletonHeadMember tipe of
                Just member ->
                    case Reads.ofMember member homes of
                        Reads.Known home ->
                            Reads.map
                                (\found ->
                                    if List.member home found then
                                        found

                                    else
                                        home :: found
                                )
                                acc

                        Reads.Absent ->
                            acc

                        Reads.NotLoaded miss ->
                            Reads.withMiss miss acc

                Nothing ->
                    acc

        ofCallback : Mono.MonoExpr -> List Mono.MonoExpr -> Reads.Noted (List Mono.SpecId) -> Reads.Noted (List Mono.SpecId)
        ofCallback func args acc =
            case templateKernel templates func of
                Reads.Known template ->
                    case List.head (List.drop template.callbackIndex args) of
                        Just callback ->
                            ofType (Mono.typeOf callback) acc

                        Nothing ->
                            acc

                Reads.Absent ->
                    acc

                Reads.NotLoaded miss ->
                    Reads.withMiss miss acc

        step : Reads.Noted (List Mono.SpecId) -> Mono.MonoExpr -> Reads.Noted (List Mono.SpecId)
        step acc expr =
            case expr of
                Mono.MonoCall _ func args _ _ ->
                    ofCallback func args (ofType (Mono.typeOf func) acc)

                _ ->
                    acc

        inExprs : Reads.Noted (List Mono.SpecId)
        inExprs =
            List.foldl (\e acc -> MonoTraverse.foldExprAccFirst step acc e) (Reads.known []) (nodeExprs node)
    in
    case listFunction of
        Just (Mono.MFunction _ (callback :: _) _) ->
            ofType (Hash.value callback) inExprs

        _ ->
            inExprs


{-| A _forwarder_: a new specialization that only calls a kernel function on its own
parameters. A template needs the name of a specialization for its callback, and a
kernel function has none.

Its symbol is made from the kernel's name and the layout alone, so whoever needs it
makes the same one. The program often has functions that do the same, such as
`Char.toUpper`, but which ones depends on every module, so none of them is used.
`params` has the types of its parameters.

-}
type alias Forwarder =
    { specId : Mono.SpecId
    , global : Mono.Global
    , tipe : Mono.MonoType
    , node : Mono.MonoNode
    , symbol : String
    , params : List Mono.MonoType
    }


{-| Returns the key of the forwarder of a kernel function at a layout. It holds the
kernel's name and the names of the descriptors of the result type and of each
parameter type, which only types of one layout share.
-}
forwarderKey : ( Name, Name, Name ) -> List Mono.MonoType -> Mono.MonoType -> String
forwarderKey ( prefix, home, name ) params ret =
    String.join " " (prefix :: home :: name :: List.map (StableNames.typeDescSymbol << StableNames.typeKeyPair) (ret :: params))


{-| Returns the forwarder of the kernel function `kernel` at the type `tipe` flattened to
`arity` parameters, or `Nothing` when it does not flatten to them (`peelKernel`). It is made when there is none yet for that layout.
-}
forwarderOf : ( Name, Name, Name ) -> Int -> Mono.MonoType -> StampCtx -> ( Maybe Forwarder, StampCtx )
forwarderOf kernel arity tipe ctx =
    case peelKernel arity tipe of
        Just ( params, ret ) ->
            let
                supply : Forwarders
                supply =
                    ctx.forwarders

                key : String
                key =
                    forwarderKey kernel params ret
            in
            case Dict.get key supply.byKey of
                Just forwarder ->
                    ( Just forwarder, ctx )

                Nothing ->
                    let
                        forwarder : Forwarder
                        forwarder =
                            newForwarder key kernel params ret supply
                    in
                    ( Just forwarder
                    , { ctx
                        | forwarders =
                            { byKey = Dict.insert key forwarder supply.byKey
                            , made = forwarder :: supply.made
                            , kept = supply.kept
                            , nextSpec =
                                if forwarder.specId == supply.nextSpec then
                                    supply.nextSpec + 1

                                else
                                    supply.nextSpec
                            , nextLambda = supply.nextLambda + 1
                            }
                      }
                    )

        Nothing ->
            ( Nothing, ctx )


{-| Returns the new forwarder with this key (`forwarderKey`) of a kernel function at a layout.
-}
newForwarder : String -> ( Name, Name, Name ) -> List Mono.MonoType -> Mono.MonoType -> Forwarders -> Forwarder
newForwarder key ( prefix, home, name ) params ret { nextSpec, nextLambda, kept } =
    let
        symbol : String
        symbol =
            StableNames.specSymbol global (StableHash.finish (StableHash.string key StableHash.init))

        global : Mono.Global
        global =
            Mono.Global (ModuleName.Canonical Pkg.kernel (prefix ++ ".Kernel." ++ home)) name

        tipe : Mono.MonoType
        tipe =
            Mono.mFunction Mono.topWiden params ret

        named : List ( Name, Mono.MonoType )
        named =
            List.indexedMap (\i param -> ( "a" ++ String.fromInt i, param )) params

        body : Mono.MonoExpr
        body =
            Mono.MonoCall A.zero
                (Mono.MonoVarKernel A.zero prefix home name tipe)
                (List.map (\( n, param ) -> Mono.MonoVarLocal n param) named)
                ret
                Mono.defaultCallInfo

        info : Mono.ClosureInfo
        info =
            { lambdaId = Mono.AnonymousLambda (ModuleName.Canonical Pkg.kernel home) nextLambda
            , srcLambda = Nothing
            , lssMember = Nothing
            , captures = []
            , params = named
            , closureKind = Nothing
            , captureAbi = Nothing
            }
    in
    { specId = Maybe.withDefault nextSpec (Dict.get symbol kept)
    , global = global
    , tipe = tipe
    , node = Mono.MonoDefine (Mono.MonoClosure info body tipe) tipe
    , symbol = symbol
    , params = params
    }


{-| Returns a kernel function's type flattened to `arity` parameters (`peelStages`), or
`Nothing` when it cannot be or when a function is left, since a call with those
arguments is then not a complete call of the kernel.
-}
peelKernel : Int -> Mono.MonoType -> Maybe ( List Mono.MonoType, Mono.MonoType )
peelKernel arity t =
    case peelStages arity t of
        Just ( _, Mono.MFunction _ _ _ ) ->
            Nothing

        peeled ->
            peeled


{-| Stamps the calls in the node of specialization `specId`, and counts what it did in the state. `hostGlobal` names the
node's global for the census.
-}
stampNode : { specId : Mono.SpecId, hostGlobal : String } -> Mono.MonoNode -> StampCtx -> Reads.Noted ( Mono.MonoNode, StampCtx )
stampNode host node ctx =
    let
        ( stamped, after ) =
            walkNode { ctx | notes = Reads.noNotes, hostGlobal = host.hostGlobal, hostSpecId = host.specId } node
    in
    Reads.noted after.notes ( stamped, after )


{-| Returns the stamp of the function parameter of a specialization of
elm/core's `List.map`, `indexedMap`, `filter`, `filterMap`, `foldl`, `foldr`,
`any` or `all`, where the parameter's type proves one: what
`callbackVerdict` gives for the parameter, applied to as many arguments as the
function passes it. Counts the outcome as `List.<function>|<outcome>` in `templateCallbacks`.
There is none, and no outcome, for another `List` function, and for a node that is not callable.

The parameter's type is read, and not a call in the body, because inlining can
replace that call by the callee's body, which leaves no call to read the callee
from.

-}
listCallback : ListCombinators.Combinator -> Mono.MonoNode -> StampCtx -> Reads.Noted ( Maybe Mono.CallbackStamp, StampCtx )
listCallback combinator node ctx0 =
    case ( listTemplateOf combinator, signatureOf node ) of
        ( Just ( label, arity ), Just ( callback :: _, _ ) ) ->
            let
                ( verdict, ctx ) =
                    callbackVerdict (Mono.MonoVarLocal "callback" callback) arity { ctx0 | notes = Reads.noNotes }
            in
            Reads.noted ctx.notes ( verdict.stamp, countCallback ("List." ++ label) verdict ctx )

        _ ->
            Reads.noted Reads.noNotes ( Nothing, ctx0 )


{-| Returns the name of a `List` function that is compiled to a template, and the number of arguments it passes to its
function parameter.
-}
listTemplateOf : ListCombinators.Combinator -> Maybe ( String, Int )
listTemplateOf combinator =
    case combinator of
        ListCombinators.Map ->
            Just ( "map", 1 )

        ListCombinators.IndexedMap ->
            Just ( "indexedMap", 2 )

        ListCombinators.Filter ->
            Just ( "filter", 1 )

        ListCombinators.FilterMap ->
            Just ( "filterMap", 1 )

        ListCombinators.Foldl ->
            Just ( "foldl", 2 )

        ListCombinators.Foldr ->
            Just ( "foldr", 2 )

        ListCombinators.Any ->
            Just ( "any", 1 )

        ListCombinators.All ->
            Just ( "all", 1 )

        _ ->
            Nothing


{-| Stamps the calls in a node's expression. Nodes that hold no expression are
returned unchanged.
-}
walkNode : StampCtx -> Mono.MonoNode -> ( Mono.MonoNode, StampCtx )
walkNode ctx node =
    case node of
        Mono.MonoDefine expr tipe ->
            let
                ( newExpr, ctx1 ) =
                    stampExprTree ctx expr
            in
            ( Mono.MonoDefine newExpr tipe, ctx1 )

        Mono.MonoTailFunc params expr tipe ->
            let
                ( newExpr, ctx1 ) =
                    stampExprTree ctx expr
            in
            ( Mono.MonoTailFunc params newExpr tipe, ctx1 )

        Mono.MonoPortIncoming expr tipe ->
            let
                ( newExpr, ctx1 ) =
                    stampExprTree ctx expr
            in
            ( Mono.MonoPortIncoming newExpr tipe, ctx1 )

        Mono.MonoPortOutgoing expr tipe ->
            let
                ( newExpr, ctx1 ) =
                    stampExprTree ctx expr
            in
            ( Mono.MonoPortOutgoing newExpr tipe, ctx1 )

        other ->
            ( other, ctx )


{-| Stamps the calls in one expression tree, or returns the tree unchanged, without
rebuilding it, when `scanExpr` finds nothing in it to stamp.
-}
stampExprTree : StampCtx -> Mono.MonoExpr -> ( Mono.MonoExpr, StampCtx )
stampExprTree ctx expr =
    if scanExpr expr then
        goExpr ctx expr

    else
        ( expr, ctx )


{-| Returns whether `expr` contains a call whose callee, or one of whose arguments,
has a type with an `LSet` of exactly one member as its head annotation.
-}
scanExpr : Mono.MonoExpr -> Bool
scanExpr expr =
    case expr of
        Mono.MonoCall _ func args _ _ ->
            -- An argument may be a template kernel's callback (`stampCallbackArg`).
            isSingletonHead func || List.any isSingletonHead args || scanExpr func || List.any scanExpr args

        Mono.MonoClosure info body _ ->
            List.any (\( _, e, _ ) -> scanExpr e) info.captures || scanExpr body

        Mono.MonoTailCall _ args _ ->
            List.any (\( _, e ) -> scanExpr e) args

        Mono.MonoIf branches final _ ->
            List.any (\( c, t ) -> scanExpr c || scanExpr t) branches || scanExpr final

        Mono.MonoLet def body _ ->
            scanDef def || scanExpr body

        Mono.MonoDestruct _ inner _ ->
            scanExpr inner

        Mono.MonoCase _ _ decider jumps _ ->
            scanDecider decider || List.any (\( _, e ) -> scanExpr e) jumps

        Mono.MonoList _ items _ ->
            List.any scanExpr items

        Mono.MonoRecordCreate fields _ ->
            List.any (\( _, e ) -> scanExpr e) fields

        Mono.MonoRecordAccess inner _ _ ->
            scanExpr inner

        Mono.MonoRecordUpdate record updates _ ->
            scanExpr record || List.any (\( _, e ) -> scanExpr e) updates

        Mono.MonoTupleCreate _ elements _ ->
            List.any scanExpr (Mono.tupleToList elements)

        Mono.MonoLiteral _ _ ->
            False

        Mono.MonoVarLocal _ _ ->
            False

        Mono.MonoVarGlobal _ _ _ ->
            False

        Mono.MonoVarKernel _ _ _ _ _ ->
            False

        Mono.MonoUnit ->
            False

        Mono.MonoAccessorValue _ _ _ ->
            False


{-| Returns whether the head annotation of `func`'s type is an `LSet` of exactly
one member.
-}
isSingletonHead : Mono.MonoExpr -> Bool
isSingletonHead func =
    case Mono.headAnno (Mono.typeOf func) of
        Mono.LSet [ _ ] ->
            True

        _ ->
            False


{-| Returns whether `scanExpr` holds for a let definition's expression.
-}
scanDef : Mono.MonoDef -> Bool
scanDef def =
    case def of
        Mono.MonoDef _ e ->
            scanExpr e

        Mono.MonoTailDef _ _ e ->
            scanExpr e


{-| Returns whether `scanExpr` holds for one of a decision tree's inline leaves.
-}
scanDecider : Mono.Decider Mono.MonoChoice -> Bool
scanDecider decider =
    case decider of
        Mono.Leaf choice ->
            scanChoice choice

        Mono.Chain _ success failure ->
            scanDecider success || scanDecider failure

        Mono.FanOut _ edges fallback ->
            List.any (\( _, d ) -> scanDecider d) (NE.toList edges) || scanDecider fallback


{-| Returns whether `scanExpr` holds for a decision-tree leaf's inline expression. It
is `False` for a jump.
-}
scanChoice : Mono.MonoChoice -> Bool
scanChoice choice =
    case choice of
        Mono.Inline e ->
            scanExpr e

        Mono.Jump _ ->
            False


{-| Decides every call in `expr`, a call's callee and arguments before the call
itself, threading the context left to right.
-}
goExpr : StampCtx -> Mono.MonoExpr -> ( Mono.MonoExpr, StampCtx )
goExpr ctx expr =
    case expr of
        Mono.MonoCall region func args resultType callInfo ->
            let
                ( newFunc, ctx1 ) =
                    goExpr ctx func

                ( newArgs, ctx2 ) =
                    goList ctx1 args

                ( stamped, ctx3 ) =
                    stampCall ctx2 region newFunc newArgs resultType callInfo
            in
            stampCallbackArg ctx3 stamped

        Mono.MonoClosure info body closureType ->
            let
                ( newCaptures, ctx1 ) =
                    goCaptures ctx info.captures

                ( newBody, ctx2 ) =
                    goExpr ctx1 body
            in
            ( Mono.MonoClosure { info | captures = newCaptures } newBody closureType, ctx2 )

        Mono.MonoTailCall name args resultType ->
            let
                ( newArgs, ctx1 ) =
                    goNamedList ctx args
            in
            ( Mono.MonoTailCall name newArgs resultType, ctx1 )

        Mono.MonoIf branches final resultType ->
            let
                ( newBranches, ctx1 ) =
                    goBranches ctx branches

                ( newFinal, ctx2 ) =
                    goExpr ctx1 final
            in
            ( Mono.MonoIf newBranches newFinal resultType, ctx2 )

        Mono.MonoLet def body resultType ->
            let
                ( newDef, ctx1 ) =
                    goDef ctx def

                ( newBody, ctx2 ) =
                    goExpr ctx1 body
            in
            ( Mono.MonoLet newDef newBody resultType, ctx2 )

        Mono.MonoDestruct path inner resultType ->
            let
                ( newInner, ctx1 ) =
                    goExpr ctx inner
            in
            ( Mono.MonoDestruct path newInner resultType, ctx1 )

        Mono.MonoCase label scrutinee decider jumps resultType ->
            let
                ( newDecider, ctx1 ) =
                    goDecider ctx decider

                ( newJumps, ctx2 ) =
                    goJumps ctx1 jumps
            in
            ( Mono.MonoCase label scrutinee newDecider newJumps resultType, ctx2 )

        Mono.MonoList region items resultType ->
            let
                ( newItems, ctx1 ) =
                    goList ctx items
            in
            ( Mono.MonoList region newItems resultType, ctx1 )

        Mono.MonoRecordCreate fields resultType ->
            let
                ( newFields, ctx1 ) =
                    goNamedList ctx fields
            in
            ( Mono.MonoRecordCreate newFields resultType, ctx1 )

        Mono.MonoRecordAccess inner field resultType ->
            let
                ( newInner, ctx1 ) =
                    goExpr ctx inner
            in
            ( Mono.MonoRecordAccess newInner field resultType, ctx1 )

        Mono.MonoRecordUpdate record updates resultType ->
            let
                ( newRecord, ctx1 ) =
                    goExpr ctx record

                ( newUpdates, ctx2 ) =
                    goNamedList ctx1 updates
            in
            ( Mono.MonoRecordUpdate newRecord newUpdates resultType, ctx2 )

        Mono.MonoTupleCreate region elements resultType ->
            let
                ( newElements, ctx1 ) =
                    Mono.tupleMapAccum (\e c -> goExpr c e) ctx elements
            in
            ( Mono.MonoTupleCreate region newElements resultType, ctx1 )

        Mono.MonoLiteral _ _ ->
            ( expr, ctx )

        Mono.MonoVarLocal _ _ ->
            ( expr, ctx )

        Mono.MonoVarGlobal _ _ _ ->
            ( expr, ctx )

        Mono.MonoVarKernel _ _ _ _ _ ->
            ( expr, ctx )

        Mono.MonoUnit ->
            ( expr, ctx )

        Mono.MonoAccessorValue _ _ _ ->
            ( expr, ctx )


{-| Stamps the calls in each expression of a list, in order.
-}
goList : StampCtx -> List Mono.MonoExpr -> ( List Mono.MonoExpr, StampCtx )
goList ctx items =
    case items of
        [] ->
            ( [], ctx )

        e :: rest ->
            let
                ( e1, ctx1 ) =
                    goExpr ctx e

                ( rest1, ctx2 ) =
                    goList ctx1 rest
            in
            ( e1 :: rest1, ctx2 )


{-| Stamps the calls in each named expression of a list, in order.
-}
goNamedList : StampCtx -> List ( a, Mono.MonoExpr ) -> ( List ( a, Mono.MonoExpr ), StampCtx )
goNamedList ctx items =
    case items of
        [] ->
            ( [], ctx )

        ( n, e ) :: rest ->
            let
                ( e1, ctx1 ) =
                    goExpr ctx e

                ( rest1, ctx2 ) =
                    goNamedList ctx1 rest
            in
            ( ( n, e1 ) :: rest1, ctx2 )


{-| Stamps the calls in each capture expression of a closure, in order.
-}
goCaptures : StampCtx -> List ( a, Mono.MonoExpr, b ) -> ( List ( a, Mono.MonoExpr, b ), StampCtx )
goCaptures ctx items =
    case items of
        [] ->
            ( [], ctx )

        ( n, e, t ) :: rest ->
            let
                ( e1, ctx1 ) =
                    goExpr ctx e

                ( rest1, ctx2 ) =
                    goCaptures ctx1 rest
            in
            ( ( n, e1, t ) :: rest1, ctx2 )


{-| Stamps the calls in each condition and branch of an `if`, in order.
-}
goBranches : StampCtx -> List ( Mono.MonoExpr, Mono.MonoExpr ) -> ( List ( Mono.MonoExpr, Mono.MonoExpr ), StampCtx )
goBranches ctx branches =
    case branches of
        [] ->
            ( [], ctx )

        ( c, t ) :: rest ->
            let
                ( c1, ctx1 ) =
                    goExpr ctx c

                ( t1, ctx2 ) =
                    goExpr ctx1 t

                ( rest1, ctx3 ) =
                    goBranches ctx2 rest
            in
            ( ( c1, t1 ) :: rest1, ctx3 )


{-| Stamps the calls in a case's jump bodies, in order.
-}
goJumps : StampCtx -> List ( Int, Mono.MonoExpr ) -> ( List ( Int, Mono.MonoExpr ), StampCtx )
goJumps =
    goNamedList


{-| Stamps the calls in a let definition's expression.
-}
goDef : StampCtx -> Mono.MonoDef -> ( Mono.MonoDef, StampCtx )
goDef ctx def =
    case def of
        Mono.MonoDef name e ->
            let
                ( e1, ctx1 ) =
                    goExpr ctx e
            in
            ( Mono.MonoDef name e1, ctx1 )

        Mono.MonoTailDef name params e ->
            let
                ( e1, ctx1 ) =
                    goExpr ctx e
            in
            ( Mono.MonoTailDef name params e1, ctx1 )


{-| Stamps the calls in a decision tree's inline leaves.
-}
goDecider : StampCtx -> Mono.Decider Mono.MonoChoice -> ( Mono.Decider Mono.MonoChoice, StampCtx )
goDecider ctx decider =
    case decider of
        Mono.Leaf choice ->
            let
                ( c1, ctx1 ) =
                    goChoice ctx choice
            in
            ( Mono.Leaf c1, ctx1 )

        Mono.Chain testChain success failure ->
            let
                ( s1, ctx1 ) =
                    goDecider ctx success

                ( f1, ctx2 ) =
                    goDecider ctx1 failure
            in
            ( Mono.Chain testChain s1 f1, ctx2 )

        Mono.FanOut path edges fallback ->
            let
                ( edges1, ctx1 ) =
                    goNonemptyEdges ctx edges

                ( fb1, ctx2 ) =
                    goDecider ctx1 fallback
            in
            ( Mono.FanOut path edges1 fb1, ctx2 )


{-| Stamps the calls in each subtree of a fan-out, in order.
-}
goNonemptyEdges : StampCtx -> NE.Nonempty ( a, Mono.Decider Mono.MonoChoice ) -> ( NE.Nonempty ( a, Mono.Decider Mono.MonoChoice ), StampCtx )
goNonemptyEdges ctx (NE.Nonempty ( t, d ) rest) =
    let
        ( d1, ctx1 ) =
            goDecider ctx d

        ( rest1, ctx2 ) =
            goEdges ctx1 rest
    in
    ( NE.Nonempty ( t, d1 ) rest1, ctx2 )


{-| Stamps the calls in each subtree of a list of fan-out edges, in order.
-}
goEdges : StampCtx -> List ( a, Mono.Decider Mono.MonoChoice ) -> ( List ( a, Mono.Decider Mono.MonoChoice ), StampCtx )
goEdges ctx edges =
    case edges of
        [] ->
            ( [], ctx )

        ( t, d ) :: rest ->
            let
                ( d1, ctx1 ) =
                    goDecider ctx d

                ( rest1, ctx2 ) =
                    goEdges ctx1 rest
            in
            ( ( t, d1 ) :: rest1, ctx2 )


{-| Stamps the calls in a decision-tree leaf's inline expression.
-}
goChoice : StampCtx -> Mono.MonoChoice -> ( Mono.MonoChoice, StampCtx )
goChoice ctx choice =
    case choice of
        Mono.Inline e ->
            let
                ( e1, ctx1 ) =
                    goExpr ctx e
            in
            ( Mono.Inline e1, ctx1 )

        Mono.Jump _ ->
            ( choice, ctx )


{-| Decides one call whose callee and arguments are already done, returning the
call, stamped, rewritten or unchanged, and the updated context.

The head annotation of the callee's type picks the path. For an `LSet` of one
member that is in the index, `resolveRepresentative` decides, and a stamp names
the chosen instance; a declined call keeps its `CallInfo` and is counted. For an
`LSet` of one member that is not in the index, `postSettleTarget` decides:
`PsStamp` replaces the callee by a `MonoVarGlobal` of the chosen specialization,
keeping the arguments and the `CallInfo`; `PsStampPap` stamps the call with the
global's specialization; and any other outcome leaves the call as it was and
counts it in `declinedNoInstance`. Any other annotation leaves the call as it
was.

-}
stampCall : StampCtx -> Region -> Mono.MonoExpr -> List Mono.MonoExpr -> Mono.MonoType -> Mono.CallInfo -> ( Mono.MonoExpr, StampCtx )
stampCall ctx region func args resultType callInfo =
    case Mono.typeOf func of
        Mono.MFunction (Mono.LSet [ m ]) fargs fret ->
            stampSingletonCall ctx region func args resultType callInfo m (List.map Hash.value fargs) (Hash.value fret)

        calleeType ->
            stampUnresolvedCall ctx region func args resultType callInfo (Mono.headAnno calleeType)


{-| Returns the shape of a call of `func` when `func` is a template kernel, a kernel
function whose call code generation can replace by code that calls the function
argument directly. The shape is the position of that argument, the number of
arguments the kernel applies it to, and the number of arguments the kernel
itself takes.

The template kernels are those `jsArrayTemplate`, `stringTemplate` and
`listTemplate` name, and elm/parser's `isSubChar`. A `JsArray` one is also
recognized through a global of the module `Elm.JsArray`, and a `List` one
through a global of elm/core's `List`.

-}
templateKernel : Reads.SpecTable ( Name, Name ) -> Mono.MonoExpr -> Reads.Read Template
templateKernel templates func =
    case templateName templates func of
        Reads.Known ( home, name ) ->
            case templateOf home name of
                Just template ->
                    Reads.Known template

                Nothing ->
                    Reads.Absent

        Reads.Absent ->
            Reads.Absent

        Reads.NotLoaded miss ->
            Reads.NotLoaded miss


{-| The shape of a call of a template kernel, as `templateKernel` describes, and its name for the census, such as `JsArray.map`,
`String.foldl`, `Parser.isSubChar` or `List.map2`.
-}
type alias Template =
    { label : String
    , callbackIndex : Int
    , appArity : Int
    , kernelArity : Int
    }


{-| Returns the kernel module and the name that a callee stands for, if it is a kernel function or a global that `templates` has.
-}
templateName : Reads.SpecTable ( Name, Name ) -> Mono.MonoExpr -> Reads.Read ( Name, Name )
templateName templates func =
    case func of
        Mono.MonoVarKernel _ _ home name _ ->
            Reads.Known ( home, name )

        Mono.MonoVarGlobal _ specId _ ->
            Reads.ofSpec specId templates

        _ ->
            Reads.Absent


{-| Returns the kernel module and the name that a global stands for: a function of the module `Elm.JsArray`, or of elm/core's
`List`.
-}
templateNameOf : Mono.Global -> Maybe ( Name, Name )
templateNameOf global =
    case global of
        Mono.Global (ModuleName.Canonical _ "Elm.JsArray") name ->
            Just ( "JsArray", name )

        Mono.Global (ModuleName.Canonical pkg "List") name ->
            if pkg == Pkg.core then
                Just ( "List", name )

            else
                Nothing

        _ ->
            Nothing


{-| Returns the shape of a call of the function `name` of the kernel module `home`, if it is a template kernel.
-}
templateOf : Name -> Name -> Maybe Template
templateOf home name =
    let
        shape : Maybe { callbackIndex : Int, appArity : Int, kernelArity : Int }
        shape =
            case home of
                "JsArray" ->
                    jsArrayTemplate name

                "String" ->
                    stringTemplate name

                "Parser" ->
                    if name == "isSubChar" then
                        Just { callbackIndex = 0, appArity = 1, kernelArity = 3 }

                    else
                        Nothing

                "List" ->
                    listTemplate name

                _ ->
                    Nothing
    in
    Maybe.map
        (\{ callbackIndex, appArity, kernelArity } ->
            { label = home ++ "." ++ name, callbackIndex = callbackIndex, appArity = appArity, kernelArity = kernelArity }
        )
        shape


{-| Returns the shape (`templateKernel`) of a call of a `List` template kernel, by
the kernel's name.
-}
listTemplate : String -> Maybe { callbackIndex : Int, appArity : Int, kernelArity : Int }
listTemplate name =
    case name of
        "map2" ->
            Just { callbackIndex = 0, appArity = 2, kernelArity = 3 }

        "map3" ->
            Just { callbackIndex = 0, appArity = 3, kernelArity = 4 }

        "map4" ->
            Just { callbackIndex = 0, appArity = 4, kernelArity = 5 }

        "map5" ->
            Just { callbackIndex = 0, appArity = 5, kernelArity = 6 }

        "sortWith" ->
            Just { callbackIndex = 0, appArity = 2, kernelArity = 2 }

        _ ->
            Nothing


{-| Returns the shape (`templateKernel`) of a call of a `String` template kernel, by
the kernel's name.
-}
stringTemplate : String -> Maybe { callbackIndex : Int, appArity : Int, kernelArity : Int }
stringTemplate name =
    case name of
        "foldl" ->
            Just { callbackIndex = 0, appArity = 2, kernelArity = 3 }

        "foldr" ->
            Just { callbackIndex = 0, appArity = 2, kernelArity = 3 }

        "any" ->
            Just { callbackIndex = 0, appArity = 1, kernelArity = 2 }

        "all" ->
            Just { callbackIndex = 0, appArity = 1, kernelArity = 2 }

        "map" ->
            Just { callbackIndex = 0, appArity = 1, kernelArity = 2 }

        "filter" ->
            Just { callbackIndex = 0, appArity = 1, kernelArity = 2 }

        _ ->
            Nothing


{-| Returns the shape (`templateKernel`) of a call of a `JsArray` template kernel, by
the kernel's name.
-}
jsArrayTemplate : String -> Maybe { callbackIndex : Int, appArity : Int, kernelArity : Int }
jsArrayTemplate name =
    case Just name of
        Just "map" ->
            Just { callbackIndex = 0, appArity = 1, kernelArity = 2 }

        Just "indexedMap" ->
            Just { callbackIndex = 0, appArity = 2, kernelArity = 3 }

        Just "initialize" ->
            Just { callbackIndex = 2, appArity = 1, kernelArity = 3 }

        Just "foldl" ->
            Just { callbackIndex = 0, appArity = 2, kernelArity = 3 }

        Just "foldr" ->
            Just { callbackIndex = 0, appArity = 2, kernelArity = 3 }

        _ ->
            Nothing


{-| Sets `callbackStamp` on `expr` when it is a call of a template kernel
(`templateKernel`) with all of the kernel's arguments, to what
`callbackVerdict` proves about the callback argument, and counts the outcome.
Any other expression is returned as it was.
-}
stampCallbackArg : StampCtx -> Mono.MonoExpr -> ( Mono.MonoExpr, StampCtx )
stampCallbackArg ctx expr =
    case expr of
        Mono.MonoCall region func args resultType callInfo ->
            case templateKernel ctx.tables.templates func of
                Reads.Known template ->
                    case ( List.length args == template.kernelArity, List.head (List.drop template.callbackIndex args) ) of
                        ( True, Just callback ) ->
                            let
                                ( verdict, ctx1 ) =
                                    callbackVerdict callback template.appArity ctx
                            in
                            ( Mono.MonoCall region func args resultType { callInfo | callbackStamp = verdict.stamp }
                            , countCallback template.label verdict (countStamp verdict.stamp ctx1)
                            )

                        _ ->
                            ( expr, ctx )

                Reads.Absent ->
                    ( expr, ctx )

                Reads.NotLoaded miss ->
                    ( expr, noteMiss miss ctx )

        _ ->
            ( expr, ctx )


{-| Counts what the callback argument of a template kernel was stamped with.
-}
countStamp : Maybe Mono.CallbackStamp -> StampCtx -> StampCtx
countStamp stamp ctx =
    let
        stats =
            ctx.stats
    in
    { ctx
        | stats =
            case stamp of
                Just (Mono.CallbackLambda _ _ _) ->
                    { stats | callbackStamped = stats.callbackStamped + 1 }

                Just (Mono.CallbackSpec _) ->
                    { stats | callbackSpec = stats.callbackSpec + 1 }

                Just (Mono.CallbackPap _ _) ->
                    { stats | callbackSpec = stats.callbackSpec + 1 }

                Nothing ->
                    { stats | callbackDeclined = stats.callbackDeclined + 1 }
    }


{-| Counts the outcome for a callback of the template with this name.
-}
countCallback : String -> CallbackVerdict -> StampCtx -> StampCtx
countCallback label verdict ctx =
    let
        stats =
            ctx.stats
    in
    { ctx | stats = { stats | templateCallbacks = bumpDictStr (label ++ "|" ++ verdict.outcome) stats.templateCallbacks } }


{-| What is proven about a template's callback: its stamp, if its code is proven, and the name of the outcome for the census.

`direct`, `lambda`, `spec` and `pap` mean that there is a stamp: from the callback expression itself, or from its type as a closure
instance, a specialization or a partial application of one. The other names,
from `verdictByType`, say why there is none.

-}
type alias CallbackVerdict =
    { stamp : Maybe Mono.CallbackStamp
    , outcome : String
    }


{-| Returns the verdict on `callback`, a function that is applied to `appArity`
arguments. The expression itself is
tried first (`directStamp`), and where that gives nothing, the lambda set
of its type (`verdictByType`). The context returned has the forwarder that the stamp names, if it is one.
-}
callbackVerdict : Mono.MonoExpr -> Int -> StampCtx -> ( CallbackVerdict, StampCtx )
callbackVerdict callback appArity ctx =
    let
        ( direct, ctx1 ) =
            directStamp callback appArity ctx
    in
    case direct of
        Reads.Known stamp ->
            ( { stamp = Just stamp, outcome = "direct" }, ctx1 )

        Reads.Absent ->
            verdictByType callback appArity ctx1

        Reads.NotLoaded miss ->
            verdictNotLoaded miss ctx1


{-| Writes the miss down and gives a verdict that is not used, since `stampNode` returns the miss with the node.
-}
verdictNotLoaded : Reads.Miss -> StampCtx -> ( CallbackVerdict, StampCtx )
verdictNotLoaded miss ctx =
    ( { stamp = Nothing, outcome = "notLoaded" }, noteMiss miss ctx )


{-| Returns the stamp of a callback written as a global, a kernel or a partial
application of one, as in `String.foldr (::)`, `List.map2 (+)` or
`List.map2 (add3 1)`, and `Absent` for any other expression.

A global gives its specialization, when that takes exactly `appArity`
parameters. A kernel gives its forwarder at the reference's type flattened to
`appArity` parameters (`forwarderOf`). A partial application of either gives a
`CallbackPap`, when what is applied takes exactly the arguments supplied and the `appArity` the template passes.

-}
directStamp : Mono.MonoExpr -> Int -> StampCtx -> ( Reads.Read Mono.CallbackStamp, StampCtx )
directStamp callback appArity ctx =
    case callback of
        Mono.MonoVarGlobal _ specId _ ->
            ( stampOfSpec specId appArity (\_ -> Mono.CallbackSpec specId) ctx, ctx )

        Mono.MonoVarKernel _ prefix home name t ->
            stampOfForwarder ( prefix, home, name ) appArity t (\forwarder -> Mono.CallbackSpec forwarder.specId) ctx

        Mono.MonoCall _ (Mono.MonoVarGlobal _ specId _) bound _ _ ->
            ( stampOfSpec specId
                (List.length bound + appArity)
                (\params -> Mono.CallbackPap specId (List.take (List.length bound) params))
                ctx
            , ctx
            )

        Mono.MonoCall _ (Mono.MonoVarKernel _ prefix home name t) bound _ _ ->
            stampOfForwarder ( prefix, home, name )
                (List.length bound + appArity)
                t
                (\forwarder -> Mono.CallbackPap forwarder.specId (List.take (List.length bound) forwarder.params))
                ctx

        _ ->
            ( Reads.Absent, ctx )


{-| Returns the stamp that `stampOf` makes from the types of a specialization's parameters, when it is callable and has exactly
`arity` of them.
-}
stampOfSpec : Mono.SpecId -> Int -> (List Mono.MonoType -> Mono.CallbackStamp) -> StampCtx -> Reads.Read Mono.CallbackStamp
stampOfSpec specId arity stampOf ctx =
    case Reads.ofSpec specId ctx.tables.signatures of
        Reads.Known ( params, _ ) ->
            if List.length params == arity then
                Reads.Known (stampOf params)

            else
                Reads.Absent

        Reads.Absent ->
            Reads.Absent

        Reads.NotLoaded miss ->
            Reads.NotLoaded miss


{-| Returns the stamp that `stampOf` makes from the forwarder of a kernel function, if it can have one (`forwarderOf`).
-}
stampOfForwarder : ( Name, Name, Name ) -> Int -> Mono.MonoType -> (Forwarder -> Mono.CallbackStamp) -> StampCtx -> ( Reads.Read Mono.CallbackStamp, StampCtx )
stampOfForwarder kernel arity tipe stampOf ctx =
    case forwarderOf kernel arity tipe ctx of
        ( Just forwarder, ctx1 ) ->
            ( Reads.Known (stampOf forwarder), ctx1 )

        ( Nothing, ctx1 ) ->
            ( Reads.Absent, ctx1 )


{-| Returns the verdict on a callback from the lambda set of its type.

It decides as `stampCall` does for a call with `appArity` arguments, with two
differences. The rules against `Char` captures and `Char` arguments of a partial
application do not apply. And a template calls the callback's code with all of
its parameters, so there is no stamp for an instance that is partially applied, or that takes only
the first stage of the arguments, nor for a specialization that
takes another number of parameters.

For a member with instances the outcome without a stamp is `lambda:<decline>` with the reason
`resolveRepresentative` gives, or `lambda:pap` or `lambda:staged` for an
instance the callback's arguments do not exactly fill. For another member
it is `noSpec`, `ambiguous`, `spec:arity` or `pap:arity` for a specialization
that takes another number of parameters, or the `reasonKey` of the reason
`postSettleTarget` gives. A lambda set of `n` members, `n` not one, gives
`multi:<n>`, another annotation `open`, and a type that is not a function
`notFunction`.

-}
verdictByType : Mono.MonoExpr -> Int -> StampCtx -> ( CallbackVerdict, StampCtx )
verdictByType callback appArity ctx =
    let
        without : String -> ( CallbackVerdict, StampCtx )
        without outcome =
            ( { stamp = Nothing, outcome = outcome }, ctx )

        lambda : Instances.Instance -> ( CallbackVerdict, StampCtx )
        lambda inst =
            ( { stamp = Just (Mono.CallbackLambda inst.lambdaId inst.topLevelSpec inst.captureTypes), outcome = "lambda" }, ctx )

        -- The type can match while the node takes only the first stage's
        -- arguments and returns a function for the rest.
        ofSpec : String -> Mono.SpecId -> Int -> Mono.CallbackStamp -> ( CallbackVerdict, StampCtx )
        ofSpec outcome specId arity stamp =
            case stampOfSpec specId arity (\_ -> stamp) ctx of
                Reads.Known _ ->
                    ( { stamp = Just stamp, outcome = outcome }, ctx )

                Reads.Absent ->
                    without (outcome ++ ":arity")

                Reads.NotLoaded miss ->
                    verdictNotLoaded miss ctx
    in
    case Mono.typeOf callback of
        (Mono.MFunction (Mono.LSet [ m ]) fargs fret) as calleeType ->
            case Reads.ofMember m ctx.tables.members of
                Reads.Known memberInfo ->
                    case resolveRepresentative calleeType (List.map Hash.value fargs) (Hash.value fret) appArity (allowCharCaptures memberInfo) of
                        Stamp inst ->
                            lambda inst

                        StampFlat inst ->
                            lambda inst

                        StampPap _ _ ->
                            without "lambda:pap"

                        StampStaged _ ->
                            without "lambda:staged"

                        Decline why _ ->
                            without ("lambda:" ++ why)

                Reads.Absent ->
                    case postSettleTarget m callback (List.length fargs) appArity { ctx | charOk = True } of
                        PsStamp specId _ ->
                            ofSpec "spec" specId appArity (Mono.CallbackSpec specId)

                        PsKernel kernel _ _ ->
                            case forwarderOf kernel appArity calleeType ctx of
                                ( Just forwarder, ctx1 ) ->
                                    ( { stamp = Just (Mono.CallbackSpec forwarder.specId), outcome = "spec" }, ctx1 )

                                ( Nothing, _ ) ->
                                    without "spec"

                        PsStampPap target ->
                            ofSpec "pap" target.specId (List.length target.captureTypes + appArity) (Mono.CallbackPap target.specId target.captureTypes)

                        PsNoSpec ->
                            without "noSpec"

                        PsAmbiguous _ ->
                            without "ambiguous"

                        PsNotCandidate why ->
                            without (reasonKey why)

                        PsNotLoaded miss ->
                            verdictNotLoaded miss ctx

                Reads.NotLoaded miss ->
                    verdictNotLoaded miss ctx

        Mono.MFunction (Mono.LSet ms) _ _ ->
            without ("multi:" ++ String.fromInt (List.length ms))

        Mono.MFunction _ _ _ ->
            without "open"

        _ ->
            without "notFunction"


{-| Returns `memberInfo` with every group marked as having no `Char` capture, which
lifts that rule of `resolveRepresentative` for a template callback.
-}
allowCharCaptures : Instances.MemberInfo -> Instances.MemberInfo
allowCharCaptures memberInfo =
    { memberInfo | buckets = Dict.map (\_ groups -> List.map (\g -> { g | charFree = True }) groups) memberInfo.buckets }


{-| Returns the reason of a `PsNotCandidate` without its per-site detail: `papChar`
for `g1absentp|papChar|k=1|site=1->1`, `g3over` for `g3over|2->3|unpeelable`.
-}
reasonKey : String -> String
reasonKey why =
    case String.split "|" why of
        "g1absentp" :: verdict :: _ ->
            verdict

        first :: _ ->
            first

        [] ->
            why


{-| Renders two lines of counts, each sorted from the largest down.
`[template-callee]` is `templateCallbacks`, the template callbacks by template
and outcome, and `[callsite-decline]` is `siteDeclines`, the singleton sites
`postSettleTarget` turned away, by reason.
-}
renderCallbackCensus : AbiCloningStats -> String
renderCallbackCensus stats =
    let
        byCount d =
            Dict.toList d
                |> List.sortBy (\( k, c ) -> ( negate c, k ))
                |> List.map (\( k, c ) -> k ++ "=" ++ String.fromInt c)
                |> String.join " "
    in
    "[template-callee] "
        ++ byCount stats.templateCallbacks
        ++ "\n[callsite-decline] "
        ++ byCount stats.siteDeclines


{-| Decides a call whose callee type's outermost arrow, from `fargs` to `fret`,
is annotated with the singleton set of member `m`, as `stampCall` describes.
-}
stampSingletonCall : StampCtx -> Region -> Mono.MonoExpr -> List Mono.MonoExpr -> Mono.MonoType -> Mono.CallInfo -> Int -> List Mono.MonoType -> Mono.MonoType -> ( Mono.MonoExpr, StampCtx )
stampSingletonCall ctx region func args resultType callInfo m fargs fret =
    let
        -- The call with a stamp, and what `count` counts for it.
        stamped : StampTarget -> (StampCtx -> StampCtx) -> ( Mono.MonoExpr, StampCtx )
        stamped target count =
            let
                ( stampedInfo, ctx1 ) =
                    stampInfo m target callInfo ctx
            in
            ( Mono.MonoCall region func args resultType stampedInfo, count ctx1 )
    in
    case Reads.ofMember m ctx.tables.members of
        Reads.Known memberInfo ->
            case resolveRepresentative (Mono.typeOf func) fargs fret (List.length args) memberInfo of
                Stamp inst ->
                    stamped (targetOf inst) (\c -> bumpHost "stamped" (countStats (\st -> { st | dispatchUpgraded = st.dispatchUpgraded + 1 }) c))

                StampFlat inst ->
                    stamped (targetOf inst)
                        (\c ->
                            bumpHost "stampedFlat"
                                (countStats
                                    (\st ->
                                        let
                                            iq =
                                                st.instQual
                                        in
                                        { st | dispatchUpgraded = st.dispatchUpgraded + 1, instQual = { iq | flatStamped = iq.flatStamped + 1 } }
                                    )
                                    c
                                )
                        )

                StampPap inst k ->
                    stamped
                        { captureTypes = inst.captureTypes ++ List.take k inst.paramTypes
                        , paramTypes = List.drop k inst.paramTypes
                        , returnType = inst.returnType
                        , lambdaId = inst.lambdaId
                        , specId = inst.topLevelSpec
                        , prefix = Just k
                        }
                        (countStats (\st -> { st | stampedPapPrefix = st.stampedPapPrefix + 1 }))

                StampStaged inst ->
                    stamped (targetOf inst) (countStats (\st -> { st | stampedStaged = st.stampedStaged + 1 }))

                Decline reason bump ->
                    let
                        ctxB =
                            bumpShape (Mono.typeOf func) fargs (List.length args) reason (bumpHost reason (bump ctx))

                        statsB =
                            ctxB.stats
                    in
                    ( Mono.MonoCall region func args resultType callInfo
                    , noteSite m
                        reason
                        (if ctxB.settings.report then
                            { ctxB
                                | stats =
                                    { statsB
                                        | declineByMember = bumpDict m statsB.declineByMember
                                        , memberReps = Dict.insert m (Instances.repsOf memberInfo) statsB.memberReps
                                    }
                            }

                         else
                            ctxB
                        )
                    )

        Reads.Absent ->
            case postSettleTarget m func (List.length fargs) (List.length args) ctx of
                PsStamp specId isCtor ->
                    let
                        stats1 =
                            ctx.stats

                        stats2 =
                            if isCtor then
                                let
                                    dp1 =
                                        stats1.devirtPost
                                in
                                { stats1 | devirtPost = { dp1 | ctor = dp1.ctor + 1 } }

                            else
                                let
                                    dp1 =
                                        stats1.devirtPost
                                in
                                { stats1 | devirtPost = { dp1 | fn = dp1.fn + 1 } }
                    in
                    ( Mono.MonoCall region
                        (Mono.MonoVarGlobal region specId (Mono.typeOf func))
                        args
                        resultType
                        callInfo
                    , { ctx | stats = stats2 }
                    )

                PsKernel ( prefix, home, name ) params ret ->
                    let
                        stats1 =
                            ctx.stats

                        dp1 =
                            stats1.devirtPost
                    in
                    ( Mono.MonoCall region
                        (Mono.MonoVarKernel region prefix home name (Mono.mFunction Mono.topWiden params ret))
                        args
                        resultType
                        callInfo
                    , { ctx | stats = { stats1 | devirtPost = { dp1 | fn = dp1.fn + 1 } } }
                    )

                PsNoSpec ->
                    let
                        statsN =
                            ctx.stats
                    in
                    ( Mono.MonoCall region func args resultType callInfo
                    , bumpHost "noInstanceNoSpec"
                        (bumpNoInstance
                            (let
                                dpN =
                                    statsN.devirtPost
                             in
                             { ctx | stats = { statsN | devirtPost = { dpN | noSpec = dpN.noSpec + 1 } } }
                            )
                        )
                    )

                PsAmbiguous n ->
                    let
                        statsA =
                            ctx.stats
                    in
                    ( Mono.MonoCall region func args resultType callInfo
                    , bumpHost ("noInstanceAmbiguous|" ++ String.fromInt n)
                        (bumpNoInstance
                            (let
                                dpA =
                                    statsA.devirtPost
                             in
                             { ctx | stats = { statsA | devirtPost = { dpA | ambiguous = dpA.ambiguous + 1 } } }
                            )
                        )
                    )

                PsStampPap target ->
                    -- The callee expression is kept as it is: the
                    -- bound arguments are read back out of it.
                    stamped
                        { captureTypes = target.captureTypes
                        , paramTypes = target.paramTypes
                        , returnType = target.returnType
                        , lambdaId = target.sentinel
                        , specId = Just target.specId
                        , prefix = Just target.k
                        }
                        (\c -> bumpHost "stampedPapGlobal" (countStats (\st -> { st | stampedPapGlobal = st.stampedPapGlobal + 1 }) c))

                PsNotCandidate why ->
                    let
                        statsD =
                            ctx.stats
                    in
                    ( Mono.MonoCall region func args resultType callInfo
                    , bumpAbsentL why
                        m
                        func
                        (List.length args)
                        (bumpNiGuard why
                            (bumpHost "noInstance"
                                (bumpNoInstance { ctx | stats = { statsD | siteDeclines = bumpDictStr (reasonKey why) statsD.siteDeclines } })
                            )
                        )
                    )

                PsNotLoaded miss ->
                    ( Mono.MonoCall region func args resultType callInfo, noteMiss miss ctx )

        Reads.NotLoaded miss ->
            ( Mono.MonoCall region func args resultType callInfo, noteMiss miss ctx )


{-| What a stamp names: the types of the captures, parameters and result, the lambda, the specialization that it is emitted as, if it
is one, and, for a partial application, the number of arguments it holds.
-}
type alias StampTarget =
    { captureTypes : List Mono.MonoType
    , paramTypes : List Mono.MonoType
    , returnType : Mono.MonoType
    , lambdaId : Mono.LambdaId
    , specId : Maybe Mono.SpecId
    , prefix : Maybe Int
    }


{-| Returns the target of a stamp that names an instance with all its parameters.
-}
targetOf : Instances.Instance -> StampTarget
targetOf inst =
    { captureTypes = inst.captureTypes
    , paramTypes = inst.paramTypes
    , returnType = inst.returnType
    , lambdaId = inst.lambdaId
    , specId = inst.topLevelSpec
    , prefix = Nothing
    }


{-| Returns the call's `CallInfo` with a stamp for member `m`, as `Compiler.IR.Mono` describes its fields.
-}
stampInfo : Int -> StampTarget -> Mono.CallInfo -> StampCtx -> ( Mono.CallInfo, StampCtx )
stampInfo m target callInfo ctx =
    case kindIdFor m ctx of
        ( Just kindId, ctx1 ) ->
            ( { callInfo
                | closureKind = Just (Mono.Known (Mono.ClosureKindId kindId))
                , captureAbi =
                    Just
                        { captureTypes = target.captureTypes
                        , paramTypes = target.paramTypes
                        , returnType = target.returnType
                        }
                , fastEvaluator = Just target.lambdaId
                , fastEvaluatorSpec = target.specId
                , fastPapPrefix =
                    if target.prefix == Nothing then
                        callInfo.fastPapPrefix

                    else
                        target.prefix
              }
            , ctx1
            )

        ( Nothing, ctx1 ) ->
            ( callInfo, ctx1 )


{-| Changes the statistics.
-}
countStats : (AbiCloningStats -> AbiCloningStats) -> StampCtx -> StampCtx
countStats count ctx =
    { ctx | stats = count ctx.stats }


{-| Leaves a call as it was whose callee type's head annotation, `anno`, is anything
but a singleton set, and counts it: under `report` for an `LSet`, an `LTop` or
an `LVar`, and always for an `LPartial`. On census an `LSet` is also counted in
`byHost` and `multiSites`. A callee type that is not a function has the head
annotation `Mono.topLegacy`.
-}
stampUnresolvedCall : StampCtx -> Region -> Mono.MonoExpr -> List Mono.MonoExpr -> Mono.MonoType -> Mono.CallInfo -> Mono.LambdaSetAnno -> ( Mono.MonoExpr, StampCtx )
stampUnresolvedCall ctx region func args resultType callInfo anno =
    case anno of
        Mono.LSet ms ->
            -- Any set but a singleton, including an empty one.
            let
                -- The representatives of each member that has instances.
                countMember : Int -> StampCtx -> StampCtx
                countMember member acc =
                    let
                        stats =
                            acc.stats

                        counted : AbiCloningStats
                        counted =
                            { stats | multiSetMembers = bumpDict member stats.multiSetMembers }
                    in
                    case Reads.ofMember member acc.tables.members of
                        Reads.Known mi ->
                            { acc | stats = { counted | memberReps = Dict.insert member (Instances.repsOf mi) counted.memberReps } }

                        Reads.Absent ->
                            { acc | stats = counted }

                        Reads.NotLoaded miss ->
                            noteMiss miss { acc | stats = counted }

                ctx1 : StampCtx
                ctx1 =
                    if ctx.settings.report then
                        List.foldl countMember
                            (countStats (\st -> { st | multiSetSiteHist = bumpDict (List.length ms) st.multiSetSiteHist }) ctx)
                            ms

                    else
                        ctx
            in
            ( Mono.MonoCall region func args resultType callInfo
            , bumpHost ("multi" ++ String.fromInt (List.length ms)) (noteMultiSite ms ctx1)
            )

        Mono.LTop _ ->
            let
                stats0 =
                    ctx.stats
            in
            ( Mono.MonoCall region func args resultType callInfo
            , if ctx.settings.report then
                { ctx | stats = { stats0 | topSiteShapes = bumpDictStr (calleeShape func) stats0.topSiteShapes } }

              else
                ctx
            )

        Mono.LPartial _ ->
            -- A lower bound: members it does not list may flow here too.
            let
                stats0p =
                    ctx.stats
            in
            ( Mono.MonoCall region func args resultType callInfo
            , let
                dp0 =
                    stats0p.devirtPost
              in
              { ctx | stats = { stats0p | devirtPost = { dp0 | partialDeclined = dp0.partialDeclined + 1 } } }
            )

        Mono.LVar _ ->
            let
                stats0 =
                    ctx.stats
            in
            ( Mono.MonoCall region func args resultType callInfo
            , if ctx.settings.report then
                { ctx | stats = { stats0 | varSiteShapes = bumpDictStr (calleeShape func) stats0.varSiteShapes } }

              else
                ctx
            )


{-| Records, on census, a declined call that supplies more arguments than its
callee type's first stage, `fargs`, takes, in the `shape` tally, keyed
`<firstStage>-><argCount>|exact|<reason>` when `peelStages` lands exactly on
the argument count and with `miss` in place of `exact` when it does not.
-}
bumpShape : Mono.MonoType -> List Mono.MonoType -> Int -> String -> StampCtx -> StampCtx
bumpShape calleeType fargs argCount reason ctx =
    if not ctx.settings.census || argCount <= List.length fargs then
        ctx

    else
        let
            key =
                String.fromInt (List.length fargs)
                    ++ "->"
                    ++ String.fromInt argCount
                    ++ "|"
                    ++ (case peelStages argCount calleeType of
                            Just _ ->
                                "exact"

                            Nothing ->
                                "miss"
                       )
                    ++ "|"
                    ++ reason

            st =
                ctx.stats

            iq =
                st.instQual
        in
        { ctx | stats = { st | instQual = { iq | shape = bumpDictStr key iq.shape } } }


{-| Records, on census, a site that `postSettleTarget` turned away with the reason
`why`: a `T|` row (`noteSite`) and, when `why` is `g1absentl`, a lambda member
with no origin, five more rows in the `absentL` tally. They are `M|` with the
member id, `S|` with the callee's form and the argument count, `H|` with the
host, its SpecId and the callee's form, `K|` with the shape of the member's
interned key, and `R|` with how many closures made from the member's source
lambda carry this member, another member, or none.
-}
bumpAbsentL : String -> Int -> Mono.MonoExpr -> Int -> StampCtx -> StampCtx
bumpAbsentL why m func argCount ctx0 =
    let
        ctx =
            noteSite m ("ni:" ++ why) ctx0
    in
    if not ctx.settings.census || why /= "g1absentl" then
        ctx

    else
        let
            st =
                ctx.stats

            iq =
                st.instQual

            shape =
                calleeShape func

            ( key, ctx1 ) =
                memberText m ctx

            ( keyShape, raw ) =
                case String.split "|" key of
                    "l" :: r :: rest ->
                        ( "l|R|"
                            ++ (case rest of
                                    q :: _ ->
                                        if String.all Char.isDigit q then
                                            "spec"

                                        else
                                            "layout"

                                    [] ->
                                        "?"
                               )
                            ++ (if List.any (String.startsWith "#") rest then
                                    "|inst"

                                else
                                    ""
                               )
                        , String.toInt r
                        )

                    _ ->
                        ( key, Nothing )

            ( sourceRow, ctx2 ) =
                case raw of
                    Nothing ->
                        ( "noRaw", ctx1 )

                    Just r ->
                        case Reads.ofMember r ctx1.tables.closuresOf of
                            Reads.Known members ->
                                let
                                    eq =
                                        List.length (List.filter (\x -> x == Just m) members)

                                    none =
                                        List.length (List.filter (\x -> x == Nothing) members)
                                in
                                ( "closures="
                                    ++ String.fromInt (List.length members)
                                    ++ "|sameMember="
                                    ++ String.fromInt eq
                                    ++ "|otherMember="
                                    ++ String.fromInt (List.length members - eq - none)
                                    ++ "|noMember="
                                    ++ String.fromInt none
                                , ctx1
                                )

                            Reads.Absent ->
                                ( "closures=0", ctx1 )

                            Reads.NotLoaded miss ->
                                ( "", noteMiss miss ctx1 )

            d1 =
                bumpDictStr ("M|" ++ String.fromInt m) iq.absentL

            d2 =
                bumpDictStr ("S|" ++ shape ++ "|" ++ String.fromInt argCount) d1

            d3 =
                bumpDictStr ("H|" ++ ctx.hostGlobal ++ "|" ++ String.fromInt ctx.hostSpecId ++ "|" ++ shape) d2

            d4 =
                bumpDictStr ("K|" ++ keyShape) d3

            d5 =
                bumpDictStr ("R|" ++ sourceRow) d4
        in
        { ctx2 | stats = { st | instQual = { iq | absentL = d5 } } }


{-| Records, on census, one `T|<host>|<specId>|<member>|<outcome>` row in the
`absentL` tally.
-}
noteSite : Int -> String -> StampCtx -> StampCtx
noteSite m outcome ctx =
    if not ctx.settings.census then
        ctx

    else
        let
            st =
                ctx.stats

            iq =
                st.instQual
        in
        { ctx
            | stats =
                { st
                    | instQual =
                        { iq
                            | absentL =
                                bumpDictStr
                                    ("T|" ++ ctx.hostGlobal ++ "|" ++ String.fromInt ctx.hostSpecId ++ "|" ++ String.fromInt m ++ "|" ++ outcome)
                                    iq.absentL
                        }
                }
        }


{-| Records, on census, a site that `postSettleTarget` turned away as `<host>|<why>`
in the `niGuard` tally, where `why` is the reason it gave.
-}
bumpNiGuard : String -> StampCtx -> StampCtx
bumpNiGuard why ctx =
    if not ctx.settings.census then
        ctx

    else
        let
            st =
                ctx.stats

            iq =
                st.instQual
        in
        { ctx | stats = { st | instQual = { iq | niGuard = bumpDictStr (ctx.hostGlobal ++ "|" ++ why) iq.niGuard } } }


{-| Records, on census, one site's outcome as `<host>|<outcome>` in the `byHost`
tally.
-}
bumpHost : String -> StampCtx -> StampCtx
bumpHost outcome ctx =
    if not ctx.settings.census then
        ctx

    else
        let
            st =
                ctx.stats

            iq =
                st.instQual
        in
        { ctx | stats = { st | instQual = { iq | byHost = bumpDictStr (ctx.hostGlobal ++ "|" ++ outcome) iq.byHost } } }


{-| Adds one to the count at `k`, starting from zero.
-}
bumpDict : Int -> Dict Int Int -> Dict Int Int
bumpDict k d =
    Dict.update k (\v -> Just (Maybe.withDefault 0 v + 1)) d


{-| Adds one to the count at `k`, starting from zero.
-}
bumpDictStr : String -> Dict String Int -> Dict String Int
bumpDictStr k d =
    Dict.update k (\v -> Just (Maybe.withDefault 0 v + 1)) d


{-| Records, on census, a site whose set has other than one member in the
`multiSites` tally, keyed `<size>|<kinds>|<n>id|<identities>`: the number of
members, their distinct kind letters, and how many distinct code objects they
name followed by those names (`memberIdentityOf`).

Without the interned keys (`report`) a single `DISARMED` row is counted instead; because
every member would look like a distinct code object.

-}
noteMultiSite : List Int -> StampCtx -> StampCtx
noteMultiSite ms ctx =
    let
        count : String -> StampCtx -> StampCtx
        count key =
            countStats
                (\st ->
                    let
                        iq =
                            st.instQual
                    in
                    { st | instQual = { iq | multiSites = bumpDictStr key iq.multiSites } }
                )
    in
    if not ctx.settings.census then
        ctx

    else if not ctx.settings.report then
        count "DISARMED|set ECO_REPORT_LSS=1 too" ctx

    else
        let
            ( texts, ctx1 ) =
                List.foldl (\m ( acc, c ) -> Tuple.mapFirst (\text -> ( m, text ) :: acc) (memberText m c)) ( [], ctx ) ms

            idents =
                distinctSorted (List.map memberIdentityOf texts)

            kinds =
                String.concat (distinctSorted (List.map (Tuple.second >> String.left 1) texts))
        in
        count
            (String.fromInt (List.length ms)
                ++ "|"
                ++ kinds
                ++ "|"
                ++ String.fromInt (List.length idents)
                ++ "id|"
                ++ String.join "," idents
            )
            ctx1


{-| Returns a member's interned key, or `"?"` when it has none, or `report` is off.
-}
memberText : Int -> StampCtx -> ( String, StampCtx )
memberText member ctx =
    if ctx.settings.report then
        case Reads.ofMember member ctx.tables.texts of
            Reads.Known text ->
                ( text, ctx )

            Reads.Absent ->
                ( "?", ctx )

            Reads.NotLoaded miss ->
                ( "?", noteMiss miss ctx )

    else
        ( "?", ctx )


{-| Returns the second `|`-separated field of a member's interned key, which names
the code object, so that `g|G|...` and `p|G|...` both give `G`. A key with one
field is returned whole, and a member with no key, whose text is `"?"`, gives that followed by its
number.
-}
memberIdentityOf : ( Int, String ) -> String
memberIdentityOf ( member, text ) =
    if text == "?" then
        "?" ++ String.fromInt member

    else
        case String.split "|" text of
            _ :: ident :: _ ->
                ident

            _ ->
                text


{-| Returns the distinct strings of `xs` in ascending order.
-}
distinctSorted : List String -> List String
distinctSorted xs =
    Dict.keys (List.foldl (\x d -> Dict.insert x () d) Dict.empty xs)


{-| Returns a short name for the form of a callee expression, used in census keys:
`local`, `recordAccess`, `callResult`, `global`, `kernel`, `closureLiteral`,
`case`, `if`, `let`, or `other`.
-}
calleeShape : Mono.MonoExpr -> String
calleeShape f =
    case f of
        Mono.MonoVarLocal _ _ ->
            "local"

        Mono.MonoRecordAccess _ _ _ ->
            "recordAccess"

        Mono.MonoCall _ _ _ _ _ ->
            "callResult"

        Mono.MonoVarGlobal _ _ _ ->
            "global"

        Mono.MonoVarKernel _ _ _ _ _ ->
            "kernel"

        Mono.MonoClosure _ _ _ ->
            "closureLiteral"

        Mono.MonoCase _ _ _ _ _ ->
            "case"

        Mono.MonoIf _ _ _ ->
            "if"

        Mono.MonoLet _ _ _ ->
            "let"

        _ ->
            "other"


{-| The verdict for a singleton site whose member is in the index: which instance to
stamp and how, or why not.

`Stamp` is a site that supplies exactly the arguments its callee type's first
stage takes, where a group has that parameter and return layout.

`StampFlat` is a site that supplies more arguments than its callee type's first
stage, where the curried type flattened to that many parameters matches a
group. Its stamp is the same as `Stamp`'s.

`StampStaged` is a site that supplies more arguments than its callee type's
first stage, where only that first stage matches a group. Its stamp is the same
as `Stamp`'s, so the call supplies more arguments than the stamp's `captureAbi`
lists.

`StampPap` carries an instance and a count `k`: the callee value is that
instance partially applied to `k` arguments.

`Decline` carries the reason, which the census keys use, and the function that
counts the decline.

-}
type Resolution
    = Stamp Instances.Instance
    | StampPap Instances.Instance Int
    | StampStaged Instances.Instance
    | StampFlat Instances.Instance
    | Decline String (StampCtx -> StampCtx)


{-| Chooses the stamp for a call with `argCount` arguments to a member through a
callee of type `calleeType`, whose outermost arrow takes `fargs` to `fret`, or
declines.

A blocked member declines. Otherwise `argCount` is compared with the number of
parameters the outermost arrow takes. Fewer decline. Exactly that many look for the
group with the same parameter and return layout, and failing that for a
partial application (`resolvePapSuffix`). More look first for a group matching
the type flattened to `argCount` parameters (`flattenedResolution`), then for
one matching the first stage alone (`resolveStagedFirstStage`).

A matching group is stamped only when it is marked `charFree`, its capture
types agree and its fingerprints agree, and each failure is a decline of its
own, checked in that order.

-}
resolveRepresentative : Mono.MonoType -> List Mono.MonoType -> Mono.MonoType -> Int -> Instances.MemberInfo -> Resolution
resolveRepresentative calleeType fargs fret argCount memberInfo =
    if memberInfo.blocked then
        Decline "blocked" bumpBlocked

    else if argCount < List.length fargs then
        Decline "arityUnder" bumpShapeArityUnder

    else if argCount > List.length fargs then
        -- A curried callee type may be applied flat: try it
        -- peeled to the argument count first.
        case flattenedResolution argCount calleeType memberInfo of
            Just resolution ->
                resolution

            Nothing ->
                resolveStagedFirstStage fargs fret memberInfo

    else
        -- Every group whose representative matches the site exactly is filed
        -- in the site's own bucket: `eqLayout` implies equal
        -- `shallowLayoutKey`s, so equal
        -- `siteFingerprint`s. Scanning every bucket in key order therefore finds
        -- the same first match as scanning the site's bucket, without building
        -- the site's key; it is built only on a miss, to count it.
        case resolveInGroups fargs fret argCount (List.concat (Dict.values memberInfo.buckets)) of
            Just resolution ->
                resolution

            Nothing ->
                if Dict.member (Instances.siteFingerprint fargs fret) memberInfo.buckets then
                    resolvePapSuffix fargs fret argCount memberInfo bumpShapeLayout

                else
                    resolvePapSuffix fargs fret argCount memberInfo bumpShapeBucketMiss


{-| Returns the verdict for the first group in `groups` whose representative has
exactly the site's parameter and return layout, or `Nothing` when none has.
-}
resolveInGroups : List Mono.MonoType -> Mono.MonoType -> Int -> List Instances.LayoutGroup -> Maybe Resolution
resolveInGroups fargs fret argCount groups =
    case groups of
        [] ->
            Nothing

        g :: rest ->
            if g.paramCount == argCount && Instances.eqLayoutLists g.rep.paramTypes fargs && Mono.eqLayout g.rep.returnType fret then
                Just
                    (if not g.charFree then
                        Decline "char" bumpShapeChar

                     else if not g.unanimous then
                        Decline "abiMismatch" bumpAbiMismatch

                     else if g.fpUnanimous then
                        Stamp g.rep

                     else
                        Decline "bodyMismatch" bumpBodyMismatch
                    )

            else
                resolveInGroups fargs fret argCount rest


{-| Chooses a stamp for a call supplying more arguments than its callee type's
first stage, from a group matching that first stage, `fargs` to `fret`. It
declines as `arityOver` when no group matches.
-}
resolveStagedFirstStage : List Mono.MonoType -> Mono.MonoType -> Instances.MemberInfo -> Resolution
resolveStagedFirstStage fargs fret memberInfo =
    case Dict.get (Instances.siteFingerprint fargs fret) memberInfo.buckets of
        Nothing ->
            Decline "arityOver" bumpShapeArityOver

        Just groups ->
            stagedScan fargs fret groups


{-| Returns the verdict for the first group in `groups` matching `fargs` and
`fret`, with the same checks as `resolveInGroups`, or an `arityOver` decline.
-}
stagedScan : List Mono.MonoType -> Mono.MonoType -> List Instances.LayoutGroup -> Resolution
stagedScan fargs fret groups =
    case groups of
        [] ->
            Decline "arityOver" bumpShapeArityOver

        g :: rest ->
            if g.paramCount == List.length fargs && Instances.eqLayoutLists g.rep.paramTypes fargs && Mono.eqLayout g.rep.returnType fret then
                if not g.charFree then
                    Decline "char" bumpShapeChar

                else if not g.unanimous then
                    Decline "abiMismatch" bumpAbiMismatch

                else if g.fpUnanimous then
                    StampStaged g.rep

                else
                    Decline "bodyMismatch" bumpBodyMismatch

            else
                stagedScan fargs fret rest


{-| Flattens a curried function type until exactly `want` parameters have been
collected, and returns them with the type that remains after them.

The parameters are taken a whole stage at a time, so the result is `Nothing`
when a stage would take the count past `want`, and also when the type stops
being a function first. The annotations of the arrows flattened away are
dropped.

-}
peelStages : Int -> Mono.MonoType -> Maybe ( List Mono.MonoType, Mono.MonoType )
peelStages want ty =
    peelGo want 0 [] ty


{-| Continues `peelStages` with `have` parameters collected so far, held in `acc`
one list per stage, in reverse.
-}
peelGo : Int -> Int -> List (List (Hashed Mono.MonoType)) -> Mono.MonoType -> Maybe ( List Mono.MonoType, Mono.MonoType )
peelGo want have acc ty =
    case ty of
        Mono.MFunction _ params ret ->
            let
                have1 =
                    have + List.length params

                acc1 =
                    params :: acc
            in
            if have1 == want then
                Just ( List.map Hash.value (List.concat (List.reverse acc1)), Hash.value ret )

            else if have1 > want then
                Nothing

            else
                peelGo want have1 acc1 (Hash.value ret)

        _ ->
            Nothing


{-| Chooses a stamp for a call supplying more arguments than its callee type's
first stage, by flattening the callee type to `argCount` parameters, or returns
`Nothing` when the type does not flatten to exactly that count or no group has
that layout.

Unlike the exact path it never looks for a partial application: its stamp says
the call supplies every parameter the instance takes.

-}
flattenedResolution : Int -> Mono.MonoType -> Instances.MemberInfo -> Maybe Resolution
flattenedResolution argCount calleeType memberInfo =
    case peelStages argCount calleeType of
        Nothing ->
            Nothing

        Just ( flatArgs, flatRet ) ->
            case Dict.get (Instances.siteFingerprint flatArgs flatRet) memberInfo.buckets of
                Nothing ->
                    Nothing

                Just groups ->
                    flattenedScan argCount flatArgs flatRet groups


{-| Returns the verdict for the first group in `groups` matching the flattened
parameters and return, with the same checks as `resolveInGroups`, or `Nothing`
when no group matches.
-}
flattenedScan : Int -> List Mono.MonoType -> Mono.MonoType -> List Instances.LayoutGroup -> Maybe Resolution
flattenedScan argCount flatArgs flatRet groups =
    case groups of
        [] ->
            Nothing

        g :: rest ->
            if g.paramCount == argCount && Instances.eqLayoutLists g.rep.paramTypes flatArgs && Mono.eqLayout g.rep.returnType flatRet then
                Just
                    (if not g.charFree then
                        Decline "char" bumpShapeChar

                     else if not g.unanimous then
                        Decline "abiMismatch" bumpAbiMismatch

                     else if g.fpUnanimous then
                        StampFlat g.rep

                     else
                        Decline "bodyMismatch" bumpBodyMismatch
                    )

            else
                flattenedScan argCount flatArgs flatRet rest


{-| Looks for a group whose instance, partially applied to `k` arguments for some
`k` of at least one, takes the site's parameters and return: the parameters
after its first `k` match `fargs` and its return matches `fret`. All of the
member's groups are searched, in bucket-key order. `noMatch` counts the decline
when none matches.
-}
resolvePapSuffix : List Mono.MonoType -> Mono.MonoType -> Int -> Instances.MemberInfo -> (StampCtx -> StampCtx) -> Resolution
resolvePapSuffix fargs fret argCount memberInfo noMatch =
    papScan fargs fret argCount (List.concat (Dict.values memberInfo.buckets)) noMatch


{-| Returns the verdict for the group in `groups` with a matching partial
application. Groups that differ in their first parameters can match alike, and nothing
at the call says which of them it is, so where more than one matches none is taken.

Besides the checks `resolveInGroups` makes, none of the first `k`
parameter types may be `Char`, since a stamp lists them among the capture
types.

-}
papScan : List Mono.MonoType -> Mono.MonoType -> Int -> List Instances.LayoutGroup -> (StampCtx -> StampCtx) -> Resolution
papScan fargs fret argCount groups noMatch =
    let
        fits : Instances.LayoutGroup -> Bool
        fits g =
            (g.paramCount > argCount)
                && Instances.eqLayoutLists (List.drop (g.paramCount - argCount) g.rep.paramTypes) fargs
                && Mono.eqLayout g.rep.returnType fret
    in
    case List.filter fits groups of
        [] ->
            Decline "bucketOrLayoutMiss" noMatch

        [ g ] ->
            let
                k : Int
                k =
                    g.paramCount - argCount
            in
            if not g.charFree || List.any ((==) Mono.MChar) (List.take k g.rep.paramTypes) then
                -- The first k parameters sit in capture slots.
                Decline "char" bumpShapeChar

            else if not g.unanimous then
                Decline "abiMismatch" bumpAbiMismatch

            else if g.fpUnanimous then
                StampPap g.rep k

            else
                Decline "bodyMismatch" bumpBodyMismatch

        _ ->
            Decline "papAmbiguous" noMatch


{-| Returns the `ClosureKindId` number of member `m`, and records a `stamp` row for
the site on census. There is none when it is not loaded, and then it is noted.

The number is `m`'s entry in `kinds`. When the program gave no
numbers at all (`stableKinds`), it is the next unused one, which is then kept for `m`.

Crashes when `m` has the number of another stamped member, or when the program
gave numbers to some members but not to `m`. Choosing another number instead
would make it depend on the order members are stamped in.

-}
kindIdFor : Int -> StampCtx -> ( Maybe Int, StampCtx )
kindIdFor m ctx0 =
    let
        ctx : StampCtx
        ctx =
            noteSite m "stamp" ctx0

        given : GivenKinds
        given =
            ctx.kinds
    in
    if ctx.settings.stableKinds then
        case Reads.ofMember m ctx.tables.kinds of
            Reads.Known kid ->
                case Dict.get kid given.owners of
                    Just owner ->
                        if owner == m then
                            ( Just kid, ctx )

                        else
                            crash
                                ("AbiCloning.kindIdFor: members "
                                    ++ String.fromInt owner
                                    ++ " and "
                                    ++ String.fromInt m
                                    ++ " have the same closure kind "
                                    ++ String.fromInt kid
                                    ++ " (a stable member hash clash, NAME_001)"
                                )

                    Nothing ->
                        ( Just kid, { ctx | kinds = { given | owners = Dict.insert kid m given.owners } } )

            Reads.Absent ->
                crash
                    ("AbiCloning.kindIdFor: member "
                        ++ String.fromInt m
                        ++ " has no stable hash in lssMemberHashes (NAME_001)"
                    )

            Reads.NotLoaded miss ->
                ( Nothing, noteMiss miss ctx )

    else
        case Dict.get m given.numbers of
            Just kid ->
                ( Just kid, ctx )

            Nothing ->
                let
                    kid : Int
                    kid =
                        Dict.size given.numbers
                in
                ( Just kid, { ctx | kinds = { given | numbers = Dict.insert m kid given.numbers } } )


{-| Counts one site declined because its member is blocked.
-}
bumpBlocked : StampCtx -> StampCtx
bumpBlocked ctx =
    let
        stats =
            ctx.stats
    in
    { ctx | stats = { stats | declinedBlocked = stats.declinedBlocked + 1 } }


{-| The verdict for a singleton site whose member is not in the index.

`PsStamp` names the specialization to call directly, and says whether the
target is a constructor.

`PsKernel` names the kernel function to call directly, with its parameter and result
types there.

`PsNoSpec` is a site that passed the other checks but where no specialization of
the target has the callee's layout.

`PsAmbiguous` is a site where no single specialization can be chosen, and
carries how many have the callee's layout.

`PsNotCandidate` carries the census key of the check that turned the site away.

`PsStampPap` is a partial application of a global, to be stamped as
`PapTarget` describes.

`PsNotLoaded` is a site that cannot be decided, since something is not loaded.

-}
type PostSettleOutcome
    = PsStamp Mono.SpecId Bool
    | PsKernel ( Name, Name, Name ) (List Mono.MonoType) Mono.MonoType
    | PsNoSpec
    | PsAmbiguous Int
    | PsNotCandidate String
    | PsStampPap PapTarget
    | PsNotLoaded Reads.Miss


{-| What `papResolve` finds for a partial application of a global: the one
matching specialization, the number `k` of arguments the partial application
holds, and the specialization's parameter types split at `k`, the first `k` as
`captureTypes` since a global captures nothing of its own.

`sentinel` is a made-up lambda id that fills `fastEvaluator`. It is
`AnonymousLambda home (negate specId - 1)`, with `home` the global's
module, so it is negative and differs from one specialization to another. The
stamp names the specialization in `fastEvaluatorSpec`.

-}
type alias PapTarget =
    { specId : Mono.SpecId
    , k : Int
    , captureTypes : List Mono.MonoType
    , paramTypes : List Mono.MonoType
    , returnType : Mono.MonoType
    , sentinel : Mono.LambdaId
    }


{-| Decides a singleton site whose member `m` is not in the index, from the origin
the graph records for the member. `firstStage` is the number of parameters of
the callee type's outermost arrow.

A member with no recorded origin is turned away, with the first letter of its
interned key in the reason, or `?` when the key is not known. A partial
application of a global goes to `papResolve`, a kernel function to
`postSettleKernel`, and a global function, a constructor or a record accessor to
`postSettleLocal`. Each of them turns away a callee that is not a local
variable.

-}
postSettleTarget : Int -> Mono.MonoExpr -> Int -> Int -> StampCtx -> PostSettleOutcome
postSettleTarget m func firstStage argCount ctx =
    case Reads.ofMember m ctx.tables.origins of
        Reads.Known origin ->
            postSettleOrigin origin func firstStage argCount ctx

        Reads.Absent ->
            if ctx.settings.report then
                case Reads.ofMember m ctx.tables.texts of
                    Reads.Known text ->
                        PsNotCandidate ("g1absent" ++ String.left 1 text)

                    Reads.Absent ->
                        PsNotCandidate "g1absent?"

                    Reads.NotLoaded miss ->
                        PsNotLoaded miss

            else
                PsNotCandidate "g1absent?"

        Reads.NotLoaded miss ->
            PsNotLoaded miss


{-| Decides a singleton site whose member has this origin, as `postSettleTarget` describes.
-}
postSettleOrigin : Mono.MemberOrigin -> Mono.MonoExpr -> Int -> Int -> StampCtx -> PostSettleOutcome
postSettleOrigin origin func firstStage argCount ctx =
    case origin of
        Mono.OriginPap home name k fixed ->
            papResolve home name k fixed func firstStage argCount ctx

        Mono.OriginGlobal home name ->
            postSettleLocal (Mono.Global home name) False func firstStage argCount ctx

        Mono.OriginCtor home name ->
            postSettleLocal (Mono.Global home name) True func firstStage argCount ctx

        Mono.OriginKernel prefix home name ->
            postSettleKernel ( prefix, home, name ) func argCount ctx

        Mono.OriginAccessor field ->
            postSettleLocal (Mono.Accessor field) False func firstStage argCount ctx


{-| Decides a site whose member is the kernel `key` (prefix, home, name), called
with `argCount` arguments. The callee must be a local variable. The call is made to
the kernel function itself, at the callee type flattened to `argCount` parameters.
A type that does not flatten so (`peelKernel`) is turned away as
`g1kernelUnpeelable`.
-}
postSettleKernel : ( Name, Name, Name ) -> Mono.MonoExpr -> Int -> StampCtx -> PostSettleOutcome
postSettleKernel key func argCount ctx =
    case func of
        Mono.MonoVarLocal _ calleeType ->
            case peelKernel argCount calleeType of
                Just ( fargs, fret ) ->
                    PsKernel key fargs fret

                Nothing ->
                    PsNotCandidate "g1kernelUnpeelable"

        _ ->
            PsNotCandidate ("g2" ++ calleeShape func)


{-| Decides a site whose member is the global function, record accessor or
constructor `target` (`isCtor` is `True` for a constructor). It is a candidate
only when the callee is a local variable, and `postSettleArity` then checks the
argument count.
-}
postSettleLocal : Mono.Global -> Bool -> Mono.MonoExpr -> Int -> Int -> StampCtx -> PostSettleOutcome
postSettleLocal target isCtor func firstStage argCount ctx =
    case func of
        Mono.MonoVarLocal _ calleeType ->
            postSettleArity target isCtor calleeType firstStage argCount ctx

        _ ->
            PsNotCandidate ("g2" ++ calleeShape func)


{-| Decides a site whose member is the global `name` of module `home` partially
applied to `k` arguments: the stamp target when every check passes, and
otherwise the census key of the check that failed.

The callee must be a local variable, and its type must flatten to exactly
`argCount` parameters (`peelStages`). The specializations of the global that
match are those whose node is callable (`signatureOf`), whose parameter
count is `k` plus the site's, and whose parameters after the first `k` and
return match the site's apart from arrow annotations. Exactly one must match: two
specializations of one global can share a layout, so picking one of several
would be a guess. So it is asked for all of them at once, and never for those that are loaded. Unless `charOk` is set, its first `k` parameters must not
include `Char`.

That exactly one matches must not be an accident of what the program uses, or a new
use of the global in another module would take the stamp away. So the declared type
must allow only one: `fixed` tells whether it fixes the types of the first `k`
parameters, and neither the site's parameters nor its return may contain an arrow,
since the same function type can have different lambda sets in two specializations.
These two checks come first and look at nothing but the site and the declaration.

The key is `g1absentp|<verdict>|k=<k>|site=<firstStage>-><argCount>`, where
`firstStage` is the number of parameters of the callee type's outermost arrow,
except for a callee that is not a local variable, keyed
`g1absentp|papCallee-<form>`.

-}
papResolve : ModuleName.Canonical -> Name -> Int -> Bool -> Mono.MonoExpr -> Int -> Int -> StampCtx -> PostSettleOutcome
papResolve home name k fixed func firstStage argCount ctx =
    let
        no reason =
            PsNotCandidate ("g1absentp|" ++ reason ++ "|k=" ++ String.fromInt k ++ "|site=" ++ String.fromInt firstStage ++ "->" ++ String.fromInt argCount)
    in
    case func of
        Mono.MonoVarLocal _ calleeType ->
            case peelStages argCount calleeType of
                Nothing ->
                    no "unpeelable"

                Just ( fargs, fret ) ->
                    if not fixed then
                        no "papNotFixed"

                    else if List.any hasArrow (fret :: fargs) then
                        no "papHasArrow"

                    else
                        case Reads.ofGlobal home name ctx.tables.candidates of
                            Reads.Known candidates ->
                                case papMatches k fargs fret ctx.tables.signatures { fitting = [], someNotCallable = False } candidates of
                                    Reads.Known matches ->
                                        case matches.fitting of
                                            [ ( specId, params, ret ) ] ->
                                                if not ctx.charOk && List.any ((==) Mono.MChar) (List.take k params) then
                                                    no "papChar"

                                                else
                                                    PsStampPap
                                                        { specId = specId
                                                        , k = k
                                                        , captureTypes = List.take k params
                                                        , paramTypes = List.drop k params
                                                        , returnType = ret
                                                        , sentinel = Mono.AnonymousLambda home (negate specId - 1)
                                                        }

                                            [] ->
                                                if matches.someNotCallable then
                                                    no "papNonFn"

                                                else
                                                    no "papShapeMiss"

                                            _ ->
                                                no "papAmbiguous"

                                    Reads.Absent ->
                                        no "papShapeMiss"

                                    Reads.NotLoaded miss ->
                                        PsNotLoaded miss

                            Reads.Absent ->
                                no "papNoSpec"

                            Reads.NotLoaded miss ->
                                PsNotLoaded miss

        _ ->
            PsNotCandidate ("g1absentp|papCallee-" ++ calleeShape func)


{-| The specializations of a global that fit a site, with their parameters and return. `someNotCallable` says that the
global also has one that is not callable.
-}
type alias PapMatches =
    { fitting : List ( Mono.SpecId, List Mono.MonoType, Mono.MonoType )
    , someNotCallable : Bool
    }


{-| Returns which of `candidates` take `k` parameters and then `fargs`, and return `fret`, apart from arrow annotations.
It is not loaded when the signature of any of them is not, since that one could fit too. `found` has those before.
-}
papMatches : Int -> List Mono.MonoType -> Mono.MonoType -> Reads.SpecTable Signature -> PapMatches -> List Candidate -> Reads.Read PapMatches
papMatches k fargs fret signatures found candidates =
    case candidates of
        [] ->
            Reads.Known found

        candidate :: rest ->
            case Reads.ofSpec candidate.specId signatures of
                Reads.Known ( params, ret ) ->
                    papMatches k
                        fargs
                        fret
                        signatures
                        (if
                            (List.length params == k + List.length fargs)
                                && Instances.eqLayoutLists (List.drop k params) fargs
                                && Mono.eqLayout ret fret
                         then
                            { found | fitting = ( candidate.specId, params, ret ) :: found.fitting }

                         else
                            found
                        )
                        rest

                Reads.Absent ->
                    papMatches k fargs fret signatures { found | someNotCallable = True } rest

                Reads.NotLoaded miss ->
                    case papMatches k fargs fret signatures found rest of
                        Reads.Known _ ->
                            Reads.NotLoaded miss

                        Reads.Absent ->
                            Reads.NotLoaded miss

                        Reads.NotLoaded other ->
                            Reads.NotLoaded (Reads.both miss other)


{-| Tells whether a type has an arrow in it.
-}
hasArrow : Mono.MonoType -> Bool
hasArrow t =
    not (List.isEmpty (Mono.arrowAnnosInOrder t))


{-| Tells whether a parameter of a function type, of any of its stages, or its final result
has an arrow in it.
-}
passesFunctions : Mono.MonoType -> Bool
passesFunctions t =
    case t of
        Mono.MFunction _ params ret ->
            List.any (\p -> hasArrow (Hash.value p)) params || passesFunctions (Hash.value ret)

        _ ->
            hasArrow t


{-| The parameter types and return type of a callable node.
-}
type alias Signature =
    ( List Mono.MonoType, Mono.MonoType )


{-| Returns the signature of a node that is callable: a definition whose expression
is a closure, a tail function, or a constructor, whose parameters are its fields.
Returns `Nothing` for any other node.
-}
signatureOf : Mono.MonoNode -> Maybe Signature
signatureOf node =
    case node of
        Mono.MonoDefine (Mono.MonoClosure info body _) _ ->
            Just ( List.map Tuple.second info.params, Mono.typeOf body )

        Mono.MonoTailFunc params body _ ->
            Just ( List.map Tuple.second params, Mono.typeOf body )

        Mono.MonoCtor _ shape ty ->
            -- A constructor's parameters are its fields.
            Just ( shape.fieldTypes, Tuple.second (Mono.decomposeFunctionType ty) )

        _ ->
            Nothing


{-| Checks the argument count, `argCount`, of a call through a local variable of
type `calleeType`, and if the call qualifies picks the specialization of `target`
to call (`matchSpec`).

The call qualifies when `argCount` equals `firstStage`, the number of
parameters of the outermost arrow, which must be at least one, or is greater and the type
flattens to exactly `argCount` parameters. Either way the specialization is
matched against the unflattened callee type. Any other site is turned away as
`g3over` or `g3under`.

-}
postSettleArity : Mono.Global -> Bool -> Mono.MonoType -> Int -> Int -> StampCtx -> PostSettleOutcome
postSettleArity target isCtor calleeType firstStage argCount ctx =
    if firstStage >= 1 && firstStage == argCount then
        matchSpec target isCtor calleeType ctx

    else if argCount > firstStage then
        case peelStages argCount calleeType of
            Just _ ->
                matchSpec target isCtor calleeType ctx

            Nothing ->
                PsNotCandidate
                    ("g3over|"
                        ++ String.fromInt firstStage
                        ++ "->"
                        ++ String.fromInt argCount
                        ++ "|unpeelable"
                    )

    else
        PsNotCandidate ("g3under|" ++ String.fromInt firstStage ++ "->" ++ String.fromInt argCount)


{-| Picks the specialization of `target` to call: the only one whose type has the spec key of
`calleeType` (`Mono.eqKeySpec`), or failing that the only one equal to it apart from arrow
annotations. Neither looks at the ids of type variables.

Returns `PsNoSpec` when none matches even by layout, and `PsAmbiguous` when
neither rule gives exactly one. Two specializations of one global with the same
layout can compute different functions, so where several match equally well none
is chosen.

A callee type that takes or returns a function is turned away first, as
`fnPassesFunctions`: the specializations of `target` at that type can differ in
their lambda sets, so whether there is one or more depends on every module that
uses `target`.

-}
matchSpec : Mono.Global -> Bool -> Mono.MonoType -> StampCtx -> PostSettleOutcome
matchSpec target isCtor calleeType ctx =
    if passesFunctions calleeType then
        PsNotCandidate "fnPassesFunctions"

    else
        case candidatesOf target ctx of
            Reads.Known candidates ->
                let
                    layoutMatches : List Candidate
                    layoutMatches =
                        List.filter (\candidate -> Mono.eqLayout candidate.tipe calleeType) candidates
                in
                case ( List.filter (\candidate -> Mono.eqKeySpec candidate.tipe calleeType) layoutMatches, layoutMatches ) of
                    ( [ { specId } ], _ ) ->
                        PsStamp specId isCtor

                    ( [], [ { specId } ] ) ->
                        PsStamp specId isCtor

                    ( [], [] ) ->
                        PsNoSpec

                    ( _, many ) ->
                        PsAmbiguous (List.length many)

            Reads.Absent ->
                PsNoSpec

            Reads.NotLoaded miss ->
                PsNotLoaded miss


{-| Returns all the specializations of a global.
-}
candidatesOf : Mono.Global -> StampCtx -> Reads.Read (List Candidate)
candidatesOf target ctx =
    case target of
        Mono.Global home name ->
            Reads.ofGlobal home name ctx.tables.candidates

        Mono.Accessor field ->
            Reads.ofAccessor field ctx.tables.candidates


{-| Counts one singleton site whose member is not in the index and which was
neither rewritten nor stamped.
-}
bumpNoInstance : StampCtx -> StampCtx
bumpNoInstance ctx =
    let
        stats =
            ctx.stats
    in
    { ctx | stats = { stats | declinedNoInstance = stats.declinedNoInstance + 1 } }


{-| Counts one decline in `declinedShape` and, through `sub`, in one of its
sub-reasons, so the sub-reasons add up to `declinedShape`.
-}
bumpShapeWith : (AbiCloningStats -> AbiCloningStats) -> StampCtx -> StampCtx
bumpShapeWith sub ctx =
    let
        stats =
            ctx.stats
    in
    { ctx | stats = sub { stats | declinedShape = stats.declinedShape + 1 } }


{-| Counts a call that supplies fewer arguments than its callee type's first stage
takes.
-}
bumpShapeArityUnder : StampCtx -> StampCtx
bumpShapeArityUnder =
    bumpShapeWith
        (\st ->
            { st
                | declinedShapeArity = st.declinedShapeArity + 1
                , declinedShapeArityUnder = st.declinedShapeArityUnder + 1
            }
        )


{-| Counts a call that supplies more arguments than its callee type's first stage
takes, where no group matches.
-}
bumpShapeArityOver : StampCtx -> StampCtx
bumpShapeArityOver =
    bumpShapeWith
        (\st ->
            { st
                | declinedShapeArity = st.declinedShapeArity + 1
                , declinedShapeArityOver = st.declinedShapeArityOver + 1
            }
        )


{-| Counts a call whose parameter and return layout has no bucket and that no partial
application matches.
-}
bumpShapeBucketMiss : StampCtx -> StampCtx
bumpShapeBucketMiss =
    bumpShapeWith (\st -> { st | declinedShapeBucketMiss = st.declinedShapeBucketMiss + 1 })


{-| Counts a call whose bucket has no group with its layout and that no partial
application matches.
-}
bumpShapeLayout : StampCtx -> StampCtx
bumpShapeLayout =
    bumpShapeWith (\st -> { st | declinedShapeLayout = st.declinedShapeLayout + 1 })


{-| Counts a call whose matching group has a `Char` capture, or whose partial
application holds a `Char` argument.
-}
bumpShapeChar : StampCtx -> StampCtx
bumpShapeChar =
    bumpShapeWith (\st -> { st | declinedShapeChar = st.declinedShapeChar + 1 })


{-| Counts one site declined because its group's capture types disagree.
-}
bumpAbiMismatch : StampCtx -> StampCtx
bumpAbiMismatch ctx =
    let
        stats =
            ctx.stats
    in
    { ctx | stats = { stats | declinedAbiMismatch = stats.declinedAbiMismatch + 1 } }


{-| Counts one site declined because its group's fingerprints disagree.
-}
bumpBodyMismatch : StampCtx -> StampCtx
bumpBodyMismatch ctx =
    let
        stats =
            ctx.stats
    in
    { ctx | stats = { stats | declinedBodyMismatch = stats.declinedBodyMismatch + 1 } }
