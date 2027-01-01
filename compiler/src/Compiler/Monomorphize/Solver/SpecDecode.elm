module Compiler.Monomorphize.Solver.SpecDecode exposing
    ( decodeItem
    , tok, toks, listD, stringD, wideD, rowDecoder
    , typeD, memberD, specD, lambdaD, nodeD, exprD, paramD, containerD, stampD, homeD, strD, intD, boolD, mayD
    )

{-| Reads what `Compiler.Monomorphize.Solver.SpecCodec` writes, in the direct style of `Fast`: a decoder is a plain
function from the bytes and an offset to the next offset and the value, and a read that fails gives the offset
`Fast.bad`, at which every later read fails again.

The state file and the definitions file of the monomorphizer (`SpecState`, `StoredNames`, `DefFacts`) are read with
these decoders. `SpecCodec` has decoders of the same names for the same bytes in the style of `Bytes.Decode`, which the
modules of `Compiler.Facts` read their files with. A decoder here gives what the one of the same name there gives,
and fails where that one fails.

A decoder that fails still returns a value, which nobody looks at. A decoder that reads a tag takes the tag 0, which
a failed read gives, as one that it does not know, so it does not call itself at the bad offset.

The decoders repeat the tag numbers of the encoders of `SpecCodec` by hand. A change of the layout needs a new
`SpecState.formatVersion`.


# An item

@docs decodeItem


# Bytes

@docs tok, toks, listD, stringD, wideD, rowDecoder


# Parts of an item

@docs typeD, memberD, specD, lambdaD, nodeD, exprD, paramD, containerD, stampD, homeD, strD, intD, boolD, mayD

-}

import Array
import Bytes exposing (Bytes)
import Compiler.Core.Annotation as A
import Compiler.Core.Id as Id
import Compiler.Core.Index as Index
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.DecisionTree.Test as DTest
import Compiler.IR.Mono as Mono
import Compiler.Monomorphize.Solver.Engine as Engine
import Compiler.Monomorphize.Solver.SpecCodec exposing (Decoded, Env, Row(..), Val(..))
import Data.NonEmptyList as NE
import Dict
import Fast as BD
import Utils.Bytes.Direct as UD


{-| Reads the blob of an item. It returns `Nothing` when the bytes are cut
short, have a tag it does not know, or name something that `env` does not have
or that is not of the kind needed. Bytes after the item are not noticed.
-}
decodeItem : Env -> Bytes -> Maybe Decoded
decodeItem env blob =
    BD.decode (itemD env) blob


{-| Produces a decoder for an item: its node, the type of its spec and its writes.
-}
itemD : Env -> BD.Decoder Decoded
itemD env b off =
    let
        ( o1, node ) =
            nodeD env b off

        ( o2, completed ) =
            typeD env b o1

        ( o3, writes ) =
            listD (writeD env) b o2
    in
    ( o3, { node = node, completed = completed, writes = writes } )


{-| A decoder for a number that is not negative, as `u` writes it.
-}
tok : BD.Decoder Int
tok b off =
    UD.uintV b off


{-| Produces a decoder for a list written by `listE`. It stops at the first element that cannot be read, so a
count that damaged bytes made large costs no more than the bytes that are there.
-}
listD : BD.Decoder a -> BD.Decoder (List a)
listD d b off =
    let
        ( o, n ) =
            UD.uintV b off
    in
    BD.list n d b o


{-| A decoder for a list of numbers written by `listE u`. It reads what `listD tok` reads, without a call
through a function value for each number.
-}
toks : BD.Decoder (List Int)
toks b off =
    let
        ( o, n ) =
            UD.uintV b off
    in
    if n <= 32 then
        toksShort n b o

    else
        toksLong n [] b o


{-| Reads a short list of numbers in order, by plain recursion: nothing is reversed.
-}
toksShort : Int -> BD.Decoder (List Int)
toksShort left b off =
    if left <= 0 then
        ( off, [] )

    else
        let
            ( o1, x ) =
                UD.uintV b off
        in
        if o1 >= BD.bad then
            ( BD.bad, [] )

        else
            let
                ( o2, rest ) =
                    toksShort (left - 1) b o1
            in
            ( o2, x :: rest )


