module Compiler.Monomorphize.ResolveAccessorValues exposing (accessorTypeNeedsDefer, rewriteNode)

{-| A record accessor such as `.name`, used as a value rather than applied
directly, cannot always be specialized when it is reached: its record type may
not yet be known, or the field it reads may itself be a function.
Specialization then leaves a placeholder, an _accessor value_
(`MonoAccessorValue`), and this module replaces such placeholders once the
surrounding types say what record they read.

`accessorTypeNeedsDefer` is the test that decides whether an accessor becomes
a placeholder in the first place. `rewriteNode` is the rewrite, applied to the
body of one specialized node.

The rewrite walks forwards through an expression. As it goes, it records which
locals are taken to be an accessor, or a record some of whose fields are
accessors. Where the branches of an `if` or the jump bodies of a `case` join, a
branch about which nothing is known does not count against the others: with `g`
unknown, `if c then .a else g` is recorded as `.a`. Two replacements are made:

  - A call whose callee is recorded as `.field` and whose first argument has a
    record type becomes a direct `MonoRecordAccess` of that argument. Any
    further arguments become a call on the field's value. The callee expression
    is dropped.

  - A placeholder whose expected type, the type its context demands, is a
    one-parameter function from a record to a field type, with no type
    variable in either, becomes a fresh closure `\record -> record.field`.
    Each such closure takes a new `AnonymousLambda` id in the module being
    rewritten (`home`), numbered from a counter that the caller passes in
    and gets back.

A placeholder that fits neither case is left in place. List elements take the
list's element type as their expected type, call arguments the callee's
parameter types, tail-call arguments the types of the parameters they are
passed to, and record update values the updated field's type. Some positions,
such as a closure's captures and the body of a destructuring, are rewritten
with no expected type at all, so a placeholder can still survive this pass.

@docs accessorTypeNeedsDefer, rewriteNode

-}

import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
    exposing
        ( Decider(..)
        , MonoChoice(..)
        , MonoDef(..)
        , MonoExpr(..)
        , MonoType(..)
        )
import Data.NonEmptyList as NE
import Dict exposing (Dict)
import Hash



-- ============================================================================
-- ====== PUBLIC API ======
-- ============================================================================


{-| Returns whether an accessor with the given specialized type must be left
as an accessor value rather than made into an accessor global at once.

It returns `False` only for a function type whose first parameter is a record
and whose result is not itself a function. A non-record first parameter means
the record is not yet known. A function result means the field read is itself a
function, and an accessor global is built as a function of one parameter, so
its arity would not match the type.

-}
accessorTypeNeedsDefer : MonoType -> Bool
accessorTypeNeedsDefer monoType =
    case monoType of
        MFunction _ (firstParam :: _) resultType ->
            case Hash.value firstParam of
                MRecord _ ->
                    case Hash.value resultType of
                        MFunction _ _ _ ->
                            True

                        _ ->
                            False

                _ ->
                    True

        _ ->
            True


{-| Rewrites one node body, starting with no known locals and with `tailParams`
as the parameters of the enclosing tail-recursive function (empty for a node
that is not one), and returns it with the advanced lambda counter.
-}
rewriteExprBody : ModuleName.Canonical -> Int -> List ( String, MonoType ) -> Maybe MonoType -> MonoExpr -> ( MonoExpr, Int )
rewriteExprBody home lambdaCounter tailParams maybeExpectedType expr =
    let
        ( afterDataFlow, _, finalCounter ) =
            rewriteExpr home lambdaCounter { locals = Dict.empty, tailParams = tailParams } maybeExpectedType expr
    in
    ( afterDataFlow, finalCounter )