{-| Reads a list of numbers of any length, given those read so far, newest first.
-}
toksLong : Int -> List Int -> BD.Decoder (List Int)
toksLong left acc b off =
    if left <= 0 then
        ( off, List.reverse acc )

    else
        let
            ( o1, x ) =
                UD.uintV b off
        in
        if o1 >= BD.bad then
            ( BD.bad, [] )

        else
            toksLong (left - 1) (x :: acc) b o1


{-| A decoder for a string written by `stringE`.
-}
stringD : BD.Decoder String
stringD b off =
    let
        ( o, n ) =
            UD.uintV b off
    in
    BD.string n b o


{-| A decoder for a hash written by `wideE`.
-}
wideD : BD.Decoder ( Int, Int )
wideD b off =
    let
        ( o1, x ) =
            BD.float64 Bytes.LE b off

        ( o2, y ) =
            BD.float64 Bytes.LE b o1
    in
    ( o2, ( floor x, floor y ) )


{-| A decoder for a row.
-}
rowDecoder : BD.Decoder Row
rowDecoder b off =
    let
        ( o1, tag ) =
            UD.uintV b off

        ( o2, nums ) =
            toks b o1

        ( o3, ss ) =
            toks b o2

        ( o4, kids ) =
            toks b o3
    in
    ( o4, Row tag nums ss kids )


{-| Produces a decoder for a `Maybe` written by `may`.
-}
mayD : BD.Decoder a -> BD.Decoder (Maybe a)
mayD d b off =
    let
        ( o, k ) =
            UD.uintV b off
    in
    case k of
        0 ->
            ( o, Nothing )

        1 ->
            let
                ( o1, x ) =
                    d b o
            in
            ( o1, Just x )

        _ ->
            ( BD.bad, Nothing )


{-| Produces a decoder for a string written by `str`.
-}
strD : Env -> BD.Decoder String
strD env b off =
    let
        ( o, i ) =
            UD.uintV b off
    in
    case Array.get i env.strings of
        Just s ->
            ( o, s )

        Nothing ->
            ( BD.bad, "" )


{-| Produces a decoder for a type. It fails when the row is not a type in this
run.
-}
typeD : Env -> BD.Decoder Mono.MonoType
typeD env b off =
    let
        ( o, i ) =
            UD.uintV b off
    in
    case Array.get i env.vals of
        Just (VType t) ->
            ( o, t )

        _ ->
            ( BD.bad, Mono.MUnit )


{-| Produces a decoder for a lambda-set member's id. It fails when the row is
not a member in this run.
-}
memberD : Env -> BD.Decoder Int
memberD env b off =
    let
        ( o, i ) =
            UD.uintV b off
    in
    case Array.get i env.vals of
        Just (VMember mid) ->
            ( o, mid )

        _ ->
            ( BD.bad, 0 )


{-| Produces a decoder for a spec's id in this run.
-}
specD : Env -> BD.Decoder Int
specD env b off =
    let
        ( o, i ) =
            UD.uintV b off
    in
    case Array.get i env.specs of
        Just sid ->
            ( o, sid )

        Nothing ->
            ( BD.bad, 0 )


{-| Produces a decoder for an `Int` written by `int`.
-}
intD : Env -> BD.Decoder Int
intD env b off =
    let
        ( o, k ) =
            UD.uintV b off
    in
    case k of
        0 ->
            UD.sintV b o

        1 ->
            let
                ( o1, s ) =
                    strD env b o
            in
            case String.toInt s of
                Just i ->
                    ( o1, i )

                Nothing ->
                    ( BD.bad, 0 )

        _ ->
            ( BD.bad, 0 )


{-| A decoder for a `Bool`.
-}
boolD : BD.Decoder Bool
boolD b off =
    let
        ( o, k ) =
            UD.uintV b off
    in
    case k of
        0 ->
            ( o, False )

        1 ->
            ( o, True )

        _ ->
            ( BD.bad, False )


{-| Produces a decoder for a module name.
-}
homeD : Env -> BD.Decoder ModuleName.Canonical
homeD env b off =
    let
        ( o1, author ) =
            strD env b off

        ( o2, project ) =
            strD env b o1

        ( o3, moduleName ) =
            strD env b o2
    in
    ( o3, ModuleName.Canonical ( author, project ) moduleName )


{-| Produces a decoder for a closure's id, with its number in this run.
-}
lambdaD : Env -> BD.Decoder Mono.LambdaId
lambdaD env b off =
    let
        ( o1, k ) =
            UD.uintV b off

        ( o2, home ) =
            homeD env b o1
    in
    ( o2, Mono.AnonymousLambda home (env.uidOf k) )


{-| Produces a decoder for a source lambda's id. It fails when the program has
no lambda with the holder name.
-}
srcLambdaD : Env -> BD.Decoder TypeIds.SrcLambdaId
srcLambdaD env b off =
    let
        ( o, holder ) =
            strD env b off
    in
    case Dict.get holder env.rawOf of
        Just raw ->
            ( o, Id.fromComparable raw )

        Nothing ->
            ( BD.bad, Id.fromComparable 0 )


{-| Produces a decoder for a write.
-}
writeD : Env -> BD.Decoder Engine.LoopWrite
writeD env b off =
    let
        ( o, k ) =
            UD.uintV b off
    in
    case k of
        1 ->
            let
                ( o1, mid ) =
                    memberD env b o
            in
            ( o1, Engine.WroteMuTied mid )

        2 ->
            let
                ( o1, name ) =
                    strD env b o

                ( o2, key ) =
                    strD env b o1

                ( o3, incoming ) =
                    boolD b o2

                ( o4, t ) =
                    typeD env b o3
            in
            ( o4, Engine.WrotePort { name = name, key = key, incoming = incoming, payloadType = t } )

        _ ->
            ( BD.bad, Engine.WroteMuTied 0 )


{-| Produces a decoder for a node.
-}
nodeD : Env -> BD.Decoder Mono.MonoNode
nodeD env b off =
    let
        ( o, k ) =
            UD.uintV b off
    in
    case k of
        1 ->
            let
                ( o1, e ) =
                    exprD env b o

                ( o2, t ) =
                    typeD env b o1
            in
            ( o2, Mono.MonoDefine e t )

        2 ->
            let
                ( o1, params ) =
                    listD (paramD env) b o

                ( o2, e ) =
                    exprD env b o1

                ( o3, t ) =
                    typeD env b o2
            in
            ( o3, Mono.MonoTailFunc params e t )

        3 ->
            let
                ( o1, home ) =
                    homeD env b o

                ( o2, name ) =
                    strD env b o1

                ( o3, tag ) =
                    intD env b o2

                ( o4, fields ) =
                    listD (typeD env) b o3

                ( o5, t ) =
                    typeD env b o4
            in
            ( o5, Mono.MonoCtor home { name = name, tag = tag, fieldTypes = fields } t )

        4 ->
            let
                ( o1, home ) =
                    homeD env b o

                ( o2, name ) =
                    strD env b o1

                ( o3, tag ) =
                    intD env b o2

                ( o4, t ) =
                    typeD env b o3
            in
            ( o4, Mono.MonoEnum home name tag t )

        5 ->
            let
                ( o1, t ) =
                    typeD env b o
            in
            ( o1, Mono.MonoExtern t )

        6 ->
            let
                ( o1, home ) =
                    homeD env b o

                ( o2, t ) =
                    typeD env b o1
            in
            ( o2, Mono.MonoManagerLeaf home t )

        7 ->
            let
                ( o1, e ) =
                    exprD env b o

                ( o2, t ) =
                    typeD env b o1
            in
            ( o2, Mono.MonoPortIncoming e t )

        8 ->
            let
                ( o1, e ) =
                    exprD env b o

                ( o2, t ) =
                    typeD env b o1
            in
            ( o2, Mono.MonoPortOutgoing e t )

        _ ->
            ( BD.bad, Mono.MonoExtern Mono.MUnit )


{-| Produces a decoder for a parameter.
-}
paramD : Env -> BD.Decoder ( String, Mono.MonoType )
paramD env b off =
    let
        ( o1, n ) =
            strD env b off

        ( o2, t ) =
            typeD env b o1
    in
    ( o2, ( n, t ) )


{-| Produces a decoder for a named expression.
-}
namedD : Env -> BD.Decoder ( String, Mono.MonoExpr )
namedD env b off =
    let
        ( o1, n ) =
            strD env b off

        ( o2, e ) =
            exprD env b o1
    in
    ( o2, ( n, e ) )


{-| Produces a decoder for two expressions, such as a condition and its branch.
-}
exprPairD : Env -> BD.Decoder ( Mono.MonoExpr, Mono.MonoExpr )
exprPairD env b off =
    let
        ( o1, x ) =
            exprD env b off

        ( o2, y ) =
            exprD env b o1
    in
    ( o2, ( x, y ) )