{-| Rewrites the body of `node` as the module docstring describes, and returns
it with the lambda counter advanced past any closures made.

The expected type of a body is the node's type, except for a `MonoTailFunc`,
whose body is expected to have the type left after every stage of the
function's type is applied, and whose parameters give the expected types
of the arguments of its tail calls. A node with no body (a constructor, an enum, an
extern, a manager leaf) is returned unchanged.

-}
rewriteNode : ModuleName.Canonical -> Int -> Mono.MonoNode -> ( Mono.MonoNode, Int )
rewriteNode home lambdaCounter node =
    case node of
        Mono.MonoDefine expr monoType ->
            let
                ( expr1, c1 ) =
                    rewriteExprBody home lambdaCounter [] (Just monoType) expr
            in
            ( Mono.MonoDefine expr1 monoType, c1 )

        Mono.MonoTailFunc params expr monoType ->
            let
                bodyExpectedType =
                    Just (Mono.resultTypeOf monoType)

                ( expr1, c1 ) =
                    rewriteExprBody home lambdaCounter params bodyExpectedType expr
            in
            ( Mono.MonoTailFunc params expr1 monoType, c1 )

        Mono.MonoCtor _ _ _ ->
            ( node, lambdaCounter )

        Mono.MonoEnum _ _ _ _ ->
            ( node, lambdaCounter )

        Mono.MonoExtern _ ->
            ( node, lambdaCounter )

        Mono.MonoManagerLeaf _ _ ->
            ( node, lambdaCounter )

        Mono.MonoPortIncoming expr monoType ->
            let
                ( expr1, c1 ) =
                    rewriteExprBody home lambdaCounter [] (Just monoType) expr
            in
            ( Mono.MonoPortIncoming expr1 monoType, c1 )

        Mono.MonoPortOutgoing expr monoType ->
            let
                ( expr1, c1 ) =
                    rewriteExprBody home lambdaCounter [] (Just monoType) expr
            in
            ( Mono.MonoPortOutgoing expr1 monoType, c1 )



-- ============================================================================
-- ====== DATA-FLOW REWRITE ======
-- ============================================================================


{-| Which accessor a value is taken to be: `AO_Field` names the field it reads.
-}
type AccessorOrigin
    = AO_Field String


{-| What the pass has recorded about the value of an expression. Where branches
were joined, it may hold for only some of them (see `joinValueInfo`).

`VI_Unknown` means nothing is known. `VI_Accessor` means the value is taken to
be the accessor for a field. `VI_Record` means the value is a record, and holds
what is recorded about some of its fields; a field missing from the dictionary
is unknown.

-}
type ValueInfo
    = VI_Unknown
    | VI_Accessor AccessorOrigin
    | VI_Record (Dict String ValueInfo)


{-| The context of an expression: in `locals`, what is recorded about each local
in scope, by name, a local with nothing recorded being absent; in `tailParams`,
the parameters of the innermost enclosing tail-recursive function, which a
`MonoTailCall` passes its arguments to (empty outside one).
-}
type alias Env =
    { locals : Dict String ValueInfo
    , tailParams : List ( String, MonoType )
    }


{-| Combines what is recorded about the values of two branches.

`VI_Unknown` combined with anything gives the other side unchanged. The result
can therefore be false of the unknown branch: an accessor `.a` combined with an
unknown function gives `.a`.

Two different accessors, or an accessor and a record, combine to `VI_Unknown`.
Two records keep the fields listed in both, each combined by these same rules,
without those that come out as `VI_Unknown`; when none is left the result is
`VI_Unknown`.

-}
joinValueInfo : ValueInfo -> ValueInfo -> ValueInfo
joinValueInfo v1 v2 =
    case ( v1, v2 ) of
        ( VI_Unknown, v ) ->
            v

        ( v, VI_Unknown ) ->
            v

        ( VI_Accessor (AO_Field f1), VI_Accessor (AO_Field f2) ) ->
            if f1 == f2 then
                v1

            else
                VI_Unknown

        ( VI_Record r1, VI_Record r2 ) ->
            let
                joined =
                    Dict.foldl
                        (\name v1Field accDict ->
                            case Dict.get name r2 of
                                Just v2Field ->
                                    case joinValueInfo v1Field v2Field of
                                        VI_Unknown ->
                                            accDict

                                        j ->
                                            Dict.insert name j accDict

                                Nothing ->
                                    accDict
                        )
                        Dict.empty
                        r1
            in
            if Dict.isEmpty joined then
                VI_Unknown

            else
                VI_Record joined

        _ ->
            VI_Unknown


{-| Returns the record type and field type of `expectedType` when it is a
function of exactly one record parameter and neither the record nor the result
contains a type variable, and `Nothing` otherwise.
-}
maybeAccessorSigFromExpected : MonoType -> Maybe ( MonoType, MonoType )
maybeAccessorSigFromExpected expectedType =
    case expectedType of
        MFunction _ [ param ] hashedFieldType ->
            case Hash.value param of
                MRecord hashedFields ->
                    let
                        fields =
                            Dict.map (\_ t -> Hash.value t) hashedFields

                        fieldType =
                            Hash.value hashedFieldType
                    in
                    if not (Mono.containsAnyMVar (Mono.mRecord fields)) && not (Mono.containsAnyMVar fieldType) then
                        Just ( Mono.mRecord fields, fieldType )

                    else
                        Nothing

                _ ->
                    Nothing

        _ ->
            Nothing


{-| Builds the closure `\record -> record.field` for `fieldName`, with no
captures, typed `expectedType`, and returns it with `counter` advanced by one.
Its lambda id is `AnonymousLambda home counter`.
-}
buildAccessorClosure : ModuleName.Canonical -> Int -> String -> MonoType -> MonoType -> MonoType -> ( MonoExpr, Int )
buildAccessorClosure home counter fieldName recordType fieldType expectedType =
    let
        lambdaId =
            Mono.AnonymousLambda home counter

        closureInfo =
            { lambdaId = lambdaId
            , srcLambda = Nothing
            , lssMember = Nothing
            , captures = []
            , params = [ ( "record", recordType ) ]
            , closureKind = Nothing
            , captureAbi = Nothing
            }

        closureBody =
            MonoRecordAccess
                (MonoVarLocal "record" recordType)
                fieldName
                fieldType
    in
    ( MonoClosure closureInfo closureBody expectedType
    , counter + 1
    )