{-| Produces a decoder for a shared branch of a `case`: its number and its body.
-}
jumpD : Env -> BD.Decoder ( Int, Mono.MonoExpr )
jumpD env b off =
    let
        ( o1, i ) =
            intD env b off

        ( o2, e ) =
            exprD env b o1
    in
    ( o2, ( i, e ) )


{-| Produces a decoder for a list of expressions. It reads what `listD (exprD env)` reads.
-}
exprsD : Env -> BD.Decoder (List Mono.MonoExpr)
exprsD env b off =
    let
        ( o, n ) =
            UD.uintV b off
    in
    if n <= 32 then
        exprsShort env n b o

    else
        exprsLong env n [] b o


{-| Reads a short list of expressions in order, by plain recursion.
-}
exprsShort : Env -> Int -> BD.Decoder (List Mono.MonoExpr)
exprsShort env left b off =
    if left <= 0 then
        ( off, [] )

    else
        let
            ( o1, x ) =
                exprD env b off
        in
        if o1 >= BD.bad then
            ( BD.bad, [] )

        else
            let
                ( o2, rest ) =
                    exprsShort env (left - 1) b o1
            in
            ( o2, x :: rest )


{-| Reads a list of expressions of any length, given those read so far, newest first.
-}
exprsLong : Env -> Int -> List Mono.MonoExpr -> BD.Decoder (List Mono.MonoExpr)
exprsLong env left acc b off =
    if left <= 0 then
        ( off, List.reverse acc )

    else
        let
            ( o1, x ) =
                exprD env b off
        in
        if o1 >= BD.bad then
            ( BD.bad, [] )

        else
            exprsLong env (left - 1) (x :: acc) b o1