{-| Rewrites `expr` given what `env` records about the locals in scope and the
type its context expects, if any. Returns the rewritten expression, what is
recorded about its value, and the advanced lambda counter.

What is recorded about a value comes from a placeholder, a local, a record
creation, a field access on a known record, a `let` body, and the branches of
an `if`. A `case` reports only what its jump bodies say, not its inline leaves.
Every other expression, a closure included, reports `VI_Unknown`.

A placeholder reports the accessor it stands for, whether or not it was
replaced by a closure. When a call of a recorded accessor has more than one
argument, the call on the field's value that replaces it is rewritten in turn.

-}
rewriteExpr : ModuleName.Canonical -> Int -> Env -> Maybe MonoType -> MonoExpr -> ( MonoExpr, ValueInfo, Int )
rewriteExpr home counter env maybeExpected expr =
    case expr of
        MonoAccessorValue _ fieldName _ ->
            case maybeExpected of
                Just expectedType ->
                    case maybeAccessorSigFromExpected expectedType of
                        Just ( recordType, fieldType ) ->
                            let
                                ( closure, newCounter ) =
                                    buildAccessorClosure home counter fieldName recordType fieldType expectedType
                            in
                            ( closure, VI_Accessor (AO_Field fieldName), newCounter )

                        Nothing ->
                            ( expr, VI_Accessor (AO_Field fieldName), counter )

                Nothing ->
                    ( expr, VI_Accessor (AO_Field fieldName), counter )

        MonoVarLocal name _ ->
            ( expr, Maybe.withDefault VI_Unknown (Dict.get name env.locals), counter )

        MonoLiteral _ _ ->
            ( expr, VI_Unknown, counter )

        MonoVarGlobal _ _ _ ->
            ( expr, VI_Unknown, counter )

        MonoVarKernel _ _ _ _ _ ->
            ( expr, VI_Unknown, counter )

        MonoUnit ->
            ( expr, VI_Unknown, counter )

        MonoRecordCreate namedFields monoType ->
            let
                fieldTypes =
                    case monoType of
                        MRecord ft ->
                            ft

                        _ ->
                            Dict.empty

                ( newFieldsRev, fieldInfos, c1 ) =
                    List.foldl
                        (\( name, fieldExpr ) ( accFields, accInfos, c ) ->
                            let
                                fieldExpected =
                                    Maybe.map Hash.value (Dict.get name fieldTypes)

                                ( fieldExpr1, fieldInfo, c2 ) =
                                    rewriteExpr home c env fieldExpected fieldExpr
                            in
                            ( ( name, fieldExpr1 ) :: accFields
                            , Dict.insert name fieldInfo accInfos
                            , c2
                            )
                        )
                        ( [], Dict.empty, counter )
                        namedFields
            in
            ( MonoRecordCreate (List.reverse newFieldsRev) monoType
            , VI_Record fieldInfos
            , c1
            )

        MonoRecordAccess recordExpr fieldName fieldType ->
            let
                ( recordExpr1, recordInfo, c1 ) =
                    rewriteExpr home counter env Nothing recordExpr

                valueInfo =
                    case recordInfo of
                        VI_Record fields ->
                            Maybe.withDefault VI_Unknown (Dict.get fieldName fields)

                        _ ->
                            VI_Unknown
            in
            ( MonoRecordAccess recordExpr1 fieldName fieldType
            , valueInfo
            , c1
            )

        MonoRecordUpdate recordExpr updates monoType ->
            let
                updateFieldType n =
                    case monoType of
                        MRecord ft ->
                            Maybe.map Hash.value (Dict.get n ft)

                        _ ->
                            Nothing

                ( recordExpr1, _, c1 ) =
                    rewriteExpr home counter env Nothing recordExpr

                ( newUpdatesRev, c2 ) =
                    List.foldl
                        (\( n, e ) ( acc, c ) ->
                            let
                                ( e1, _, c3 ) =
                                    rewriteExpr home c env (updateFieldType n) e
                            in
                            ( ( n, e1 ) :: acc, c3 )
                        )
                        ( [], c1 )
                        updates
            in
            ( MonoRecordUpdate recordExpr1 (List.reverse newUpdatesRev) monoType, VI_Unknown, c2 )

        MonoLet (MonoDef defName defExpr) body resultType ->
            let
                defExpected =
                    Just (Mono.typeOf defExpr)

                ( defExpr1, defInfo, c1 ) =
                    rewriteExpr home counter env defExpected defExpr

                envWithDef =
                    case defInfo of
                        VI_Unknown ->
                            env

                        _ ->
                            { env | locals = Dict.insert defName defInfo env.locals }

                ( body1, bodyInfo, c2 ) =
                    rewriteExpr home c1 envWithDef (Just resultType) body
            in
            ( MonoLet (MonoDef defName defExpr1) body1 resultType
            , bodyInfo
            , c2
            )

        MonoLet (MonoTailDef defName params defExpr) body resultType ->
            let
                ( defExpr1, _, c1 ) =
                    rewriteExpr home counter { env | tailParams = params } Nothing defExpr

                ( body1, bodyInfo, c2 ) =
                    rewriteExpr home c1 env (Just resultType) body
            in
            ( MonoLet (MonoTailDef defName params defExpr1) body1 resultType
            , bodyInfo
            , c2
            )

        MonoCall region funcExpr argExprs resultType callInfo ->
            let
                ( funcExpr1, funcInfo, c1 ) =
                    rewriteExpr home counter env Nothing funcExpr

                ( newArgsRev, c2 ) =
                    List.foldl
                        (\( argExpected, a ) ( acc, c ) ->
                            let
                                ( a1, _, c3 ) =
                                    rewriteExpr home c env argExpected a
                            in
                            ( a1 :: acc, c3 )
                        )
                        ( [], c1 )
                        (zip (paramTypes (List.length argExprs) (Mono.typeOf funcExpr1)) argExprs)

                newArgs =
                    List.reverse newArgsRev
            in
            case ( funcInfo, newArgs ) of
                ( VI_Accessor (AO_Field fieldName), firstArg :: [] ) ->
                    case Mono.typeOf firstArg of
                        MRecord fields ->
                            let
                                fieldType =
                                    Maybe.withDefault resultType (Maybe.map Hash.value (Dict.get fieldName fields))
                            in
                            ( MonoRecordAccess firstArg fieldName fieldType
                            , VI_Unknown
                            , c2
                            )

                        _ ->
                            ( MonoCall region funcExpr1 newArgs resultType callInfo
                            , VI_Unknown
                            , c2
                            )

                ( VI_Accessor (AO_Field fieldName), firstArg :: restArgs ) ->
                    case Mono.typeOf firstArg of
                        MRecord fields ->
                            let
                                intermediateType =
                                    Maybe.withDefault
                                        (case Mono.typeOf funcExpr1 of
                                            MFunction _ _ rt ->
                                                Hash.value rt

                                            _ ->
                                                resultType
                                        )
                                        (Maybe.map Hash.value (Dict.get fieldName fields))

                                accessResult =
                                    MonoRecordAccess firstArg fieldName intermediateType

                                innerCall =
                                    MonoCall region accessResult restArgs resultType callInfo
                            in
                            rewriteExpr home c2 env maybeExpected innerCall

                        _ ->
                            ( MonoCall region funcExpr1 newArgs resultType callInfo
                            , VI_Unknown
                            , c2
                            )

                _ ->
                    ( MonoCall region funcExpr1 newArgs resultType callInfo
                    , VI_Unknown
                    , c2
                    )

        MonoIf branches finalExpr resultType ->
            let
                branchExpected =
                    Just resultType

                ( newBranchesRev, branchInfos, c1 ) =
                    List.foldl
                        (\( cond, br ) ( accBranches, accInfos, c ) ->
                            let
                                ( cond1, _, c2 ) =
                                    rewriteExpr home c env Nothing cond

                                ( br1, brInfo, c3 ) =
                                    rewriteExpr home c2 env branchExpected br
                            in
                            ( ( cond1, br1 ) :: accBranches, brInfo :: accInfos, c3 )
                        )
                        ( [], [], counter )
                        branches

                ( finalExpr1, finalInfo, c4 ) =
                    rewriteExpr home c1 env branchExpected finalExpr

                combinedInfo =
                    List.foldl joinValueInfo finalInfo branchInfos
            in
            ( MonoIf (List.reverse newBranchesRev) finalExpr1 resultType
            , combinedInfo
            , c4
            )

        MonoCase label root decider jumps resultType ->
            let
                branchExpected =
                    Just resultType

                ( newDecider, c1 ) =
                    rewriteDecider home counter env branchExpected decider

                ( newJumpsRev, jumpInfos, c2 ) =
                    List.foldl
                        (\( tag, jumpExpr ) ( accJumps, accInfos, c ) ->
                            let
                                ( jumpExpr1, jumpInfo, c3 ) =
                                    rewriteExpr home c env branchExpected jumpExpr
                            in
                            ( ( tag, jumpExpr1 ) :: accJumps, jumpInfo :: accInfos, c3 )
                        )
                        ( [], [], c1 )
                        jumps

                combinedInfo =
                    List.foldl joinValueInfo VI_Unknown jumpInfos
            in
            ( MonoCase label root newDecider (List.reverse newJumpsRev) resultType
            , combinedInfo
            , c2
            )

        MonoClosure info body closureType ->
            let
                ( newCapturesRev, c1 ) =
                    List.foldl
                        (\( n, e, t ) ( acc, c ) ->
                            let
                                ( e1, _, c2 ) =
                                    rewriteExpr home c env Nothing e
                            in
                            ( ( n, e1, t ) :: acc, c2 )
                        )
                        ( [], counter )
                        info.captures

                bodyExpected =
                    case closureType of
                        MFunction _ _ rt ->
                            Just (Hash.value rt)

                        _ ->
                            Nothing

                ( body1, _, c3 ) =
                    rewriteExpr home c1 env bodyExpected body
            in
            ( MonoClosure { info | captures = List.reverse newCapturesRev } body1 closureType
            , VI_Unknown
            , c3
            )

        MonoList region items t ->
            let
                ( newItemsRev, c1 ) =
                    List.foldl
                        (\e ( acc, c ) ->
                            let
                                ( e1, _, c2 ) =
                                    rewriteExpr home c env elemExpected e
                            in
                            ( e1 :: acc, c2 )
                        )
                        ( [], counter )
                        items

                elemExpected =
                    case t of
                        MList elemType ->
                            Just (Hash.value elemType)

                        _ ->
                            Nothing
            in
            ( MonoList region (List.reverse newItemsRev) t, VI_Unknown, c1 )

        MonoTupleCreate region elements t ->
            let
                withExpected =
                    case t of
                        MTuple elemTypes ->
                            Mono.tupleMap2 (\ty e -> ( Just (Hash.value ty), e )) elemTypes elements
                                |> Maybe.withDefault (Mono.tupleMap (Tuple.pair Nothing) elements)

                        _ ->
                            Mono.tupleMap (Tuple.pair Nothing) elements

                ( newElems, c1 ) =
                    Mono.tupleMapAccum
                        (\( elemExpected, e ) c ->
                            let
                                ( e1, _, c2 ) =
                                    rewriteExpr home c env elemExpected e
                            in
                            ( e1, c2 )
                        )
                        counter
                        withExpected
            in
            ( MonoTupleCreate region newElems t, VI_Unknown, c1 )

        MonoDestruct path inner t ->
            let
                ( inner1, _, c1 ) =
                    rewriteExpr home counter env Nothing inner
            in
            ( MonoDestruct path inner1 t, VI_Unknown, c1 )

        MonoTailCall name args t ->
            let
                paramType n =
                    List.filter (\( pn, _ ) -> pn == n) env.tailParams
                        |> List.head
                        |> Maybe.map Tuple.second

                ( newArgsRev, c1 ) =
                    List.foldl
                        (\( n, e ) ( acc, c ) ->
                            let
                                ( e1, _, c2 ) =
                                    rewriteExpr home c env (paramType n) e
                            in
                            ( ( n, e1 ) :: acc, c2 )
                        )
                        ( [], counter )
                        args
            in
            ( MonoTailCall name (List.reverse newArgsRev) t, VI_Unknown, c1 )


{-| Rewrites every inline leaf of a `case` decision tree, each with
`maybeExpected` as its expected type, and returns the tree with the advanced
lambda counter.
-}
rewriteDecider : ModuleName.Canonical -> Int -> Env -> Maybe MonoType -> Decider MonoChoice -> ( Decider MonoChoice, Int )
rewriteDecider home counter env maybeExpected decider =
    case decider of
        Leaf choice ->
            let
                ( newChoice, c1 ) =
                    rewriteChoice home counter env maybeExpected choice
            in
            ( Leaf newChoice, c1 )

        Chain test success failure ->
            let
                ( success1, c1 ) =
                    rewriteDecider home counter env maybeExpected success

                ( failure1, c2 ) =
                    rewriteDecider home c1 env maybeExpected failure
            in
            ( Chain test success1 failure1, c2 )

        FanOut path edges fallback ->
            let
                ( c1, newEdges ) =
                    NE.mapAccuml
                        (\c ( t, d ) ->
                            let
                                ( d1, c2 ) =
                                    rewriteDecider home c env maybeExpected d
                            in
                            ( c2, ( t, d1 ) )
                        )
                        counter
                        edges

                ( fallback1, c3 ) =
                    rewriteDecider home c1 env maybeExpected fallback
            in
            ( FanOut path newEdges fallback1, c3 )