{-| Produces a decoder for an expression, whose source positions are `A.zero`.
-}
exprD : Env -> BD.Decoder Mono.MonoExpr
exprD env b off =
    let
        ( o, k ) =
            UD.uintV b off
    in
    case k of
        1 ->
            let
                ( o1, lit ) =
                    literalD env b o

                ( o2, t ) =
                    typeD env b o1
            in
            ( o2, Mono.MonoLiteral lit t )

        2 ->
            let
                ( o1, n ) =
                    strD env b o

                ( o2, t ) =
                    typeD env b o1
            in
            ( o2, Mono.MonoVarLocal n t )

        3 ->
            let
                ( o1, sid ) =
                    specD env b o

                ( o2, t ) =
                    typeD env b o1
            in
            ( o2, Mono.MonoVarGlobal A.zero sid t )

        4 ->
            let
                ( o1, prefix ) =
                    strD env b o

                ( o2, home ) =
                    strD env b o1

                ( o3, name ) =
                    strD env b o2

                ( o4, t ) =
                    typeD env b o3
            in
            ( o4, Mono.MonoVarKernel A.zero prefix home name t )

        5 ->
            let
                ( o1, es ) =
                    exprsD env b o

                ( o2, t ) =
                    typeD env b o1
            in
            ( o2, Mono.MonoList A.zero es t )

        6 ->
            let
                ( o1, info ) =
                    closureD env b o

                ( o2, body ) =
                    exprD env b o1

                ( o3, t ) =
                    typeD env b o2
            in
            ( o3, Mono.MonoClosure info body t )

        7 ->
            let
                ( o1, f ) =
                    exprD env b o

                ( o2, args ) =
                    exprsD env b o1

                ( o3, t ) =
                    typeD env b o2
            in
            ( o3, Mono.MonoCall A.zero f args t Mono.defaultCallInfo )

        8 ->
            let
                ( o1, n ) =
                    strD env b o

                ( o2, args ) =
                    listD (namedD env) b o1

                ( o3, t ) =
                    typeD env b o2
            in
            ( o3, Mono.MonoTailCall n args t )

        9 ->
            let
                ( o1, branches ) =
                    listD (exprPairD env) b o

                ( o2, final ) =
                    exprD env b o1

                ( o3, t ) =
                    typeD env b o2
            in
            ( o3, Mono.MonoIf branches final t )

        10 ->
            let
                ( o1, def ) =
                    defD env b o

                ( o2, body ) =
                    exprD env b o1

                ( o3, t ) =
                    typeD env b o2
            in
            ( o3, Mono.MonoLet def body t )

        11 ->
            let
                ( o1, n ) =
                    strD env b o

                ( o2, path ) =
                    pathD env b o1

                ( o3, dt ) =
                    typeD env b o2

                ( o4, body ) =
                    exprD env b o3

                ( o5, t ) =
                    typeD env b o4
            in
            ( o5, Mono.MonoDestruct (Mono.MonoDestructor n path dt) body t )

        12 ->
            let
                ( o1, label ) =
                    strD env b o

                ( o2, root ) =
                    strD env b o1

                ( o3, decider ) =
                    deciderD env b o2

                ( o4, jumps ) =
                    listD (jumpD env) b o3

                ( o5, t ) =
                    typeD env b o4
            in
            ( o5, Mono.MonoCase label root decider jumps t )

        13 ->
            let
                ( o1, fields ) =
                    listD (namedD env) b o

                ( o2, t ) =
                    typeD env b o1
            in
            ( o2, Mono.MonoRecordCreate fields t )

        14 ->
            let
                ( o1, record ) =
                    exprD env b o

                ( o2, field ) =
                    strD env b o1

                ( o3, t ) =
                    typeD env b o2
            in
            ( o3, Mono.MonoRecordAccess record field t )

        15 ->
            let
                ( o1, record ) =
                    exprD env b o

                ( o2, fields ) =
                    listD (namedD env) b o1

                ( o3, t ) =
                    typeD env b o2
            in
            ( o3, Mono.MonoRecordUpdate record fields t )

        16 ->
            let
                ( o1, es ) =
                    exprsD env b o

                ( o2, t ) =
                    typeD env b o1
            in
            case es of
                [ x, y ] ->
                    ( o2, Mono.MonoTupleCreate A.zero (Mono.T2 x y) t )

                [ x, y, z ] ->
                    ( o2, Mono.MonoTupleCreate A.zero (Mono.T3 x y z) t )

                _ ->
                    ( BD.bad, Mono.MonoUnit )

        17 ->
            ( o, Mono.MonoUnit )

        18 ->
            let
                ( o1, field ) =
                    strD env b o

                ( o2, t ) =
                    typeD env b o1
            in
            ( o2, Mono.MonoAccessorValue A.zero field t )

        19 ->
            let
                ( o1, f ) =
                    exprD env b o

                ( o2, args ) =
                    exprsD env b o1

                ( o3, t ) =
                    typeD env b o2

                ( o4, info ) =
                    callInfoD env b o3
            in
            ( o4, Mono.MonoCall A.zero f args t info )

        _ ->
            ( BD.bad, Mono.MonoUnit )


{-| Produces a decoder for a literal.
-}
literalD : Env -> BD.Decoder Mono.Literal
literalD env b off =
    let
        ( o, k ) =
            UD.uintV b off
    in
    case k of
        1 ->
            let
                ( o1, x ) =
                    boolD b o
            in
            ( o1, Mono.LBool x )

        2 ->
            let
                ( o1, x ) =
                    intD env b o
            in
            ( o1, Mono.LInt x )

        3 ->
            let
                ( o1, x ) =
                    UD.float b o
            in
            ( o1, Mono.LFloat x )

        4 ->
            let
                ( o1, x ) =
                    strD env b o
            in
            ( o1, Mono.LChar x )

        5 ->
            let
                ( o1, x ) =
                    strD env b o
            in
            ( o1, Mono.LStr x )

        _ ->
            ( BD.bad, Mono.LBool False )


{-| Produces a decoder for a local definition.
-}
defD : Env -> BD.Decoder Mono.MonoDef
defD env b off =
    let
        ( o, k ) =
            UD.uintV b off
    in
    case k of
        1 ->
            let
                ( o1, n ) =
                    strD env b o

                ( o2, e ) =
                    exprD env b o1
            in
            ( o2, Mono.MonoDef n e )

        2 ->
            let
                ( o1, n ) =
                    strD env b o

                ( o2, params ) =
                    listD (paramD env) b o1

                ( o3, e ) =
                    exprD env b o2
            in
            ( o3, Mono.MonoTailDef n params e )

        _ ->
            ( BD.bad, Mono.MonoDef "" Mono.MonoUnit )