{-| Rewrites an inline leaf with `maybeExpected` as its expected type, and
returns a jump unchanged.
-}
rewriteChoice : ModuleName.Canonical -> Int -> Env -> Maybe MonoType -> MonoChoice -> ( MonoChoice, Int )
rewriteChoice home counter env maybeExpected choice =
    case choice of
        Inline e ->
            let
                ( e1, _, c1 ) =
                    rewriteExpr home counter env maybeExpected e
            in
            ( Inline e1, c1 )

        Jump i ->
            ( Jump i, counter )


{-| Returns the expected types of the first `count` arguments of a call on a
function of type `funcType`, read through its stages; `Nothing` past the last
one known.
-}
paramTypes : Int -> MonoType -> List (Maybe MonoType)
paramTypes count funcType =
    if count <= 0 then
        []

    else
        case funcType of
            MFunction _ params result ->
                let
                    here =
                        List.map (\p -> Just (Hash.value p)) (List.take count params)
                in
                here ++ paramTypes (count - List.length here) (Hash.value result)

            _ ->
                List.repeat count Nothing


{-| Pairs the elements of two lists in order, stopping at the end of the shorter.
-}
zip : List a -> List b -> List ( a, b )
zip xs ys =
    case ( xs, ys ) of
        ( x :: xRest, y :: yRest ) ->
            ( x, y ) :: zip xRest yRest

        _ ->
            []