{-| Produces a decoder for a capture of a closure: its name, its value and its flag.
-}
captureD : Env -> BD.Decoder ( String, Mono.MonoExpr, Bool )
captureD env b off =
    let
        ( o1, n ) =
            strD env b off

        ( o2, e ) =
            exprD env b o1

        ( o3, flag ) =
            boolD b o2
    in
    ( o3, ( n, e, flag ) )


{-| Produces a decoder for the description of a closure.
-}
closureD : Env -> BD.Decoder Mono.ClosureInfo
closureD env b off =
    let
        ( o1, lambdaId ) =
            lambdaD env b off

        ( o2, srcLambda ) =
            mayD (srcLambdaD env) b o1

        ( o3, lssMember ) =
            mayD (memberD env) b o2

        ( o4, captures ) =
            listD (captureD env) b o3

        ( o5, params ) =
            listD (paramD env) b o4

        ( o6, kind ) =
            mayD (kindD env) b o5

        ( o7, abi ) =
            mayD (abiD env) b o6
    in
    ( o7, { lambdaId = lambdaId, srcLambda = srcLambda, lssMember = lssMember, captures = captures, params = params, closureKind = kind, captureAbi = abi } )


{-| Produces a decoder for a closure kind.
-}
kindD : Env -> BD.Decoder Mono.ClosureKind
kindD env b off =
    let
        ( o, k ) =
            intD env b off
    in
    ( o, Mono.Known (Mono.ClosureKindId k) )


{-| Produces a decoder for a capture ABI.
-}
abiD : Env -> BD.Decoder Mono.CaptureABI
abiD env b off =
    let
        ( o1, cs ) =
            listD (typeD env) b off

        ( o2, ps ) =
            listD (typeD env) b o1

        ( o3, r ) =
            typeD env b o2
    in
    ( o3, { captureTypes = cs, paramTypes = ps, returnType = r } )


{-| A decoder for the call model of a call.
-}
callModelD : BD.Decoder Mono.CallModel
callModelD b off =
    let
        ( o, k ) =
            UD.uintV b off
    in
    case k of
        1 ->
            ( o, Mono.FlattenedExternal )

        2 ->
            ( o, Mono.StageCurried )

        _ ->
            ( BD.bad, Mono.StageCurried )


{-| A decoder for the kind of a call.
-}
callKindD : BD.Decoder Mono.CallKind
callKindD b off =
    let
        ( o, k ) =
            UD.uintV b off
    in
    case k of
        1 ->
            ( o, Mono.CallDirectKnownSegmentation )

        2 ->
            ( o, Mono.CallDirectFlat )

        3 ->
            ( o, Mono.CallGenericApply )

        4 ->
            ( o, Mono.CallSegmentationUnknown )

        _ ->
            ( BD.bad, Mono.CallGenericApply )


{-| Produces a decoder for the description of a call.
-}
callInfoD : Env -> BD.Decoder Mono.CallInfo
callInfoD env b off =
    let
        ( o1, model ) =
            callModelD b off

        ( o2, stages ) =
            listD (intD env) b o1

        ( o3, saturated ) =
            boolD b o2

        ( o4, remaining ) =
            intD env b o3

        ( o5, remainingStages ) =
            listD (intD env) b o4

        ( o6, kind ) =
            mayD (kindD env) b o5

        ( o7, abi ) =
            mayD (abiD env) b o6

        ( o8, evaluator ) =
            mayD (lambdaD env) b o7

        ( o9, evaluatorSpec ) =
            mayD (specD env) b o8

        ( o10, prefix ) =
            mayD (intD env) b o9

        ( o11, callKind ) =
            callKindD b o10

        ( o12, returnType ) =
            typeD env b o11

        ( o13, printType ) =
            mayD (typeD env) b o12

        ( o14, setArity ) =
            mayD (intD env) b o13

        ( o15, stamp ) =
            mayD (stampD env) b o14

        info : Mono.CallInfo
        info =
            Mono.defaultCallInfo
    in
    ( o15
    , { info
        | callModel = model
        , stageArities = stages
        , isSingleStageSaturated = saturated
        , initialRemaining = remaining
        , remainingStageArities = remainingStages
        , closureKind = kind
        , captureAbi = abi
        , fastEvaluator = evaluator
        , fastEvaluatorSpec = evaluatorSpec
        , fastPapPrefix = prefix
        , callKind = callKind
        , evaluatorReturnType = returnType
        , printType = printType
        , setArity = setArity
        , callbackStamp = stamp
      }
    )


{-| Produces a decoder for a callback stamp.
-}
stampD : Env -> BD.Decoder Mono.CallbackStamp
stampD env b off =
    let
        ( o, k ) =
            UD.uintV b off
    in
    case k of
        1 ->
            let
                ( o1, lambdaId ) =
                    lambdaD env b o

                ( o2, spec ) =
                    mayD (specD env) b o1

                ( o3, types ) =
                    listD (typeD env) b o2
            in
            ( o3, Mono.CallbackLambda lambdaId spec types )

        2 ->
            let
                ( o1, spec ) =
                    specD env b o
            in
            ( o1, Mono.CallbackSpec spec )

        3 ->
            let
                ( o1, spec ) =
                    specD env b o

                ( o2, types ) =
                    listD (typeD env) b o1
            in
            ( o2, Mono.CallbackPap spec types )

        _ ->
            ( BD.bad, Mono.CallbackSpec 0 )


{-| Produces a decoder for a container kind.
-}
containerD : Env -> BD.Decoder Mono.ContainerKind
containerD env b off =
    let
        ( o, k ) =
            UD.uintV b off
    in
    case k of
        1 ->
            ( o, Mono.ListContainer )

        2 ->
            ( o, Mono.Tuple2Container )

        3 ->
            ( o, Mono.Tuple3Container )

        4 ->
            let
                ( o1, name ) =
                    strD env b o
            in
            ( o1, Mono.CustomContainer name )

        _ ->
            ( BD.bad, Mono.ListContainer )


{-| Produces a decoder for a destructuring path.
-}
pathD : Env -> BD.Decoder Mono.MonoPath
pathD env b off =
    let
        ( o, k ) =
            UD.uintV b off
    in
    case k of
        1 ->
            let
                ( o1, i ) =
                    intD env b o

                ( o2, container ) =
                    containerD env b o1

                ( o3, t ) =
                    typeD env b o2

                ( o4, rest ) =
                    pathD env b o3
            in
            ( o4, Mono.MonoIndex i container t rest )

        2 ->
            let
                ( o1, field ) =
                    strD env b o

                ( o2, t ) =
                    typeD env b o1

                ( o3, rest ) =
                    pathD env b o2
            in
            ( o3, Mono.MonoField field t rest )

        3 ->
            let
                ( o1, t ) =
                    typeD env b o

                ( o2, rest ) =
                    pathD env b o1
            in
            ( o2, Mono.MonoUnbox t rest )

        4 ->
            let
                ( o1, n ) =
                    strD env b o

                ( o2, t ) =
                    typeD env b o1
            in
            ( o2, Mono.MonoRoot n t )

        _ ->
            ( BD.bad, Mono.MonoRoot "" Mono.MUnit )


{-| Produces a decoder for a decision-tree path.
-}
dtPathD : Env -> BD.Decoder Mono.MonoDtPath
dtPathD env b off =
    let
        ( o, k ) =
            UD.uintV b off
    in
    case k of
        1 ->
            let
                ( o1, n ) =
                    strD env b o

                ( o2, t ) =
                    typeD env b o1
            in
            ( o2, Mono.DtRoot n t )

        2 ->
            let
                ( o1, i ) =
                    intD env b o

                ( o2, container ) =
                    containerD env b o1

                ( o3, t ) =
                    typeD env b o2

                ( o4, rest ) =
                    dtPathD env b o3
            in
            ( o4, Mono.DtIndex i container t rest )

        3 ->
            let
                ( o1, t ) =
                    typeD env b o

                ( o2, rest ) =
                    dtPathD env b o1
            in
            ( o2, Mono.DtUnbox t rest )

        _ ->
            ( BD.bad, Mono.DtRoot "" Mono.MUnit )


{-| A decoder for a custom type's representation.
-}
optsD : BD.Decoder Can.CtorOpts
optsD b off =
    let
        ( o, k ) =
            UD.uintV b off
    in
    case k of
        1 ->
            ( o, Can.Normal )

        2 ->
            ( o, Can.Enum )

        3 ->
            ( o, Can.Unbox )

        _ ->
            ( BD.bad, Can.Normal )


{-| Produces a decoder for the test of a chain.
-}
testD : Env -> BD.Decoder DTest.Test
testD env b off =
    let
        ( o, k ) =
            UD.uintV b off
    in
    case k of
        1 ->
            let
                ( o1, home ) =
                    homeD env b o

                ( o2, name ) =
                    strD env b o1

                ( o3, index ) =
                    Index.zeroBasedDirectV b o2

                ( o4, numAlts ) =
                    intD env b o3

                ( o5, opts ) =
                    optsD b o4
            in
            ( o5, DTest.IsCtor home name index numAlts opts )

        2 ->
            ( o, DTest.IsCons )

        3 ->
            ( o, DTest.IsNil )

        4 ->
            let
                ( o1, i ) =
                    intD env b o
            in
            ( o1, DTest.IsInt i )

        5 ->
            let
                ( o1, c ) =
                    strD env b o
            in
            ( o1, DTest.IsChr c )

        6 ->
            let
                ( o1, s ) =
                    strD env b o
            in
            ( o1, DTest.IsStr s )

        7 ->
            let
                ( o1, x ) =
                    boolD b o
            in
            ( o1, DTest.IsBool x )

        _ ->
            ( BD.bad, DTest.IsNil )


{-| Produces a decoder for the test of a fan-out edge.
-}
fanTestD : Env -> BD.Decoder DTest.FanTest
fanTestD env b off =
    let
        ( o, k ) =
            UD.uintV b off
    in
    case k of
        1 ->
            let
                ( o1, home ) =
                    homeD env b o

                ( o2, name ) =
                    strD env b o1

                ( o3, index ) =
                    Index.zeroBasedDirectV b o2

                ( o4, numAlts ) =
                    intD env b o3

                ( o5, opts ) =
                    optsD b o4
            in
            ( o5, DTest.FCtor home name index numAlts opts )

        2 ->
            let
                ( o1, i ) =
                    intD env b o
            in
            ( o1, DTest.FInt i )

        3 ->
            let
                ( o1, c ) =
                    strD env b o
            in
            ( o1, DTest.FChr c )

        4 ->
            let
                ( o1, s ) =
                    strD env b o
            in
            ( o1, DTest.FStr s )

        _ ->
            ( BD.bad, DTest.FInt 0 )


{-| Produces a decoder for a step of a chain: the path to the value and the test on it.
-}
pathTestD : Env -> BD.Decoder ( Mono.MonoDtPath, DTest.Test )
pathTestD env b off =
    let
        ( o1, path ) =
            dtPathD env b off

        ( o2, test ) =
            testD env b o1
    in
    ( o2, ( path, test ) )


{-| Produces a decoder for an edge of a fan-out: its test and the tree under it.
-}
edgeD : Env -> BD.Decoder ( DTest.FanTest, Mono.Decider Mono.MonoChoice )
edgeD env b off =
    let
        ( o1, test ) =
            fanTestD env b off

        ( o2, decider ) =
            deciderD env b o1
    in
    ( o2, ( test, decider ) )


{-| Produces a decoder for a decision tree.
-}
deciderD : Env -> BD.Decoder (Mono.Decider Mono.MonoChoice)
deciderD env b off =
    let
        ( o, k ) =
            UD.uintV b off
    in
    case k of
        1 ->
            let
                ( o1, e ) =
                    exprD env b o
            in
            ( o1, Mono.Leaf (Mono.Inline e) )

        2 ->
            let
                ( o1, i ) =
                    intD env b o
            in
            ( o1, Mono.Leaf (Mono.Jump i) )

        3 ->
            let
                ( o1, tests ) =
                    listD (pathTestD env) b o

                ( o2, yes ) =
                    deciderD env b o1

                ( o3, no ) =
                    deciderD env b o2
            in
            case tests of
                [] ->
                    ( BD.bad, no )

                first :: rest ->
                    ( o3, Mono.Chain (NE.Nonempty first rest) yes no )

        4 ->
            let
                ( o1, path ) =
                    dtPathD env b o

                ( o2, edges ) =
                    listD (edgeD env) b o1

                ( o3, other ) =
                    deciderD env b o2
            in
            case edges of
                [] ->
                    ( BD.bad, other )

                first :: rest ->
                    ( o3, Mono.FanOut path (NE.Nonempty first rest) other )

        _ ->
            ( BD.bad, Mono.Leaf (Mono.Jump 0) )
