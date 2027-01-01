module Compiler.GenerateMlir.BytesFusion.Reify exposing
    ( EncoderNode, DecoderNode, BodyLookup, Globals
    , reifyEncoderWith, reifyDecoder
    , nodesToOps, decoderNodeToOps, bindLoopLists, nodeExprs
    , CountSource, Length, LengthDecoder
    )

{-| An `elm/bytes` encoder or decoder can be compiled to straight-line writes or
reads on a buffer only when its shape is known at compile time; this module
recognises that shape in the monomorphized program and describes it in the
operations of `Compiler.GenerateMlir.BytesFusion.LoopIR`.

To _reify_ an expression here is to recognise, purely from its syntax, which
`Bytes.Encode` or `Bytes.Decode` combinators it is built from. Nothing is
evaluated. A combinator is identified by looking up which global its
specialization is of (`Globals`) and finding an `elm/bytes` global (`Bytes.Encode.*`,
`Bytes.Decode.*`, the `Bytes` endianness constructors); a few `elm/core` list,
comparison and arithmetic functions are recognised the same way, some of them
also as kernels, and the primitive decoders also as the `Bytes` kernel reads
they wrap.

The work comes in two halves, one for each direction, and each half has two
steps: reify an expression into a tree of nodes (`EncoderNode`,
`DecoderNode`), then flatten the nodes into Loop IR operations (`nodesToOps`,
`decoderNodeToOps`).

The inliner may have rewritten the program before it is reified, so a
combinator may appear in more than one form: as a call of the `elm/bytes`
global, as a curried call `(f a) b`, as the encoder constructor it is defined
by (`U8`, `I16`, `Utf8`, `Seq`, ...), or behind `let` bindings. A scope
(`Compiler.GenerateMlir.BytesFusion.Scope`) lets the reifier see through such bindings: it is
supplied by the caller, extended with every binding the reifier walks past, and says what a name stands for at each place.

The two halves differ in what happens to a piece they do not recognise. An
encoder is reified _partially_: an unrecognised subtree becomes an `EOpaque`
node, written at run time by the ordinary encoder, while the rest is still
fused. A decoder is all or nothing: one unrecognised piece makes the whole
reification fail.

Much of the decoder half is the recognition of two `Bytes.Decode.loop` idioms:
a count loop, which reads a given number of items, and a sentinel loop, which
reads integers until one equals a given literal. After inlining, `succeed`,
`map` and `andThen` may appear as their inlined bodies, so the matchers look
through those as well as through calls.


# Types

@docs EncoderNode, DecoderNode, BodyLookup, Globals


# Reification

@docs reifyEncoderWith, reifyDecoder


# Loop IR Conversion

@docs nodesToOps, decoderNodeToOps, bindLoopLists, nodeExprs


# Auxiliary Types

@docs CountSource, Length, LengthDecoder

-}

import Compiler.Core.Name exposing (Name)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.GenerateMlir.BytesFusion.LoopIR as IR exposing (Endianness(..), Op(..), WidthExpr(..))
import Compiler.GenerateMlir.BytesFusion.Scope as Scope exposing (Scope)
import Compiler.IR.Mono as Mono exposing (MonoExpr(..))
import Compiler.IR.Mono.Closure as Closure
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Mono.Traverse as MonoTraverse
import Set exposing (Set)
import System.Crash exposing (crash)


{-| The parameters and body of named functions, keyed by specialization id,
which the encoder reifier may look inside.

When the function `f` of a `sequence` over `List.map f xs` (the `ELoop` of
`EncoderNode`) is a named function rather than a lambda, its body is looked up
here and reified as a lambda's would be. A function missing from the table is not
looked inside, and such a list is then not fused as a loop.

-}
type alias BodyLookup =
    Reads.SpecTable ( List ( Name, Mono.MonoType ), Mono.MonoExpr )


{-| The global of each specialization.
-}
type alias Globals =
    Reads.SpecTable Mono.Global


{-| One write in a recognised encoder. An encoder reifies to a flat list of
these: a `sequence` contributes its elements' nodes in order, not a nested
node. An expression in a node may have `let`s and destructurings put around it
that were looked through to reach it.

`EU8` to `EF64` write one fixed-width number, of the width and kind their names
give. Signed and unsigned writes of the same width share a node, since they
write the same bytes. The `MonoExpr` is the value to write.

`EBytes` copies a bytes value, and `EUtf8` writes a string as UTF-8; their
widths are known only at run time.

`ELoop` writes a list whose length was written just before it, the shape

    sequence (unsignedInt32 endian (List.length xs) :: List.map f xs)

which can reify to an `EU32` followed by an `ELoop`. `itemWrites` are the writes
for one element, each of a constant width (see `FixedWrite`). `itemVar` is the
name by which `itemWrites` refer to the current element, and `itemType` is its
type. `iterExpr` is `xs`, and `countExpr` is the `List.length xs` call itself,
also used to size the buffer.

The same loop with no length before it, `sequence (List.map f xs)`, can reify to
an `ELoop` alone whose `countExpr` is `Nothing`: the buffer is then sized by
counting the list's elements at run time.

`EOpaque` is an encoder subtree that was not recognised. It is written at run
time by the ordinary encoder, and its width is measured at run time too.

-}
type EncoderNode
    = EU8 Mono.MonoExpr
    | EU16 Endianness Mono.MonoExpr
    | EU32 Endianness Mono.MonoExpr
    | EF32 Endianness Mono.MonoExpr
    | EF64 Endianness Mono.MonoExpr
    | EBytes Mono.MonoExpr
    | EUtf8 Mono.MonoExpr
    | ELoop
        { itemVar : String
        , itemType : Mono.MonoType
        , itemWrites : List FixedWrite
        , iterExpr : Mono.MonoExpr
        , countExpr : Maybe Mono.MonoExpr
        }
    | EOpaque Mono.MonoExpr


{-| A write of a number of bytes known at compile time: the numeric writes
`EU8` to `EF64` of `EncoderNode`, which are the only writes an `ELoop` item may
make, because the buffer is sized as the count times one item's width.
-}
type FixedWrite
    = FU8 Mono.MonoExpr
    | FU16 Endianness Mono.MonoExpr
    | FU32 Endianness Mono.MonoExpr
    | FF32 Endianness Mono.MonoExpr
    | FF64 Endianness Mono.MonoExpr


{-| A recognised decoder, as a tree that mirrors the `Bytes.Decode`
combinators it was built from.

`DU8` to `DF64` read one fixed-width number; `DS` is signed, `DU` unsigned and
`DF` a float.

`DBytes` and `DString` read a bytes value or a UTF-8 string of a length in bytes.

An expression in a node means what it says where the fused decoder is emitted: the names that were looked through to find
the decoder have been taken out of it (`Scope.close`).

`DSucceed` produces the value of its expression without reading, and `DFail`
fails the decoder.

`DMap` to `DMap5` run their decoders in order and apply the function
expression to their results.

`DLengthPrefixedString` and `DLengthPrefixedBytes` read an integer and then a
string or bytes value of that length.

`DAndThen` is an `andThen` in general form: the first decoder, the number of the
callback's parameter (`Scope.parameter`), and the decoder the callback's body reifies to.

`DCountLoop` is a `loop` that reads a given number of items; `DSentinelLoop`
is a `loop` that reads integers until one equals an integer literal. Each
carries the order of the list it produces and its item read, one fixed-width
read; `DSentinelLoop` also carries the integer that ends the list.

-}
type DecoderNode
    = DU8
    | DS8
    | DU16 Endianness
    | DS16 Endianness
    | DU32 Endianness
    | DS32 Endianness
    | DF32 Endianness
    | DF64 Endianness
    | DBytes Length
    | DString Length
    | DSucceed Mono.MonoExpr
    | DFail
    | DMap Mono.MonoExpr DecoderNode
    | DMap2 Mono.MonoExpr DecoderNode DecoderNode
    | DMap3 Mono.MonoExpr DecoderNode DecoderNode DecoderNode
    | DMap4 Mono.MonoExpr DecoderNode DecoderNode DecoderNode DecoderNode
    | DMap5 Mono.MonoExpr DecoderNode DecoderNode DecoderNode DecoderNode DecoderNode
    | DLengthPrefixedString LengthDecoder
    | DLengthPrefixedBytes LengthDecoder
    | DAndThen DecoderNode Int DecoderNode
    | DCountLoop CountSource IR.ListOrder IR.FixedRead
    | DSentinelLoop Int IR.ListOrder IR.FixedRead


{-| The integer read that supplies the length of a `DLengthPrefixedString` or
`DLengthPrefixedBytes`: its width, whether it is signed, and its byte order.
-}
type LengthDecoder
    = LenU8
    | LenU16 Endianness
    | LenU32 Endianness
    | LenI8
    | LenI16 Endianness
    | LenI32 Endianness


{-| The length in bytes of a `DBytes` or `DString`: the result of the first decoder of an enclosing `andThen`, given
by the number of the callback's parameter (`Scope.parameter`), or an expression.
-}
type Length
    = LengthFromParameter Int
    | LengthExpression Mono.MonoExpr


{-| Where the number of items of a `DCountLoop` comes from.

`CountConst` is an `Int` literal, written directly or bound by a `let`.
`CountFromParameter` is the result of the first decoder of an enclosing `andThen`, given by the number of the callback's
parameter (`Scope.parameter`). `CountExpression` is any other local variable, or what it is bound to, and is compiled
where the loop is emitted.

-}
type CountSource
    = CountFromParameter Int
    | CountConst Int
    | CountExpression Mono.MonoExpr


{-| Reifies an encoder expression into the list of writes it performs, or
returns `Nothing` when that list would be a single `EOpaque`.

Recognition is partial: a subtree that is not recognised becomes an `EOpaque`
node and the rest is still reified. A single `EOpaque` is refused because a fused
encoder that only hands its value to the run-time encoder gains nothing over
calling it directly.

`bodyLookup` supplies the bodies of named functions mapped over a list (see
`BodyLookup`), and `scope` the expressions bound to `let` names in scope.

-}
reifyEncoderWith : BodyLookup -> Globals -> Scope -> Mono.MonoExpr -> Maybe (List EncoderNode)
reifyEncoderWith bodyLookup globals scope expr =
    case reifyEncoderHelp bodyLookup globals scope expr of
        [ EOpaque _ ] ->
            Nothing

        nodes ->
            Just nodes


{-| Reifies an encoder expression as `reifyEncoderHelpStrict` does, except that
an expression it does not recognise becomes `[ EOpaque expr ]`. This is what
lets one unrecognised subtree leave the rest of the encoder fused.
-}
reifyEncoderHelp : BodyLookup -> Globals -> Scope -> Mono.MonoExpr -> List EncoderNode
reifyEncoderHelp bodyLookup globals scope expr =
    case reifyEncoderHelpStrict bodyLookup globals scope expr of
        Just result ->
            result

        Nothing ->
            [ EOpaque expr ]


{-| Reifies an encoder expression, or returns `Nothing` when its outermost form
is not recognised.

Recognised forms are a call that `reifyBytesEncodeCall` accepts, direct, curried,
or through a local variable bound to a partial call; a `let` of a `MonoDef`, whose
binding is added to `scope` and put around every value under it that reads it
(see `letInNode`); a destructuring, which is put around every value under
it (see `destructInNode`); and a local variable bound in `scope`. The elements
of a list literal given to `sequence` are reified with `reifyEncoderHelp`, so they
may still be opaque.

-}
reifyEncoderHelpStrict : BodyLookup -> Globals -> Scope -> Mono.MonoExpr -> Maybe (List EncoderNode)
reifyEncoderHelpStrict bodyLookup globals scope expr =
    case expr of
        Mono.MonoCall _ func args _ _ ->
            case func of
                Mono.MonoVarGlobal _ specId _ ->
                    case Reads.inSlice specId globals of
                        Just (Mono.Global (ModuleName.Canonical pkg moduleName) name) ->
                            if pkg == Pkg.bytes && moduleName == "Bytes.Encode" then
                                reifyBytesEncodeCall bodyLookup globals scope name args

                            else
                                Nothing

                        _ ->
                            Nothing

                Mono.MonoCall _ innerFunc innerArgs _ _ ->
                    case innerFunc of
                        Mono.MonoVarGlobal _ innerSpecId _ ->
                            case Reads.inSlice innerSpecId globals of
                                Just (Mono.Global (ModuleName.Canonical pkg2 moduleName2) name2) ->
                                    if pkg2 == Pkg.bytes && moduleName2 == "Bytes.Encode" then
                                        reifyBytesEncodeCall bodyLookup globals scope name2 (innerArgs ++ args)

                                    else
                                        Nothing

                                _ ->
                                    Nothing

                        _ ->
                            Nothing

                Mono.MonoVarLocal funcName _ ->
                    case Scope.letBound funcName scope of
                        Just (Mono.MonoCall _ innerFunc innerArgs _ _) ->
                            case innerFunc of
                                Mono.MonoVarGlobal _ innerSpecId _ ->
                                    case Reads.inSlice innerSpecId globals of
                                        Just (Mono.Global (ModuleName.Canonical pkg2 moduleName2) name2) ->
                                            if pkg2 == Pkg.bytes && moduleName2 == "Bytes.Encode" then
                                                reifyBytesEncodeCall bodyLookup globals scope name2 (innerArgs ++ args)

                                            else
                                                Nothing

                                        _ ->
                                            Nothing

                                _ ->
                                    Nothing

                        _ ->
                            Nothing

                _ ->
                    Nothing

        Mono.MonoLet def body _ ->
            case def of
                Mono.MonoDef name defExpr ->
                    reifyEncoderHelp bodyLookup globals (Scope.bindLet name defExpr scope) body
                        |> traverseMaybe (letInNode name defExpr)

                _ ->
                    Nothing

        Mono.MonoVarLocal name _ ->
            case Scope.letBound name scope of
                Just cachedExpr ->
                    Just (reifyEncoderHelp bodyLookup globals scope cachedExpr)

                Nothing ->
                    Nothing

        Mono.MonoDestruct destructor body _ ->
            reifyEncoderHelp bodyLookup globals (Scope.bindDestructor destructor scope) body
                |> traverseMaybe (destructInNode destructor)

        _ ->
            Nothing


{-| Gives the list of each loop that counts its list at run time (an `ELoop`
whose `countExpr` is `Nothing`) a name of its own, and returns the names with
the expressions they stand for, and the nodes with each such list replaced by
its name.

Such a list is read twice, once to count it and once to write it. Compiling
its expression once, bound to the name, before the fused encoder, keeps the
two from computing it twice, and from defining the names bound inside it
twice.

-}
bindLoopLists : List EncoderNode -> ( List ( Name, Mono.MonoExpr ), List EncoderNode )
bindLoopLists nodes =
    List.foldl
        (\node ( binds, acc ) ->
            case node of
                ELoop r ->
                    case r.countExpr of
                        Nothing ->
                            let
                                name : Name
                                name =
                                    "bf$list" ++ String.fromInt (List.length binds)
                            in
                            ( ( name, r.iterExpr ) :: binds
                            , ELoop { r | iterExpr = Mono.MonoVarLocal name (Mono.typeOf r.iterExpr) } :: acc
                            )

                        Just _ ->
                            ( binds, node :: acc )

                _ ->
                    ( binds, node :: acc )
        )
        ( [], [] )
        nodes
        |> (\( binds, acc ) -> ( List.reverse binds, List.reverse acc ))


{-| Returns every expression the nodes compute at run time: each write's
value, and each loop's list, count and item values. A loop's item values may
refer to its `itemVar`, which is bound only inside the loop.
-}
nodeExprs : List EncoderNode -> List Mono.MonoExpr
nodeExprs nodes =
    let
        exprsOf : EncoderNode -> List Mono.MonoExpr
        exprsOf node =
            case node of
                EU8 expr ->
                    [ expr ]

                EU16 _ expr ->
                    [ expr ]

                EU32 _ expr ->
                    [ expr ]

                EF32 _ expr ->
                    [ expr ]

                EF64 _ expr ->
                    [ expr ]

                EBytes expr ->
                    [ expr ]

                EUtf8 expr ->
                    [ expr ]

                ELoop r ->
                    r.iterExpr :: (Maybe.withDefault [] (Maybe.map List.singleton r.countExpr) ++ List.map fixedWriteExpr r.itemWrites)

                EOpaque expr ->
                    [ expr ]
    in
    List.concatMap exprsOf nodes


{-| Puts the destructuring `destructor` around every expression in `node`, or returns `Nothing` when it cannot go around
one of them (see `bindInNode`).

A function whose parameter is a pattern, such as `encode (Triangle t) = ...`,
starts with a destructuring that binds `t`, and the values its writes take
refer to `t`. Each of those values is compiled on its own, so each gets the
destructuring that binds what it refers to.

-}
destructInNode : Mono.MonoDestructor -> EncoderNode -> Maybe EncoderNode
destructInNode ((Mono.MonoDestructor name path _) as destructor) =
    bindInNode name
        (Mono.MonoVarLocal (MonoTraverse.pathRoot path) Mono.MUnit)
        (\expr -> Mono.MonoDestruct destructor expr (Mono.typeOf expr))


{-| Puts the binding of `name` to `bound` around every expression in `node`
that refers to `name`, or returns `Nothing` when it cannot go around one of them (see `bindInNode`).

A `let` inside an encoder, such as `tile` in

    encode (Tri t) =
        let
            tile = Maybe.withDefault zero t.tile
        in
        sequence [ unsignedInt32 LE tile.left, ... ]

is looked through to find the encoder, and each value that reads it gets the
binding, as with `destructInNode`. That includes a value under a destructuring
of it, `let (Tri t) = f x`, which binds `_v0 = f x` and reads
`_v0` in its path.

-}
letInNode : Name -> Mono.MonoExpr -> EncoderNode -> Maybe EncoderNode
letInNode name bound =
    bindInNode name
        bound
        (\expr ->
            if readsLocal name expr then
                Mono.MonoLet (Mono.MonoDef name bound) expr (Mono.typeOf expr)

            else
                expr
        )


{-| Puts a binding of `name` around the expressions in `node`, by `wrap`. `bound` is an expression that reads what the binding reads.

The item of a loop is bound outside its writes, so inside a binding put around them. When both bind the same name the
writes mean the item, and get no binding. When the binding reads a variable with the name of the item, that is another variable than
the item. A write that needs the binding then has no form here, and the result is `Nothing`.

-}
bindInNode : Name -> Mono.MonoExpr -> (Mono.MonoExpr -> Mono.MonoExpr) -> EncoderNode -> Maybe EncoderNode
bindInNode name bound wrap node =
    case node of
        ELoop r ->
            if r.itemVar == name then
                Just (mapNodeExprs identity wrap node)

            else if readsLocal r.itemVar bound then
                if List.any (fixedWriteExpr >> readsLocal name) r.itemWrites then
                    Nothing

                else
                    Just (mapNodeExprs identity wrap node)

            else
                Just (mapNodeExprs wrap wrap node)

        _ ->
            Just (mapNodeExprs wrap wrap node)


{-| Returns whether `expr` refers to a local named `name`: as a variable, as the
function of a tail call, as the value a `case` matches, or as the root of a
destructuring's path. A binding of the same name inside `expr` is not taken into
account.
-}
readsLocal : Name -> Mono.MonoExpr -> Bool
readsLocal name expr =
    MonoTraverse.foldExpr
        (\e found ->
            found
                || (case e of
                        Mono.MonoVarLocal n _ ->
                            n == name

                        Mono.MonoTailCall n _ _ ->
                            n == name

                        Mono.MonoCase _ root _ _ _ ->
                            root == name

                        Mono.MonoDestruct (Mono.MonoDestructor _ path _) _ _ ->
                            MonoTraverse.pathRoot path == name

                        _ ->
                            False
                   )
        )
        False
        expr


{-| Applies `wrapItem` to the values of the writes of a loop, and `wrap` to every other expression in `node`.
-}
mapNodeExprs : (Mono.MonoExpr -> Mono.MonoExpr) -> (Mono.MonoExpr -> Mono.MonoExpr) -> EncoderNode -> EncoderNode
mapNodeExprs wrapItem wrap node =
    let
        wrapFixed : FixedWrite -> FixedWrite
        wrapFixed write =
            case write of
                FU8 expr ->
                    FU8 (wrapItem expr)

                FU16 endian expr ->
                    FU16 endian (wrapItem expr)

                FU32 endian expr ->
                    FU32 endian (wrapItem expr)

                FF32 endian expr ->
                    FF32 endian (wrapItem expr)

                FF64 endian expr ->
                    FF64 endian (wrapItem expr)
    in
    case node of
        EU8 expr ->
            EU8 (wrap expr)

        EU16 endian expr ->
            EU16 endian (wrap expr)

        EU32 endian expr ->
            EU32 endian (wrap expr)

        EF32 endian expr ->
            EF32 endian (wrap expr)

        EF64 endian expr ->
            EF64 endian (wrap expr)

        EBytes expr ->
            EBytes (wrap expr)

        EUtf8 expr ->
            EUtf8 (wrap expr)

        ELoop r ->
            ELoop
                { r
                    | itemWrites = List.map wrapFixed r.itemWrites
                    , iterExpr = wrap r.iterExpr
                    , countExpr = Maybe.map wrap r.countExpr
                }

        EOpaque expr ->
            EOpaque (wrap expr)


{-| Reifies a saturated call of the `Bytes.Encode` function or constructor
`name` to `args`, or returns `Nothing` for any other name or argument count,
or when an endianness or the list of a `sequence` is not recognised.

The constructors (`U8`, `I16`, `F64`, `Bytes`, `Utf8`, `Seq`, ...) are the forms
the encoder functions take once inlined; `Utf8` and `Seq` carry a precomputed
width, which is ignored. The list of a `sequence` or `Seq` is reified by
`reifyEncoderList`.

-}
reifyBytesEncodeCall : BodyLookup -> Globals -> Scope -> String -> List Mono.MonoExpr -> Maybe (List EncoderNode)
reifyBytesEncodeCall bodyLookup globals scope name args =
    case ( name, args ) of
        ( "sequence", [ listExpr ] ) ->
            reifyEncoderList bodyLookup globals scope listExpr

        ( "unsignedInt8", [ valueExpr ] ) ->
            Just [ EU8 valueExpr ]

        ( "signedInt8", [ valueExpr ] ) ->
            Just [ EU8 valueExpr ]

        ( "U8", [ valueExpr ] ) ->
            Just [ EU8 valueExpr ]

        ( "I8", [ valueExpr ] ) ->
            Just [ EU8 valueExpr ]

        ( "unsignedInt16", [ endiannessExpr, valueExpr ] ) ->
            reifyEndianness globals endiannessExpr
                |> Maybe.map (\e -> [ EU16 e valueExpr ])

        ( "signedInt16", [ endiannessExpr, valueExpr ] ) ->
            reifyEndianness globals endiannessExpr
                |> Maybe.map (\e -> [ EU16 e valueExpr ])

        ( "U16", [ endiannessExpr, valueExpr ] ) ->
            reifyEndianness globals endiannessExpr
                |> Maybe.map (\e -> [ EU16 e valueExpr ])

        ( "I16", [ endiannessExpr, valueExpr ] ) ->
            reifyEndianness globals endiannessExpr
                |> Maybe.map (\e -> [ EU16 e valueExpr ])

        ( "unsignedInt32", [ endiannessExpr, valueExpr ] ) ->
            reifyEndianness globals endiannessExpr
                |> Maybe.map (\e -> [ EU32 e valueExpr ])

        ( "signedInt32", [ endiannessExpr, valueExpr ] ) ->
            reifyEndianness globals endiannessExpr
                |> Maybe.map (\e -> [ EU32 e valueExpr ])

        ( "U32", [ endiannessExpr, valueExpr ] ) ->
            reifyEndianness globals endiannessExpr
                |> Maybe.map (\e -> [ EU32 e valueExpr ])

        ( "I32", [ endiannessExpr, valueExpr ] ) ->
            reifyEndianness globals endiannessExpr
                |> Maybe.map (\e -> [ EU32 e valueExpr ])

        ( "float32", [ endiannessExpr, valueExpr ] ) ->
            reifyEndianness globals endiannessExpr
                |> Maybe.map (\e -> [ EF32 e valueExpr ])

        ( "float64", [ endiannessExpr, valueExpr ] ) ->
            reifyEndianness globals endiannessExpr
                |> Maybe.map (\e -> [ EF64 e valueExpr ])

        ( "F32", [ endiannessExpr, valueExpr ] ) ->
            reifyEndianness globals endiannessExpr
                |> Maybe.map (\e -> [ EF32 e valueExpr ])

        ( "F64", [ endiannessExpr, valueExpr ] ) ->
            reifyEndianness globals endiannessExpr
                |> Maybe.map (\e -> [ EF64 e valueExpr ])

        ( "bytes", [ bytesExpr ] ) ->
            Just [ EBytes bytesExpr ]

        ( "Bytes", [ bytesExpr ] ) ->
            Just [ EBytes bytesExpr ]

        ( "string", [ stringExpr ] ) ->
            Just [ EUtf8 stringExpr ]

        ( "Utf8", [ _, stringExpr ] ) ->
            Just [ EUtf8 stringExpr ]

        ( "Seq", [ _, listExpr ] ) ->
            reifyEncoderList bodyLookup globals scope listExpr

        _ ->
            Nothing


{-| Reifies the list argument of a `sequence` into the writes of all its
encoders, in order, or returns `Nothing` when the list's shape is not known.

The list is recognised as a list literal, whose elements are each reified with
`reifyEncoderHelp`, as the length-prefixed shape `header :: List.map f xs`
(see `reifyLengthPrefixedLoop`), or as `List.map f xs` alone (see
`reifyUncountedLoop`). A `MonoDef` `let` around the list, or a local variable bound
in `scope`, is seen through, which is how a list bound by
an inlined helper's `let` is still recognised.

-}
reifyEncoderList : BodyLookup -> Globals -> Scope -> Mono.MonoExpr -> Maybe (List EncoderNode)
reifyEncoderList bodyLookup globals scope listExpr =
    case listExpr of
        Mono.MonoList _ items _ ->
            Just (List.concatMap (reifyEncoderHelp bodyLookup globals scope) items)

        Mono.MonoCall _ funcExpr args _ _ ->
            case ( reifyListConsCall globals funcExpr args, args ) of
                ( Just ( headerExpr, tailExpr ), _ ) ->
                    reifyLengthPrefixedLoop bodyLookup globals scope headerExpr tailExpr

                _ ->
                    reifyUncountedLoop bodyLookup globals scope listExpr

        Mono.MonoLet (Mono.MonoDef name boundExpr) body _ ->
            reifyEncoderList bodyLookup globals (Scope.bindLet name boundExpr scope) body
                |> Maybe.andThen (traverseMaybe (letInNode name boundExpr))

        Mono.MonoVarLocal name _ ->
            case Scope.letBound name scope of
                Just cachedExpr ->
                    reifyEncoderList bodyLookup globals scope cachedExpr

                Nothing ->
                    Nothing

        _ ->
            Nothing


{-| Returns the head and the tail when `funcExpr` applied to `args` is `::`,
written either as the `List` kernel `cons` or as the `elm/core` global
`List.cons`, with both arguments.
-}
reifyListConsCall : Globals -> Mono.MonoExpr -> List Mono.MonoExpr -> Maybe ( Mono.MonoExpr, Mono.MonoExpr )
reifyListConsCall globals funcExpr args =
    case ( funcExpr, args ) of
        ( Mono.MonoVarKernel _ _ "List" "cons" _, [ headerExpr, tailExpr ] ) ->
            Just ( headerExpr, tailExpr )

        ( Mono.MonoVarGlobal _ specId _, [ headerExpr, tailExpr ] ) ->
            case Reads.inSlice specId globals of
                Just (Mono.Global (ModuleName.Canonical pkg "List") "cons") ->
                    if pkg == Pkg.core then
                        Just ( headerExpr, tailExpr )

                    else
                        Nothing

                _ ->
                    Nothing

        _ ->
            Nothing


{-| Returns the function and the list when `expr` is a call of the `elm/core`
global `List.map` with both arguments.
-}
reifyListMapCall : Globals -> Mono.MonoExpr -> Maybe ( Mono.MonoExpr, Mono.MonoExpr )
reifyListMapCall globals expr =
    case expr of
        Mono.MonoCall _ (Mono.MonoVarGlobal _ specId _) [ mapFn, iterExpr ] _ _ ->
            case Reads.inSlice specId globals of
                Just (Mono.Global (ModuleName.Canonical pkg "List") "map") ->
                    if pkg == Pkg.core then
                        Just ( mapFn, iterExpr )

                    else
                        Nothing

                _ ->
                    Nothing

        _ ->
            Nothing


{-| Returns the list when `expr` is a call of the `elm/core` global
`List.length`.
-}
reifyListLengthCall : Globals -> Mono.MonoExpr -> Maybe Mono.MonoExpr
reifyListLengthCall globals expr =
    case expr of
        Mono.MonoCall _ (Mono.MonoVarGlobal _ specId _) [ iterExpr ] _ _ ->
            case Reads.inSlice specId globals of
                Just (Mono.Global (ModuleName.Canonical pkg "List") "length") ->
                    if pkg == Pkg.core then
                        Just iterExpr

                    else
                        Nothing

                _ ->
                    Nothing

        _ ->
            Nothing


{-| Returns whether `a` and `b` are the same local variable. Any other pair of
expressions, even identical ones, gives `False`.
-}
sameIterExpr : Mono.MonoExpr -> Mono.MonoExpr -> Bool
sameIterExpr a b =
    case ( a, b ) of
        ( Mono.MonoVarLocal n1 _, Mono.MonoVarLocal n2 _ ) ->
            n1 == n2

        _ ->
            False


{-| Reifies the list `headerExpr :: tailExpr` as a length-prefixed list,
returning `[ EU32 ..., ELoop ... ]`, or `Nothing` when it is not one.

It is one when `tailExpr` is `List.map f xs`, `headerExpr` is
`unsignedInt32 endian (List.length xs)` with the same local variable `xs` (see
`matchLengthPrefixHeader`), and `f`'s body reifies to constant-width writes
(see `reifyMapBody`).

-}
reifyLengthPrefixedLoop : BodyLookup -> Globals -> Scope -> Mono.MonoExpr -> Mono.MonoExpr -> Maybe (List EncoderNode)
reifyLengthPrefixedLoop bodyLookup globals scope headerExpr tailExpr =
    case reifyListMapCall globals tailExpr of
        Nothing ->
            Nothing

        Just ( mapFn, iterExpr ) ->
            case matchLengthPrefixHeader globals headerExpr iterExpr of
                Nothing ->
                    Nothing

                Just ( headerNode, countExpr ) ->
                    case reifyMapBody bodyLookup globals scope mapFn iterExpr (Just countExpr) of
                        Nothing ->
                            Nothing

                        Just loopNode ->
                            Just [ headerNode, loopNode ]


{-| Reifies `List.map f xs`, the list of a `sequence` with no length written
before it, as an `ELoop` that counts `xs` at run time, or returns `Nothing` when
it is not one.

`xs` must be a local variable, and `f` as `reifyMapBody` requires.

-}
reifyUncountedLoop : BodyLookup -> Globals -> Scope -> Mono.MonoExpr -> Maybe (List EncoderNode)
reifyUncountedLoop bodyLookup globals scope listExpr =
    case reifyListMapCall globals listExpr of
        Just ( mapFn, (Mono.MonoVarLocal _ _) as iterExpr ) ->
            reifyMapBody bodyLookup globals scope mapFn iterExpr Nothing
                |> Maybe.map List.singleton

        _ ->
            Nothing


{-| Matches the header of a length-prefixed list: a call of the `Bytes.Encode`
global `unsignedInt32` or `U32` to an endianness and `List.length` of the local
variable `iterExpr`. Returns the `EU32` write and the `List.length` call.

Only a direct, saturated call of the global is matched, not a curried call or
one reached through a `let`.

-}
matchLengthPrefixHeader : Globals -> Mono.MonoExpr -> Mono.MonoExpr -> Maybe ( EncoderNode, Mono.MonoExpr )
matchLengthPrefixHeader globals headerExpr iterExpr =
    case headerExpr of
        Mono.MonoCall _ (Mono.MonoVarGlobal _ specId _) [ endianExpr, lengthCall ] _ _ ->
            case Reads.inSlice specId globals of
                Just (Mono.Global (ModuleName.Canonical pkg "Bytes.Encode") name) ->
                    if pkg == Pkg.bytes && (name == "unsignedInt32" || name == "U32") then
                        case ( reifyEndianness globals endianExpr, reifyListLengthCall globals lengthCall ) of
                            ( Just endian, Just lengthIterExpr ) ->
                                if sameIterExpr lengthIterExpr iterExpr then
                                    Just ( EU32 endian lengthCall, lengthCall )

                                else
                                    Nothing

                            _ ->
                                Nothing

                    else
                        Nothing

                _ ->
                    Nothing

        _ ->
            Nothing


{-| Builds the `ELoop` for `List.map mapFn iterExpr`, with `countExpr` as its
count (`Nothing` to count the list at run time), or returns `Nothing` when
`mapFn`'s body is not known or not constant-width.

`mapFn` may be a lambda of one parameter, or a named function found in
`bodyLookup` with one parameter. The function's parameter becomes the loop's
`itemVar`. Anything else, such as a function passed in as a parameter or a
kernel, gives `Nothing`.

The body must reify to fixed-width numeric writes only (see
`asFixedWrite`), because the buffer is sized as the count times one item's
width.

-}
reifyMapBody : BodyLookup -> Globals -> Scope -> Mono.MonoExpr -> Mono.MonoExpr -> Maybe Mono.MonoExpr -> Maybe EncoderNode
reifyMapBody bodyLookup globals scope mapFn iterExpr countExpr =
    case mapFn of
        Mono.MonoClosure _ _ _ ->
            viewUnaryClosure mapFn
                |> Maybe.andThen
                    (\( paramName, paramType, body ) ->
                        buildLoopNode bodyLookup globals scope paramName paramType body iterExpr countExpr
                    )

        Mono.MonoVarGlobal _ specId _ ->
            case Reads.inSlice specId bodyLookup of
                Just ( [ ( paramName, paramType ) ], body ) ->
                    buildLoopNode bodyLookup globals Scope.empty paramName paramType body iterExpr countExpr

                _ ->
                    Nothing

        _ ->
            Nothing


{-| Views a lambda of one parameter as its parameter's name and type and its
body, or returns `Nothing` for any other expression.

The functions it is used on (a mapped function, an `andThen` callback, a loop's
step function) take one argument and return a custom type (`Encoder`, `Decoder`,
`Step`), so a lambda standing for one has one parameter.

-}
viewUnaryClosure : MonoExpr -> Maybe ( Name, Mono.MonoType, MonoExpr )
viewUnaryClosure expr =
    case expr of
        Mono.MonoClosure info body _ ->
            case info.params of
                [ ( name, paramType ) ] ->
                    Just ( name, paramType, body )

                _ ->
                    Nothing

        _ ->
            Nothing


{-| Builds the `ELoop` whose item is the parameter `paramName` and whose writes
are `body` reified, or returns `Nothing` when any of those writes lacks a
constant width.

`paramType` is the type of the list's elements. It is kept because the writes
are numeric but the element they read from may be of any type, a record for
instance.

A name that a `let` around an encoder in `body` binds gets its binding through
`letInNode`, wrapped around each write that reads it, so it cannot be taken for a
`let` of the same name elsewhere in the program. Wrapping, unlike putting the
bound expression at each use, also leaves a closure in the body as written, so a
lambda compiled here and from its own binding is the same lambda.

-}
buildLoopNode : BodyLookup -> Globals -> Scope -> String -> Mono.MonoType -> Mono.MonoExpr -> Mono.MonoExpr -> Maybe Mono.MonoExpr -> Maybe EncoderNode
buildLoopNode bodyLookup globals scope paramName paramType body iterExpr countExpr =
    reifyEncoderHelp bodyLookup globals (Scope.bindOther paramName scope) body
        |> traverseMaybe asFixedWrite
        |> Maybe.map
            (\itemWrites ->
                ELoop
                    { itemVar = paramName
                    , itemType = paramType
                    , itemWrites = itemWrites
                    , iterExpr = iterExpr
                    , countExpr = countExpr
                    }
            )


{-| Returns `node` as a fixed-width write when it is one of the numeric writes
`EU8` to `EF64`, and `Nothing` for any other node.
-}
asFixedWrite : EncoderNode -> Maybe FixedWrite
asFixedWrite node =
    case node of
        EU8 expr ->
            Just (FU8 expr)

        EU16 endian expr ->
            Just (FU16 endian expr)

        EU32 endian expr ->
            Just (FU32 endian expr)

        EF32 endian expr ->
            Just (FF32 endian expr)

        EF64 endian expr ->
            Just (FF64 endian expr)

        EBytes _ ->
            Nothing

        EUtf8 _ ->
            Nothing

        ELoop _ ->
            Nothing

        EOpaque _ ->
            Nothing


{-| Returns the value a fixed-width write writes.
-}
fixedWriteExpr : FixedWrite -> Mono.MonoExpr
fixedWriteExpr write =
    case write of
        FU8 expr ->
            expr

        FU16 _ expr ->
            expr

        FU32 _ expr ->
            expr

        FF32 _ expr ->
            expr

        FF64 _ expr ->
            expr


{-| Returns the number of bytes a fixed-width write writes.
-}
fixedWriteWidth : FixedWrite -> Int
fixedWriteWidth write =
    case write of
        FU8 _ ->
            1

        FU16 _ _ ->
            2

        FU32 _ _ ->
            4

        FF32 _ _ ->
            4

        FF64 _ _ ->
            8


{-| Returns the values of `f` applied to every element of `xs`, in order, or
`Nothing` if any of them is `Nothing`.
-}
traverseMaybe : (a -> Maybe b) -> List a -> Maybe (List b)
traverseMaybe f xs =
    List.foldr (\x acc -> Maybe.map2 (::) (f x) acc) (Just []) xs


{-| Returns the byte order `expr` names when it is the `elm/bytes` constructor
`Bytes.LE` or `Bytes.BE`. Any other expression, a local variable included,
gives `Nothing`.
-}
reifyEndianness : Globals -> Mono.MonoExpr -> Maybe Endianness
reifyEndianness globals expr =
    case expr of
        Mono.MonoVarGlobal _ specId _ ->
            case Reads.inSlice specId globals of
                Just (Mono.Global (ModuleName.Canonical pkg moduleName) name) ->
                    if pkg == Pkg.bytes && moduleName == "Bytes" then
                        case name of
                            "LE" ->
                                Just LE

                            "BE" ->
                                Just BE

                            _ ->
                                Nothing

                    else
                        Nothing

                _ ->
                    Nothing

        _ ->
            Nothing


{-| Returns the Loop IR encoder for `nodes`: a buffer of their total width (see
`computeWidth`) and one write per node in order. The cursor is named `"cur"`.
-}
nodesToOps : List EncoderNode -> IR.EncoderProgram
nodesToOps nodes =
    let
        cursorName =
            "cur"
    in
    { cursor = cursorName
    , width = computeWidth nodes
    , writes = List.map (nodeToOp cursorName) nodes
    }


{-| Returns the Loop IR write for one node, on the cursor `cursorName`. An
`ELoop` becomes a `WriteEachItem` whose per-item width is the sum of its
writes' widths.
-}
nodeToOp : String -> EncoderNode -> Op
nodeToOp cursorName node =
    case node of
        EU8 expr ->
            WriteU8 cursorName expr

        EU16 endian expr ->
            WriteU16 cursorName endian expr

        EU32 endian expr ->
            WriteU32 cursorName endian expr

        EF32 endian expr ->
            WriteF32 cursorName endian expr

        EF64 endian expr ->
            WriteF64 cursorName endian expr

        EBytes expr ->
            WriteBytesCopy cursorName expr

        EUtf8 expr ->
            WriteUtf8 cursorName expr

        ELoop r ->
            WriteEachItem
                { cursorName = cursorName
                , itemVar = r.itemVar
                , itemType = r.itemType
                , bodyOps = List.map (fixedWriteToOp cursorName) r.itemWrites
                , iterExpr = r.iterExpr
                , itemByteWidth = sumFixedWidths r.itemWrites
                }

        EOpaque expr ->
            WriteOpaque cursorName expr


{-| Returns the Loop IR write for one fixed-width write, on the cursor
`cursorName`.
-}
fixedWriteToOp : String -> FixedWrite -> Op
fixedWriteToOp cursorName write =
    case write of
        FU8 expr ->
            WriteU8 cursorName expr

        FU16 endian expr ->
            WriteU16 cursorName endian expr

        FU32 endian expr ->
            WriteU32 cursorName endian expr

        FF32 endian expr ->
            WriteF32 cursorName endian expr

        FF64 endian expr ->
            WriteF64 cursorName endian expr


{-| Returns the total width of `writes`.
-}
sumFixedWidths : List FixedWrite -> Int
sumFixedWidths writes =
    List.foldl (\w acc -> acc + fixedWriteWidth w) 0 writes


{-| Returns the total number of bytes `nodes` write, as a `WidthExpr`.

The widths are added in order. The constant widths before the first width
known only at run time are summed into one constant; every later width is
added on its own.

-}
computeWidth : List EncoderNode -> WidthExpr
computeWidth nodes =
    List.foldl addNodeWidth (WConst 0) nodes


{-| Returns `acc` plus `term`: the sum of the two when both are constants,
`term` alone when `acc` is the starting zero, and their `WAdd` otherwise.
-}
addWidth : WidthExpr -> WidthExpr -> WidthExpr
addWidth acc term =
    case ( acc, term ) of
        ( WConst 0, _ ) ->
            term

        ( WConst a, WConst b ) ->
            WConst (a + b)

        _ ->
            WAdd acc term


{-| Adds the width of `node` to `acc`: a constant for a numeric write, the run-time
size of a bytes value, a string's UTF-8 length, the count times the item width
for an `ELoop`, or the size the run-time encoder measures for an `EOpaque`.
-}
addNodeWidth : EncoderNode -> WidthExpr -> WidthExpr
addNodeWidth node acc =
    case node of
        EU8 _ ->
            addWidth acc (WConst 1)

        EU16 _ _ ->
            addWidth acc (WConst 2)

        EU32 _ _ ->
            addWidth acc (WConst 4)

        EF32 _ _ ->
            addWidth acc (WConst 4)

        EF64 _ _ ->
            addWidth acc (WConst 8)

        EBytes bytesExpr ->
            addWidth acc (WBytesWidth bytesExpr)

        EUtf8 stringExpr ->
            addWidth acc (WStringUtf8Width stringExpr)

        ELoop r ->
            case r.countExpr of
                Just countExpr ->
                    addWidth acc (WListLengthMul countExpr (sumFixedWidths r.itemWrites))

                Nothing ->
                    addWidth acc (WListWalkMul r.iterExpr (sumFixedWidths r.itemWrites))

        EOpaque expr ->
            addWidth acc (WOpaqueWidth expr)



-- ============================================================================
-- Decoder Reification
-- ============================================================================


{-| Reifies a decoder expression into a `DecoderNode`, or returns `Nothing`
when any part of it is not recognised; there is no partial result.

Recognised forms are a call of a `Bytes.Decode` function, directly, curried, or
through a local variable bound to a partial call; a bare `Bytes.Decode` value
such as `unsignedInt8`; a `let` of a `MonoDef`, whose binding is added to
`scope`; and a local variable bound in `scope`. The recognised functions are the
fixed-width reads, `bytes`, `string`, `succeed`, `fail`, `map` to `map5`,
`andThen`, and `loop` in two shapes only: a count loop, which reads a given
number of items, and a sentinel loop, which reads integers until one equals an
integer literal.

Some are also recognised once inlined: a primitive as the `Decoder` constructor
around a kernel read, and `succeed`, `map` and `andThen` as the constructor
around the closure of their body.

`scope` has the bindings around the place where the fused decoder will be emitted, all of them compiled. `compiled` are names
bound inside `expr` that are compiled there as well. The expressions in the result read no other names bound inside `expr`.

-}
reifyDecoder : Globals -> Set Name -> Scope -> Mono.MonoExpr -> Maybe DecoderNode
reifyDecoder globals compiled scope expr =
    reifyDecoderIn globals (Scope.enterFusion compiled scope) expr


{-| Reifies a decoder expression at a place inside the one given to `reifyDecoder`, with the bindings around it in `scope`.
-}
reifyDecoderIn : Globals -> Scope -> Mono.MonoExpr -> Maybe DecoderNode
reifyDecoderIn globals scope expr =
    case reifyDecoderCall globals scope expr of
        Just node ->
            Just node

        Nothing ->
            reifyInlinedCombinator globals scope expr


{-| Reifies `expr` when it is a `Bytes.Decode` call or value, a `let`, or a
local variable, as `reifyDecoder` describes. The inlined bodies of `succeed`,
`map` and `andThen` are left to `reifyInlinedCombinator`.
-}
reifyDecoderCall : Globals -> Scope -> Mono.MonoExpr -> Maybe DecoderNode
reifyDecoderCall globals scope expr =
    case expr of
        Mono.MonoCall _ func args _ _ ->
            case func of
                Mono.MonoVarGlobal _ specId _ ->
                    case Reads.inSlice specId globals of
                        Just (Mono.Global (ModuleName.Canonical pkg moduleName) name) ->
                            if pkg == Pkg.bytes && moduleName == "Bytes.Decode" then
                                reifyBytesDecodeCall globals scope name args

                            else
                                Nothing

                        _ ->
                            Nothing

                Mono.MonoCall _ innerFunc innerArgs _ _ ->
                    case innerFunc of
                        Mono.MonoVarGlobal _ innerSpecId _ ->
                            case Reads.inSlice innerSpecId globals of
                                Just (Mono.Global (ModuleName.Canonical pkg2 moduleName2) name2) ->
                                    if pkg2 == Pkg.bytes && moduleName2 == "Bytes.Decode" then
                                        reifyBytesDecodeCall globals scope name2 (innerArgs ++ args)

                                    else
                                        Nothing

                                _ ->
                                    Nothing

                        _ ->
                            Nothing

                Mono.MonoVarLocal funcName _ ->
                    case Scope.letBound funcName scope of
                        Just (Mono.MonoCall _ innerFunc innerArgs _ _) ->
                            case innerFunc of
                                Mono.MonoVarGlobal _ innerSpecId _ ->
                                    case Reads.inSlice innerSpecId globals of
                                        Just (Mono.Global (ModuleName.Canonical pkg2 moduleName2) name2) ->
                                            if pkg2 == Pkg.bytes && moduleName2 == "Bytes.Decode" then
                                                reifyBytesDecodeCall globals scope name2 (innerArgs ++ args)

                                            else
                                                Nothing

                                        _ ->
                                            Nothing

                                _ ->
                                    Nothing

                        _ ->
                            Nothing

                _ ->
                    Nothing

        Mono.MonoVarGlobal _ specId _ ->
            case Reads.inSlice specId globals of
                Just (Mono.Global (ModuleName.Canonical pkg moduleName) name) ->
                    if pkg == Pkg.bytes && moduleName == "Bytes.Decode" then
                        reifyBytesDecodeCall globals scope name []

                    else
                        Nothing

                _ ->
                    Nothing

        Mono.MonoLet def body _ ->
            case def of
                Mono.MonoDef name defExpr ->
                    reifyDecoderIn globals (Scope.bindLet name defExpr scope) body

                _ ->
                    Nothing

        Mono.MonoVarLocal name _ ->
            case Scope.letBound name scope of
                Just cachedExpr ->
                    reifyDecoderIn globals scope cachedExpr

                Nothing ->
                    Nothing

        _ ->
            Nothing


{-| Reifies the `Bytes.Decode` function `name` applied to `args`, or returns
`Nothing` for any other name or argument count, or when an endianness or nested
part is not recognised.

Recognised are the fixed-width reads, `bytes` and `string` with a length
expression, `succeed`, `fail`, `map` to `map5`, `andThen` (see `reifyAndThen`),
`loop` (see `reifyLoop`) and the `Decoder` constructor around a kernel read (see
`reifyKernelRead`). The decoders among the arguments are reified with
`reifyDecoder`.

-}
reifyBytesDecodeCall : Globals -> Scope -> String -> List Mono.MonoExpr -> Maybe DecoderNode
reifyBytesDecodeCall globals scope name args =
    case ( name, args ) of
        ( "unsignedInt8", [] ) ->
            Just DU8

        ( "signedInt8", [] ) ->
            Just DS8

        ( "unsignedInt16", [ endiannessExpr ] ) ->
            reifyEndianness globals endiannessExpr
                |> Maybe.map DU16

        ( "signedInt16", [ endiannessExpr ] ) ->
            reifyEndianness globals endiannessExpr
                |> Maybe.map DS16

        ( "unsignedInt32", [ endiannessExpr ] ) ->
            reifyEndianness globals endiannessExpr
                |> Maybe.map DU32

        ( "signedInt32", [ endiannessExpr ] ) ->
            reifyEndianness globals endiannessExpr
                |> Maybe.map DS32

        ( "float32", [ endiannessExpr ] ) ->
            reifyEndianness globals endiannessExpr
                |> Maybe.map DF32

        ( "float64", [ endiannessExpr ] ) ->
            reifyEndianness globals endiannessExpr
                |> Maybe.map DF64

        ( "bytes", [ lenExpr ] ) ->
            Maybe.map DBytes (lengthOf scope lenExpr)

        ( "string", [ lenExpr ] ) ->
            Maybe.map DString (lengthOf scope lenExpr)

        ( "succeed", [ valueExpr ] ) ->
            Maybe.map DSucceed (Scope.close scope valueExpr)

        ( "fail", [] ) ->
            Just DFail

        ( "map", [ fnExpr, decoderExpr ] ) ->
            Maybe.map2 DMap
                (Scope.close scope fnExpr)
                (reifyDecoderIn globals scope decoderExpr)

        ( "map2", [ fnExpr, d1Expr, d2Expr ] ) ->
            Maybe.map3 DMap2
                (Scope.close scope fnExpr)
                (reifyDecoderIn globals scope d1Expr)
                (reifyDecoderIn globals scope d2Expr)

        ( "map3", [ fnExpr, d1Expr, d2Expr, d3Expr ] ) ->
            map4 DMap3
                (Scope.close scope fnExpr)
                (reifyDecoderIn globals scope d1Expr)
                (reifyDecoderIn globals scope d2Expr)
                (reifyDecoderIn globals scope d3Expr)

        ( "map4", [ fnExpr, d1Expr, d2Expr, d3Expr, d4Expr ] ) ->
            map5 DMap4
                (Scope.close scope fnExpr)
                (reifyDecoderIn globals scope d1Expr)
                (reifyDecoderIn globals scope d2Expr)
                (reifyDecoderIn globals scope d3Expr)
                (reifyDecoderIn globals scope d4Expr)

        ( "map5", [ fnExpr, d1Expr, d2Expr, d3Expr, d4Expr, d5Expr ] ) ->
            Scope.close scope fnExpr
                |> Maybe.andThen
                    (\fn ->
                        map5 (DMap5 fn)
                            (reifyDecoderIn globals scope d1Expr)
                            (reifyDecoderIn globals scope d2Expr)
                            (reifyDecoderIn globals scope d3Expr)
                            (reifyDecoderIn globals scope d4Expr)
                            (reifyDecoderIn globals scope d5Expr)
                    )

        ( "andThen", [ lambdaExpr, firstDecoderExpr ] ) ->
            reifyAndThen globals scope lambdaExpr firstDecoderExpr

        ( "loop", [ initialStateExpr, stepFnExpr ] ) ->
            reifyLoop globals scope initialStateExpr stepFnExpr

        ( "Decoder", [ runExpr ] ) ->
            reifyKernelRead globals scope runExpr

        _ ->
            Nothing


{-| Reifies the function inside an inlined primitive decoder, `Decoder run`,
when `run` is the elm/bytes kernel read the primitive wraps:

    unsignedInt8 =
        Decoder Elm.Kernel.Bytes.read_u8

    unsignedInt16 e =
        Decoder (Elm.Kernel.Bytes.read_u16 (e == LE))

    bytes n =
        Decoder (Elm.Kernel.Bytes.read_bytes n)

    string n =
        Decoder (Elm.Kernel.Bytes.read_string n)

    fail =
        Decoder Elm.Kernel.Bytes.decodeFailure

and likewise for the other widths. Returns `Nothing` for any other `run`, or
when the byte order is not a known constant (`byteOrderOfIsLE`).

-}
reifyKernelRead : Globals -> Scope -> Mono.MonoExpr -> Maybe DecoderNode
reifyKernelRead globals scope runExpr =
    let
        ( kernel, args ) =
            case resolveLocal scope runExpr of
                Mono.MonoVarKernel _ _ "Bytes" kernelName _ ->
                    ( Just kernelName, [] )

                resolved ->
                    case flatCall resolved of
                        Just ( Mono.MonoVarKernel _ _ "Bytes" kernelName _, callArgs ) ->
                            ( Just kernelName, callArgs )

                        _ ->
                            ( Nothing, [] )

        ordered toNode isLE =
            byteOrderOfIsLE globals scope isLE |> Maybe.map toNode

        -- A length that is an `andThen` parameter can arrive as a `let` alias of it, so an alias of a local is
        -- followed to see the parameter. Any other length stays as written, so that a value a `let` already
        -- computed is not computed again.
        length lenExpr =
            case resolveLocal scope lenExpr of
                (Mono.MonoVarLocal _ _) as variable ->
                    lengthOf scope variable

                _ ->
                    lengthOf scope lenExpr
    in
    case ( kernel, args ) of
        ( Just "read_u8", [] ) ->
            Just DU8

        ( Just "read_i8", [] ) ->
            Just DS8

        ( Just "read_u16", [ isLE ] ) ->
            ordered DU16 isLE

        ( Just "read_i16", [ isLE ] ) ->
            ordered DS16 isLE

        ( Just "read_u32", [ isLE ] ) ->
            ordered DU32 isLE

        ( Just "read_i32", [ isLE ] ) ->
            ordered DS32 isLE

        ( Just "read_f32", [ isLE ] ) ->
            ordered DF32 isLE

        ( Just "read_f64", [ isLE ] ) ->
            ordered DF64 isLE

        ( Just "read_bytes", [ lenExpr ] ) ->
            Maybe.map DBytes (length lenExpr)

        ( Just "read_string", [ lenExpr ] ) ->
            Maybe.map DString (length lenExpr)

        ( Just "decodeFailure", [] ) ->
            Just DFail

        _ ->
            Nothing


{-| Returns a length given by `lenExpr`, or `Nothing` when it is an expression that needs a value only the fused decoder has.
-}
lengthOf : Scope -> Mono.MonoExpr -> Maybe Length
lengthOf scope lenExpr =
    case parameterOf scope lenExpr of
        Just number ->
            Just (LengthFromParameter number)

        Nothing ->
            Maybe.map LengthExpression (Scope.close scope lenExpr)


{-| Returns the number of the parameter of an enclosing `andThen` callback when `expr` is that variable.
-}
parameterOf : Scope -> Mono.MonoExpr -> Maybe Int
parameterOf scope expr =
    case expr of
        Mono.MonoVarLocal name _ ->
            Scope.parameter name scope

        _ ->
            Nothing


{-| Returns the byte order a kernel read's `isLE` argument selects: the
inlined `endianness == LE` of the elm/bytes primitives (in either operand
order, through `Basics.eq` or the `Utils.equal` kernel), or a `Bool` literal.
Any other expression gives `Nothing`.
-}
byteOrderOfIsLE : Globals -> Scope -> Mono.MonoExpr -> Maybe Endianness
byteOrderOfIsLE globals env isLE =
    let
        order e =
            reifyEndianness globals (resolveLocal env e)

        fromComparison a b =
            case ( order a, order b ) of
                ( Just x, Just y ) ->
                    if x == y then
                        Just LE

                    else
                        Just BE

                _ ->
                    Nothing
    in
    case resolveLocal env isLE of
        Mono.MonoLiteral (Mono.LBool True) _ ->
            Just LE

        Mono.MonoLiteral (Mono.LBool False) _ ->
            Just BE

        resolved ->
            case flatCall resolved of
                Just ( fn, [ a, b ] ) ->
                    if isCoreFunction globals [ ( "Utils", "equal" ) ] ( "Basics", "eq" ) fn then
                        fromComparison a b

                    else
                        Nothing

                _ ->
                    Nothing


{-| Returns the function of the inlined `map` `expr`: `fnExpr`, its resolved
form, retyped from the inlined body's own application `fn a` when it is a
kernel reference, and otherwise `asWritten`, the expression as the body has it.

The fused decoder applies the function on its own, and a call of a kernel is
generated from the type on the reference, which can be more general than the
types it is used at. The application in the inlined body has the specialized
types, so they are copied onto the reference. When no such application is found,
as when `expr` is a call of `map`, the result is `asWritten`.

-}
typedMapFunction : Globals -> Scope -> Mono.MonoExpr -> Mono.MonoExpr -> Mono.MonoExpr -> Mono.MonoExpr
typedMapFunction globals env expr fnExpr asWritten =
    case fnExpr of
        Mono.MonoVarKernel region prefix home name _ ->
            let
                ( env0, inner ) =
                    peelBindings env (resolveLocal env expr)

                applicationTypes =
                    case flatCall inner of
                        Just ( fn, [ arg ] ) ->
                            if isBytesDecodeGlobal globals "Decoder" fn then
                                viewInlinedRun env0 arg
                                    |> Maybe.andThen
                                        (\run ->
                                            case run.result of
                                                Mono.MonoTupleCreate _ (Mono.T2 _ applied) _ ->
                                                    case flatCall (resolveLocal run.env applied) of
                                                        Just ( _, [ a ] ) ->
                                                            Just ( Mono.typeOf a, Mono.typeOf applied )

                                                        _ ->
                                                            Nothing

                                                _ ->
                                                    Nothing
                                        )

                            else
                                Nothing

                        _ ->
                            Nothing
            in
            case applicationTypes of
                Just ( argType, resultType ) ->
                    Mono.MonoVarKernel region prefix home name (Mono.mFunction Mono.topSynth [ argType ] resultType)

                Nothing ->
                    asWritten

        _ ->
            asWritten


{-| Reifies `expr` when it is the inlined body of `andThen`, `map` or
`succeed`: the `Decoder` constructor around the combinator's closure, with the
destructurings of its decoder arguments around it (see `viewAndThen`,
`viewMap` and `viewSucceed`). A call of one of the three under destructurings is
recognised too. Returns `Nothing` when `expr` is neither, or is one that cannot be
reified.
-}
reifyInlinedCombinator : Globals -> Scope -> Mono.MonoExpr -> Maybe DecoderNode
reifyInlinedCombinator globals scope expr =
    case viewAndThen globals scope expr of
        Just ( scope1, callbackExpr, decoderExpr ) ->
            reifyAndThen globals scope1 (resolveLocal scope1 callbackExpr) decoderExpr

        Nothing ->
            case viewMap globals scope expr of
                Just ( scope1, fnExpr, decoderExpr ) ->
                    Maybe.map2 DMap
                        (Scope.close scope1 (typedMapFunction globals scope expr (resolveLocal scope1 fnExpr) fnExpr))
                        (reifyDecoderIn globals scope1 decoderExpr)

                Nothing ->
                    viewSucceed globals scope expr
                        |> Maybe.andThen (\( scope1, valueExpr ) -> Scope.close scope1 valueExpr)
                        |> Maybe.map DSucceed



-- ============================================================================
-- andThen Pattern Recognition
-- ============================================================================


{-| Reifies `andThen lambdaExpr firstDecoderExpr`, or returns `Nothing` when the
first decoder is not recognised or the callback is not a one-parameter lambda
whose body `reifyAndThenBody` recognises.
-}
reifyAndThen : Globals -> Scope -> Mono.MonoExpr -> Mono.MonoExpr -> Maybe DecoderNode
reifyAndThen globals scope lambdaExpr firstDecoderExpr =
    case reifyDecoderIn globals scope firstDecoderExpr of
        Nothing ->
            Nothing

        Just firstDecoder ->
            case viewUnaryClosure lambdaExpr of
                Just ( paramName, _, bodyExpr ) ->
                    reifyAndThenBody globals scope firstDecoder paramName bodyExpr

                Nothing ->
                    Nothing


{-| Reifies an `andThen` whose first decoder reifies to `firstDecoder` and whose
callback is a lambda of the one parameter `paramName` with body `bodyExpr`.

When the body is a direct call of `string` or `bytes` on the parameter itself, the result
is a `DLengthPrefixedString` or `DLengthPrefixedBytes`, provided the first
decoder is a single integer read; if it is not, the result is `Nothing`, and the
general form is not tried. Otherwise the body is reified as a decoder and the
result is a `DAndThen`. The parameter's value is known to the fused decoder alone, which takes it for a length or a loop count
only, so a body that needs it in an expression does not reify (`Scope.close`).

-}
reifyAndThenBody :
    Globals
    -> Scope
    -> DecoderNode
    -> Name
    -> Mono.MonoExpr
    -> Maybe DecoderNode
reifyAndThenBody globals scope firstDecoder paramName bodyExpr =
    case matchLengthPrefixedPattern globals paramName bodyExpr of
        Just patternConstructor ->
            case decoderToLengthDecoder firstDecoder of
                Just lenDecoder ->
                    Just (patternConstructor lenDecoder)

                Nothing ->
                    Nothing

        Nothing ->
            let
                bodyScope : Scope
                bodyScope =
                    Scope.bindParameter paramName scope
            in
            Maybe.map2 (DAndThen firstDecoder)
                (Scope.parameter paramName bodyScope)
                (reifyDecoderIn globals bodyScope bodyExpr)


{-| Returns `DLengthPrefixedString` or `DLengthPrefixedBytes` when `bodyExpr` is
a direct call of the `Bytes.Decode` global `string` or `bytes` whose one
argument is the local variable `paramName`.
-}
matchLengthPrefixedPattern :
    Globals
    -> String
    -> Mono.MonoExpr
    -> Maybe (LengthDecoder -> DecoderNode)
matchLengthPrefixedPattern globals paramName bodyExpr =
    case bodyExpr of
        Mono.MonoCall _ func [ argExpr ] _ _ ->
            case func of
                Mono.MonoVarGlobal _ specId _ ->
                    case Reads.inSlice specId globals of
                        Just (Mono.Global (ModuleName.Canonical pkg moduleName) name) ->
                            if pkg == Pkg.bytes && moduleName == "Bytes.Decode" then
                                if isParamRef paramName argExpr then
                                    case name of
                                        "string" ->
                                            Just DLengthPrefixedString

                                        "bytes" ->
                                            Just DLengthPrefixedBytes

                                        _ ->
                                            Nothing

                                else
                                    Nothing

                            else
                                Nothing

                        _ ->
                            Nothing

                _ ->
                    Nothing

        _ ->
            Nothing


{-| Returns whether `expr` is the local variable `paramName`.
-}
isParamRef : String -> Mono.MonoExpr -> Bool
isParamRef paramName expr =
    case expr of
        Mono.MonoVarLocal name _ ->
            name == paramName

        _ ->
            False


{-| Returns the `LengthDecoder` for `node` when it is a single integer read, and
`Nothing` for anything else, a float read included.
-}
decoderToLengthDecoder : DecoderNode -> Maybe LengthDecoder
decoderToLengthDecoder node =
    case node of
        DU8 ->
            Just LenU8

        DS8 ->
            Just LenI8

        DU16 endian ->
            Just (LenU16 endian)

        DS16 endian ->
            Just (LenI16 endian)

        DU32 endian ->
            Just (LenU32 endian)

        DS32 endian ->
            Just (LenI32 endian)

        _ ->
            Nothing



-- ============================================================================
-- loop Pattern Recognition
-- ============================================================================


{-| Reifies a `Bytes.Decode.loop` call, given its two arguments in `elm/bytes`
order:

    loop : state -> (state -> Decoder (Step state a)) -> Decoder a

Only two loop shapes are recognised, and only when the whole idiom matches,
because the reified loop is not the step function run repeatedly but a fixed
list-building loop that is correct only for these idioms; anything else gives
`Nothing`. The `count` of a count loop is an `Int` literal or a local variable.
In both, the accumulator starts as `[]`, each item is prepended
with `::`, the item decoder is one fixed-width primitive read, and the `Done`
result is either the accumulator itself (the items in reverse read order) or
`List.reverse` of it (in read order); any other `Done` result, condition or
state update is not fused.

  - Count loop:

        loop ( count, [] )
            (\( n, acc ) ->
                if n <= 0 then
                    succeed (Done acc)
                    -- or (List.reverse acc)

                else
                    map (\x -> Loop ( n - 1, x :: acc )) item
            )

  - Sentinel loop (`item` an integer read, `s` an integer literal, `b == s`
    or `s == b`):

        loop []
            (\acc ->
                andThen
                    (\b ->
                        if b == s then
                            succeed (Done acc)
                            -- or (List.reverse acc)

                        else
                            succeed (Loop (b :: acc))
                    )
                    item
            )

`succeed`, `map` and `andThen` are recognised both as calls and in the form the
inliner leaves them in when it inlines them: the `Decoder` constructor applied
to the closure of their `elm/bytes` body. `<=`, `==`, `-`, `::` and
`List.reverse` are recognised as the elm/core globals or as kernels.

-}
reifyLoop : Globals -> Scope -> Mono.MonoExpr -> Mono.MonoExpr -> Maybe DecoderNode
reifyLoop globals scope initialStateExpr stepFnExpr =
    case resolveLocal scope initialStateExpr of
        Mono.MonoTupleCreate _ (Mono.T2 countExpr accInit) _ ->
            if isEmptyList (resolveLocal scope accInit) then
                Maybe.map2 (\count ( order, item ) -> DCountLoop count order item)
                    (countSourceOf scope countExpr)
                    (matchCountStep globals scope stepFnExpr)

            else
                Nothing

        initial ->
            if isEmptyList initial then
                matchSentinelStep globals scope stepFnExpr
                    |> Maybe.map (\( sentinel, order, item ) -> DSentinelLoop sentinel order item)

            else
                Nothing


{-| Strips destructurings and `MonoDef` `let`s from the top of `expr`, recording
what they bind in `env`, and returns the expression under them.
-}
peelBindings : Scope -> Mono.MonoExpr -> ( Scope, Mono.MonoExpr )
peelBindings env expr =
    case expr of
        Mono.MonoLet (Mono.MonoDef name bound) body _ ->
            peelBindings (Scope.bindLet name bound env) body

        Mono.MonoDestruct destructor body _ ->
            peelBindings (Scope.bindDestructor destructor env) body

        _ ->
            ( env, expr )


{-| Follows a local variable to the expression a `let` bound it to, as many
times as needed (up to 32), and returns the first expression reached that is
not a `let`-bound local.
-}
resolveLocal : Scope -> Mono.MonoExpr -> Mono.MonoExpr
resolveLocal env expr =
    resolveLocalHelp 32 env expr


{-| Follows `let`-bound local variables as `resolveLocal` does, at most `fuel`
times; when the fuel runs out the expression reached so far is returned.
-}
resolveLocalHelp : Int -> Scope -> Mono.MonoExpr -> Mono.MonoExpr
resolveLocalHelp fuel env expr =
    if fuel <= 0 then
        expr

    else
        case expr of
            Mono.MonoVarLocal name _ ->
                case Scope.letBound name env of
                    Just bound ->
                        resolveLocalHelp (fuel - 1) env bound

                    Nothing ->
                        expr

            _ ->
                expr


{-| Returns whether `expr` is the empty list literal.
-}
isEmptyList : Mono.MonoExpr -> Bool
isEmptyList expr =
    case expr of
        Mono.MonoList _ [] _ ->
            True

        _ ->
            False


{-| Returns the count of a count loop when `countExpr` is an `Int` literal or a local variable (see `CountSource`), and
`Nothing` for any other expression.
-}
countSourceOf : Scope -> Mono.MonoExpr -> Maybe CountSource
countSourceOf env countExpr =
    case countExpr of
        Mono.MonoLiteral (Mono.LInt n) _ ->
            Just (CountConst n)

        Mono.MonoVarLocal name _ ->
            let
                resolved : Mono.MonoExpr
                resolved =
                    resolveLocal env countExpr
            in
            case ( resolved, parameterOf env resolved ) of
                ( Mono.MonoLiteral (Mono.LInt n) _, _ ) ->
                    Just (CountConst n)

                ( _, Just number ) ->
                    Just (CountFromParameter number)

                _ ->
                    Maybe.map CountExpression (Scope.close env (Mono.MonoVarLocal name Mono.MInt))

        _ ->
            Nothing


{-| Matches the step function of a count loop (see `reifyLoop`), returning the
order of the list it builds and its item read.

The function takes the state apart into the count and the list. More than one name can stand for a part, as in
`\\(( n, xs ) as st) -> let ( k, _ ) = st in ...`, and any of them is accepted wherever the part is expected.

-}
matchCountStep : Globals -> Scope -> Mono.MonoExpr -> Maybe ( IR.ListOrder, IR.FixedRead )
matchCountStep globals env0 stepFnExpr =
    case viewUnaryClosure (resolveLocal env0 stepFnExpr) of
        Just ( stateName, _, body ) ->
            let
                stateScope : Scope
                stateScope =
                    Scope.bindOther stateName env0

                state : Scope.Local
                state =
                    Scope.local stateName stateScope

                ( env, inner ) =
                    peelBindings stateScope body
            in
            case inner of
                Mono.MonoIf [ ( cond, thenExpr ) ] elseExpr _ ->
                    if isCountExhausted globals env (PartOf state 0) cond then
                        Maybe.map2 Tuple.pair
                            (matchDoneSucceed globals env (PartOf state 1) thenExpr)
                            (matchCountContinue globals env (PartOf state 0) (PartOf state 1) elseExpr)

                    else
                        Nothing

                _ ->
                    Nothing

        Nothing ->
            Nothing


{-| Returns whether `cond` is `n <= 0`.
-}
isCountExhausted : Globals -> Scope -> Value -> Mono.MonoExpr -> Bool
isCountExhausted globals env n cond =
    case flatCall (resolveLocal env cond) of
        Just ( fn, [ lhs, rhs ] ) ->
            isCoreFunction globals [ ( "Utils", "le" ), ( "Basics", "le" ) ] ( "Basics", "le" ) fn
                && isValue env n lhs
                && isIntLiteral env 0 rhs

        _ ->
            False


{-| Matches the `else` branch of a count loop,
`map (\x -> Loop ( n - 1, x :: acc )) item`, returning the item read.
-}
matchCountContinue : Globals -> Scope -> Value -> Value -> Mono.MonoExpr -> Maybe IR.FixedRead
matchCountContinue globals env0 n acc expr =
    viewMap globals env0 expr
        |> Maybe.andThen
            (\( env, fnExpr, itemExpr ) ->
                case viewUnaryClosure (resolveLocal env fnExpr) of
                    Just ( x, _, fnBody ) ->
                        let
                            itemScope : Scope
                            itemScope =
                                Scope.bindOther x env

                            ( fnEnv, loopExpr ) =
                                peelBindings itemScope fnBody
                        in
                        case viewCtorArg globals fnEnv "Loop" loopExpr |> Maybe.map (resolveLocal fnEnv) of
                            Just (Mono.MonoTupleCreate _ (Mono.T2 nextCount nextAcc) _) ->
                                if isDecrement globals fnEnv n nextCount && isConsOnto globals fnEnv (Variable (Scope.local x itemScope)) acc nextAcc then
                                    fixedWidthItem globals env itemExpr

                                else
                                    Nothing

                            _ ->
                                Nothing

                    Nothing ->
                        Nothing
            )


{-| Returns whether `expr` is `n - 1`.
-}
isDecrement : Globals -> Scope -> Value -> Mono.MonoExpr -> Bool
isDecrement globals env n expr =
    case flatCall (resolveLocal env expr) of
        Just ( fn, [ lhs, rhs ] ) ->
            isCoreFunction globals [ ( "Basics", "sub" ) ] ( "Basics", "sub" ) fn
                && isValue env n lhs
                && isIntLiteral env 1 rhs

        _ ->
            False


{-| Returns whether `expr` is `x :: acc`.
-}
isConsOnto : Globals -> Scope -> Value -> Value -> Mono.MonoExpr -> Bool
isConsOnto globals env x acc expr =
    case flatCall (resolveLocal env expr) of
        Just ( fn, [ hd, tl ] ) ->
            isCoreListFunction globals "cons" fn
                && isValue env x hd
                && isValue env acc tl

        _ ->
            False


{-| Matches `succeed (Done result)` where `result` is `acc` or
`List.reverse acc`, returning the order of the list it returns.
-}
matchDoneSucceed : Globals -> Scope -> Value -> Mono.MonoExpr -> Maybe IR.ListOrder
matchDoneSucceed globals env0 acc expr =
    viewSucceed globals env0 expr
        |> Maybe.andThen
            (\( env, value ) ->
                viewCtorArg globals env "Done" value
                    |> Maybe.andThen
                        (\result ->
                            if isValue env acc result then
                                Just IR.ReverseReadOrder

                            else
                                case flatCall (resolveLocal env result) of
                                    Just ( fn, [ arg ] ) ->
                                        if isCoreListFunction globals "reverse" fn && isValue env acc arg then
                                            Just IR.InReadOrder

                                        else
                                            Nothing

                                    _ ->
                                        Nothing
                        )
            )


{-| Matches the step function of a sentinel loop (see `reifyLoop`), returning
the sentinel, the order of the list it builds and its item read.
-}
matchSentinelStep : Globals -> Scope -> Mono.MonoExpr -> Maybe ( Int, IR.ListOrder, IR.FixedRead )
matchSentinelStep globals env0 stepFnExpr =
    case viewUnaryClosure (resolveLocal env0 stepFnExpr) of
        Just ( acc, _, body ) ->
            let
                accScope : Scope
                accScope =
                    Scope.bindOther acc env0
            in
            viewAndThen globals accScope body
                |> Maybe.andThen (matchSentinelCallback globals (Variable (Scope.local acc accScope)))

        Nothing ->
            Nothing


{-| Matches the callback and item read of a sentinel loop's `andThen`.
-}
matchSentinelCallback : Globals -> Value -> ( Scope, Mono.MonoExpr, Mono.MonoExpr ) -> Maybe ( Int, IR.ListOrder, IR.FixedRead )
matchSentinelCallback globals acc ( env, callbackExpr, itemExpr ) =
    case viewUnaryClosure (resolveLocal env callbackExpr) of
        Just ( bName, _, cbBody ) ->
            let
                itemScope : Scope
                itemScope =
                    Scope.bindOther bName env

                b : Value
                b =
                    Variable (Scope.local bName itemScope)

                ( cbEnv, inner ) =
                    peelBindings itemScope cbBody
            in
            case inner of
                Mono.MonoIf [ ( cond, thenExpr ) ] elseExpr _ ->
                    Maybe.map3 (\sentinel order item -> ( sentinel, order, item ))
                        (sentinelOf globals cbEnv b cond)
                        (matchDoneSucceed globals cbEnv acc thenExpr)
                        (if matchSentinelContinue globals cbEnv b acc elseExpr then
                            integerItem globals env itemExpr

                         else
                            Nothing
                        )

                _ ->
                    Nothing

        Nothing ->
            Nothing


{-| Returns the sentinel `s` when `cond` is `b == s` or `s == b` with `s` an
`Int` literal.
-}
sentinelOf : Globals -> Scope -> Value -> Mono.MonoExpr -> Maybe Int
sentinelOf globals env b cond =
    case flatCall (resolveLocal env cond) of
        Just ( fn, [ lhs, rhs ] ) ->
            if isCoreFunction globals [ ( "Utils", "equal" ), ( "Utils", "eq" ), ( "Basics", "eq" ) ] ( "Basics", "eq" ) fn then
                if isValue env b lhs then
                    intLiteral env rhs

                else if isValue env b rhs then
                    intLiteral env lhs

                else
                    Nothing

            else
                Nothing

        _ ->
            Nothing


{-| Returns whether `expr` is `succeed (Loop (b :: acc))`.
-}
matchSentinelContinue : Globals -> Scope -> Value -> Value -> Mono.MonoExpr -> Bool
matchSentinelContinue globals env0 b acc expr =
    case viewSucceed globals env0 expr of
        Just ( env, value ) ->
            case viewCtorArg globals env "Loop" value of
                Just next ->
                    isConsOnto globals env b acc next

                Nothing ->
                    False

        Nothing ->
            False


{-| Returns the item read of a loop when `itemExpr` reifies to one fixed-width
read, and `Nothing` otherwise.
-}
fixedWidthItem : Globals -> Scope -> Mono.MonoExpr -> Maybe IR.FixedRead
fixedWidthItem globals env itemExpr =
    reifyDecoderIn globals env (resolveLocal env itemExpr)
        |> Maybe.andThen asFixedRead


{-| Returns the item read of a sentinel loop when `itemExpr` reifies to one
fixed-width integer read, and `Nothing` otherwise.
-}
integerItem : Globals -> Scope -> Mono.MonoExpr -> Maybe IR.FixedRead
integerItem globals env itemExpr =
    fixedWidthItem globals env itemExpr
        |> Maybe.andThen
            (\read ->
                case read of
                    IR.RF32 _ ->
                        Nothing

                    IR.RF64 _ ->
                        Nothing

                    _ ->
                        Just read
            )


{-| Returns `node` as a fixed-width read when it is a single fixed-width
primitive read, and `Nothing` otherwise.
-}
asFixedRead : DecoderNode -> Maybe IR.FixedRead
asFixedRead node =
    case node of
        DU8 ->
            Just IR.RU8

        DS8 ->
            Just IR.RI8

        DU16 endian ->
            Just (IR.RU16 endian)

        DS16 endian ->
            Just (IR.RI16 endian)

        DU32 endian ->
            Just (IR.RU32 endian)

        DS32 endian ->
            Just (IR.RI32 endian)

        DF32 endian ->
            Just (IR.RF32 endian)

        DF64 endian ->
            Just (IR.RF64 endian)

        _ ->
            Nothing



-- DECODER COMBINATOR VIEWS
--
-- `viewSucceed`, `viewMap` and `viewAndThen` each recognise one elm/bytes
-- combinator both as a call of the `Bytes.Decode` global and in its inlined
-- form, a `Decoder` constructor applied to the closure of the combinator's
-- body. They return the environment extended with the bindings they looked
-- through.


{-| Returns the value when `expr` is `succeed value`, as a call or inlined as
`Decoder (\_ offset -> ( offset, value ))`.
-}
viewSucceed : Globals -> Scope -> Mono.MonoExpr -> Maybe ( Scope, Mono.MonoExpr )
viewSucceed globals env0 expr =
    let
        ( env, inner ) =
            peelBindings env0 (resolveLocal env0 expr)
    in
    case flatCall inner of
        Just ( fn, [ arg ] ) ->
            if isBytesDecodeGlobal globals "succeed" fn then
                Just ( env, arg )

            else if isBytesDecodeGlobal globals "Decoder" fn then
                case resolveLocal env arg of
                    Mono.MonoClosure info body _ ->
                        case info.params of
                            [ _, ( offset, _ ) ] ->
                                let
                                    offsetScope : Scope
                                    offsetScope =
                                        List.foldl (\( n, _ ) -> Scope.bindOther n) env info.params

                                    ( bodyEnv, result ) =
                                        peelBindings offsetScope body
                                in
                                case result of
                                    Mono.MonoTupleCreate _ (Mono.T2 off value) _ ->
                                        if isValue bodyEnv (Variable (Scope.local offset offsetScope)) off then
                                            -- `value` is an expression from outside the closure when the closure binds nothing it
                                            -- reads. The parameters must not hide what they have the name of there.
                                            if Scope.mark bodyEnv == Scope.mark offsetScope && readsNone info.params value then
                                                Just ( env, value )

                                            else
                                                Just ( bodyEnv, value )

                                        else
                                            Nothing

                                    _ ->
                                        Nothing

                            _ ->
                                Nothing

                    _ ->
                        Nothing

            else
                Nothing

        _ ->
            Nothing


{-| Returns whether `expr` reads none of the parameters.
-}
readsNone : List ( Name, Mono.MonoType ) -> Mono.MonoExpr -> Bool
readsNone params expr =
    let
        reads : List Name
        reads =
            Closure.findFreeLocals Set.empty expr
    in
    not (List.any (\( name, _ ) -> List.member name reads) params)


{-| Returns the function and the decoder when `expr` is `map fn decoder`, as a
call or inlined as

    let
        (Decoder decodeA) =
            decoder
    in
    Decoder
        (\bites offset ->
            let
                ( aOffset, a ) =
                    decodeA bites offset
            in
            ( aOffset, fn a )
        )

-}
viewMap : Globals -> Scope -> Mono.MonoExpr -> Maybe ( Scope, Mono.MonoExpr, Mono.MonoExpr )
viewMap globals env0 expr =
    let
        ( env, inner ) =
            peelBindings env0 (resolveLocal env0 expr)
    in
    case flatCall inner of
        Just ( fn, [ fnExpr, decoderExpr ] ) ->
            if isBytesDecodeGlobal globals "map" fn then
                Just ( env, fnExpr, decoderExpr )

            else
                Nothing

        Just ( fn, [ arg ] ) ->
            if isBytesDecodeGlobal globals "Decoder" fn then
                viewInlinedRun env arg
                    |> Maybe.andThen
                        (\run ->
                            case run.result of
                                Mono.MonoTupleCreate _ (Mono.T2 off applied) _ ->
                                    if isValue run.env (PartOf run.read 0) off then
                                        case flatCall (resolveLocal run.env applied) of
                                            Just ( mapFn, [ a ] ) ->
                                                if isValue run.env (PartOf run.read 1) a then
                                                    Just ( run.env, appliedFunction run.env (resolveLocal run.env applied) mapFn a, run.decoder )

                                                else
                                                    Nothing

                                            _ ->
                                                Nothing

                                    else
                                        Nothing

                                _ ->
                                    Nothing
                        )

            else
                Nothing

        _ ->
            Nothing


{-| Returns the function that an inlined `map` applies, in the form in which the
fused decoder is to apply it. `call` is the application in the inlined body, of
`mapFn` to `arg`.

A global or a kernel stays itself. A local bound to a lambda literal gives that
literal, which the emitter can compile in place. When `call` has a
`fastEvaluator`, the result is a one-parameter lambda around `call`, so that the
call keeps it. Anything else is `mapFn` as it is.

-}
appliedFunction : Scope -> Mono.MonoExpr -> Mono.MonoExpr -> Mono.MonoExpr -> Mono.MonoExpr
appliedFunction env call mapFn arg =
    case mapFn of
        Mono.MonoVarGlobal _ _ _ ->
            mapFn

        Mono.MonoVarKernel _ _ _ _ _ ->
            mapFn

        _ ->
            case ( resolveLocal env mapFn, call, arg ) of
                ( (Mono.MonoClosure _ _ _) as literal, _, _ ) ->
                    literal

                ( _, Mono.MonoCall _ _ [ _ ] resultType callInfo, Mono.MonoVarLocal argName argType ) ->
                    if callInfo.fastEvaluator /= Nothing then
                        Mono.MonoClosure
                            { captureAbi = Nothing
                            , captures = []
                            , closureKind = Nothing
                            , lambdaId = Mono.AnonymousLambda ModuleName.basics (negate 1)
                            , lssMember = Nothing
                            , params = [ ( argName, argType ) ]
                            , srcLambda = Nothing
                            }
                            call
                            (Mono.mFunction Mono.topSynth [ argType ] resultType)

                    else
                        mapFn

                _ ->
                    mapFn


{-| Returns the callback and the decoder when `expr` is
`andThen callback decoder`, as a call or inlined as

    let
        (Decoder decodeA) =
            decoder
    in
    Decoder
        (\bites offset ->
            let
                ( aOffset, a ) =
                    decodeA bites offset

                (Decoder decodeB) =
                    callback a
            in
            decodeB bites aOffset
        )

-}
viewAndThen : Globals -> Scope -> Mono.MonoExpr -> Maybe ( Scope, Mono.MonoExpr, Mono.MonoExpr )
viewAndThen globals env0 expr =
    let
        ( env, inner ) =
            peelBindings env0 (resolveLocal env0 expr)
    in
    case flatCall inner of
        Just ( fn, [ callbackExpr, decoderExpr ] ) ->
            if isBytesDecodeGlobal globals "andThen" fn then
                Just ( env, callbackExpr, decoderExpr )

            else
                Nothing

        Just ( fn, [ arg ] ) ->
            if isBytesDecodeGlobal globals "Decoder" fn then
                viewInlinedRun env arg
                    |> Maybe.andThen
                        (\run ->
                            case flatCall run.result of
                                Just ( Mono.MonoVarLocal decodeB _, [ bites, off ] ) ->
                                    case ( unboxedRoot run.env decodeB, isValue run.env run.bites bites, isValue run.env (PartOf run.read 0) off ) of
                                        ( Just nextDecoder, True, True ) ->
                                            case flatCall (resolveLocal run.env (Mono.MonoVarLocal nextDecoder Mono.MUnit)) of
                                                Just ( callback, [ a ] ) ->
                                                    if isValue run.env (PartOf run.read 1) a then
                                                        Just ( run.env, callback, run.decoder )

                                                    else
                                                        Nothing

                                                _ ->
                                                    Nothing

                                        _ ->
                                            Nothing

                                _ ->
                                    Nothing
                        )

            else
                Nothing

        _ ->
            Nothing


{-| Matches the common head of an inlined `map` or `andThen`: a closure
`\bites offset -> let ( aOffset, a ) = decodeA bites offset in ...` whose
`decodeA` was taken out of a decoder variable with `let (Decoder decodeA) = ...`.
Returns that decoder variable, the variable `bites`, the variable that `( aOffset, a )` takes apart (`read`), the
expression under the bindings and the environment.
-}
viewInlinedRun :
    Scope
    -> Mono.MonoExpr
    ->
        Maybe
            { env : Scope
            , decoder : Mono.MonoExpr
            , bites : Value
            , read : Scope.Local
            , result : Mono.MonoExpr
            }
viewInlinedRun env arg =
    case resolveLocal env arg of
        Mono.MonoClosure info body _ ->
            case info.params of
                [ ( bitesName, _ ), ( offsetName, _ ) ] ->
                    let
                        runScope : Scope
                        runScope =
                            Scope.bindOther offsetName (Scope.bindOther bitesName env)

                        bites : Value
                        bites =
                            Variable (Scope.local bitesName runScope)

                        offset : Value
                        offset =
                            Variable (Scope.local offsetName runScope)

                        ( bodyEnv, result ) =
                            peelBindings runScope body

                        -- Only a tuple taken apart inside the closure can be the read, and not one taken apart
                        -- outside it, such as a loop's state.
                        firstRead : List Name -> Maybe ( Mono.MonoExpr, Name )
                        firstRead names =
                            case names of
                                name :: rest ->
                                    case Scope.pathOf name bodyEnv |> Maybe.andThen readOf of
                                        Just found ->
                                            Just found

                                        Nothing ->
                                            firstRead rest

                                [] ->
                                    Nothing

                        readOf : Mono.MonoPath -> Maybe ( Mono.MonoExpr, Name )
                        readOf path =
                            case path of
                                Mono.MonoIndex _ Mono.Tuple2Container _ (Mono.MonoRoot root _) ->
                                    case flatCall (resolveLocal bodyEnv (Mono.MonoVarLocal root Mono.MUnit)) of
                                        Just ( Mono.MonoVarLocal decodeA _, [ bitesArg, offsetArg ] ) ->
                                            if isValue bodyEnv bites bitesArg && isValue bodyEnv offset offsetArg then
                                                unboxedRoot bodyEnv decodeA
                                                    |> Maybe.map (\decoderName -> ( Mono.MonoVarLocal decoderName Mono.MUnit, root ))

                                            else
                                                Nothing

                                        _ ->
                                            Nothing

                                _ ->
                                    Nothing
                    in
                    firstRead (Scope.destructuredSince (Scope.mark runScope) bodyEnv)
                        |> Maybe.map
                            (\( decoder, root ) ->
                                { env = bodyEnv
                                , decoder = decoder
                                , bites = bites
                                , read = Scope.variable root bodyEnv
                                , result = result
                                }
                            )

                _ ->
                    Nothing

        _ ->
            Nothing


{-| Returns the name of the variable `var` when `name` was bound by
unwrapping a single-constructor value held in `var`, as in
`let (Decoder name) = var`.
-}
unboxedRoot : Scope -> Name -> Maybe Name
unboxedRoot env name =
    case Scope.pathOf name env of
        Just (Mono.MonoUnbox _ (Mono.MonoRoot root _)) ->
            Just root

        _ ->
            Nothing


{-| Returns the argument when `expr` is a call of the `Bytes.Decode`
constructor `ctorName` (`Done` or `Loop`) to one argument.
-}
viewCtorArg : Globals -> Scope -> String -> Mono.MonoExpr -> Maybe Mono.MonoExpr
viewCtorArg globals env ctorName expr =
    case flatCall (resolveLocal env expr) of
        Just ( fn, [ arg ] ) ->
            if isBytesDecodeGlobal globals ctorName fn then
                Just arg

            else
                Nothing

        _ ->
            Nothing



-- SMALL MATCHERS


{-| Returns a call's function and all its arguments, with a curried call
`(f a) b` flattened to `f a b`, or `Nothing` when `expr` is not a call.
-}
flatCall : Mono.MonoExpr -> Maybe ( Mono.MonoExpr, List Mono.MonoExpr )
flatCall expr =
    case expr of
        Mono.MonoCall _ fn args _ _ ->
            case flatCall fn of
                Just ( innerFn, innerArgs ) ->
                    Just ( innerFn, innerArgs ++ args )

                Nothing ->
                    Just ( fn, args )

        _ ->
            Nothing


{-| A value that a matcher looks for: a variable, or the first or second part (0 or 1) of the pair a variable holds, taken
out of it by a destructuring under any name.
-}
type Value
    = Variable Scope.Local
    | PartOf Scope.Local Int


{-| Returns whether `expr` is a local variable that holds the value, directly or through one `let`
that binds it to one.
-}
isValue : Scope -> Value -> Mono.MonoExpr -> Bool
isValue env value expr =
    case expr of
        Mono.MonoVarLocal name _ ->
            holdsValue env value name
                || (case Scope.letBound name env of
                        Just (Mono.MonoVarLocal other _) ->
                            holdsValue env value other

                        _ ->
                            False
                   )

        _ ->
            False


{-| Returns whether the variable `name` itself holds the value.
-}
holdsValue : Scope -> Value -> Name -> Bool
holdsValue env value name =
    case value of
        Variable variable ->
            Scope.isLocal env variable name

        PartOf pair index ->
            case Scope.partOf name env of
                Just ( Mono.MonoIndex i Mono.Tuple2Container _ (Mono.MonoRoot _ _), root ) ->
                    i == index && root == pair

                _ ->
                    False


{-| Returns the value of `expr` when it is an `Int` literal, directly or
through `let`s.
-}
intLiteral : Scope -> Mono.MonoExpr -> Maybe Int
intLiteral env expr =
    case resolveLocal env expr of
        Mono.MonoLiteral (Mono.LInt n) _ ->
            Just n

        _ ->
            Nothing


{-| Returns whether `expr` is the `Int` literal `value`, directly or
through `let`s.
-}
isIntLiteral : Scope -> Int -> Mono.MonoExpr -> Bool
isIntLiteral env value expr =
    intLiteral env expr == Just value


{-| Returns whether `fn` is the `Bytes.Decode` global `name`.
-}
isBytesDecodeGlobal : Globals -> String -> Mono.MonoExpr -> Bool
isBytesDecodeGlobal globals name fn =
    case fn of
        Mono.MonoVarGlobal _ specId _ ->
            case Reads.inSlice specId globals of
                Just (Mono.Global (ModuleName.Canonical pkg moduleName) globalName) ->
                    pkg == Pkg.bytes && moduleName == "Bytes.Decode" && globalName == name

                _ ->
                    False

        _ ->
            False


{-| Returns whether `fn` is the elm/core global `( moduleName, name )` or a
kernel whose home and name are in `kernels`.
-}
isCoreFunction : Globals -> List ( String, String ) -> ( String, String ) -> Mono.MonoExpr -> Bool
isCoreFunction globals kernels ( moduleName, name ) fn =
    case fn of
        Mono.MonoVarKernel _ _ home kernelName _ ->
            List.member ( home, kernelName ) kernels

        Mono.MonoVarGlobal _ specId _ ->
            case Reads.inSlice specId globals of
                Just (Mono.Global (ModuleName.Canonical pkg globalModule) globalName) ->
                    pkg == Pkg.core && globalModule == moduleName && globalName == name

                _ ->
                    False

        _ ->
            False


{-| Returns whether `fn` is `List.name` (`cons` or `reverse`), as the
elm/core global or the `List` kernel of that name.
-}
isCoreListFunction : Globals -> String -> Mono.MonoExpr -> Bool
isCoreListFunction globals name fn =
    isCoreFunction globals [ ( "List", name ) ] ( "List", name ) fn


{-| Applies `fn` to the four values when all are present, as `Maybe.map4`
would.
-}
map4 : (a -> b -> c -> d -> e) -> Maybe a -> Maybe b -> Maybe c -> Maybe d -> Maybe e
map4 fn ma mb mc md =
    case ma of
        Nothing ->
            Nothing

        Just a ->
            case mb of
                Nothing ->
                    Nothing

                Just b ->
                    case mc of
                        Nothing ->
                            Nothing

                        Just c ->
                            case md of
                                Nothing ->
                                    Nothing

                                Just d ->
                                    Just (fn a b c d)


{-| Applies `fn` to the five values when all are present, as `Maybe.map5`
would.
-}
map5 : (a -> b -> c -> d -> e -> f) -> Maybe a -> Maybe b -> Maybe c -> Maybe d -> Maybe e -> Maybe f
map5 fn ma mb mc md me =
    case ma of
        Nothing ->
            Nothing

        Just a ->
            case mb of
                Nothing ->
                    Nothing

                Just b ->
                    case mc of
                        Nothing ->
                            Nothing

                        Just c ->
                            case md of
                                Nothing ->
                                    Nothing

                                Just d ->
                                    case me of
                                        Nothing ->
                                            Nothing

                                        Just e ->
                                            Just (fn a b c d e)



-- ============================================================================
-- Decoder Node to Ops Compilation
-- ============================================================================


{-| The state threaded through the flattening of a `DecoderNode` into
operations.

`ops` holds the operations emitted so far, most recent first. `varCounter`
numbers the next placeholder. `paramBindings` pairs the number of the parameter of a
`DAndThen` with the placeholder of its first decoder's result, the innermost one first.

-}
type alias DecoderCompileState =
    { cursorName : String
    , varCounter : Int
    , ops : List IR.DecoderOp
    , paramBindings : List ( Int, String )
    }


{-| Returns the Loop IR decoder for `node`, reading from the cursor `"dcur"`.

Inside an `andThen`, a length or loop count that is the callback's parameter is
taken from the placeholder of the first decoder's result.

-}
decoderNodeToOps : DecoderNode -> IR.DecoderProgram
decoderNodeToOps node =
    let
        initialState =
            { cursorName = "dcur"
            , varCounter = 0
            , ops = []
            , paramBindings = []
            }

        ( resultVar, finalState ) =
            compileDecoderNode node initialState
    in
    { body = List.reverse finalState.ops, result = resultVar }


{-| Adds the operations for `node` to `state`, and returns the placeholder of
its result.

Child decoders are flattened in order before the operation that combines them.
A `DFail` adds a `ReturnNothing` and returns the placeholder `"fail"`, which
names no result.

-}
compileDecoderNode : DecoderNode -> DecoderCompileState -> ( String, DecoderCompileState )
compileDecoderNode node state =
    case node of
        DU8 ->
            let
                ( resultVar, state1 ) =
                    freshVar "u8" state
            in
            ( resultVar
            , { state1 | ops = IR.ReadU8 state.cursorName resultVar :: state1.ops }
            )

        DS8 ->
            let
                ( resultVar, state1 ) =
                    freshVar "i8" state
            in
            ( resultVar
            , { state1 | ops = IR.ReadI8 state.cursorName resultVar :: state1.ops }
            )

        DU16 endian ->
            let
                ( resultVar, state1 ) =
                    freshVar "u16" state
            in
            ( resultVar
            , { state1 | ops = IR.ReadU16 state.cursorName endian resultVar :: state1.ops }
            )

        DS16 endian ->
            let
                ( resultVar, state1 ) =
                    freshVar "i16" state
            in
            ( resultVar
            , { state1 | ops = IR.ReadI16 state.cursorName endian resultVar :: state1.ops }
            )

        DU32 endian ->
            let
                ( resultVar, state1 ) =
                    freshVar "u32" state
            in
            ( resultVar
            , { state1 | ops = IR.ReadU32 state.cursorName endian resultVar :: state1.ops }
            )

        DS32 endian ->
            let
                ( resultVar, state1 ) =
                    freshVar "i32" state
            in
            ( resultVar
            , { state1 | ops = IR.ReadI32 state.cursorName endian resultVar :: state1.ops }
            )

        DF32 endian ->
            let
                ( resultVar, state1 ) =
                    freshVar "f32" state
            in
            ( resultVar
            , { state1 | ops = IR.ReadF32 state.cursorName endian resultVar :: state1.ops }
            )

        DF64 endian ->
            let
                ( resultVar, state1 ) =
                    freshVar "f64" state
            in
            ( resultVar
            , { state1 | ops = IR.ReadF64 state.cursorName endian resultVar :: state1.ops }
            )

        DBytes length ->
            let
                ( resultVar, state1 ) =
                    freshVar "bytes" state
            in
            case length of
                LengthFromParameter number ->
                    ( resultVar
                    , { state1 | ops = IR.ReadBytesVar state.cursorName (placeholderOf number state.paramBindings) resultVar :: state1.ops }
                    )

                LengthExpression lenExpr ->
                    ( resultVar
                    , { state1 | ops = IR.ReadBytes state.cursorName lenExpr resultVar :: state1.ops }
                    )

        DString length ->
            let
                ( resultVar, state1 ) =
                    freshVar "str" state
            in
            case length of
                LengthFromParameter number ->
                    ( resultVar
                    , { state1 | ops = IR.ReadUtf8Var state.cursorName (placeholderOf number state.paramBindings) resultVar :: state1.ops }
                    )

                LengthExpression lenExpr ->
                    ( resultVar
                    , { state1 | ops = IR.ReadUtf8 state.cursorName lenExpr resultVar :: state1.ops }
                    )

        DSucceed valueExpr ->
            let
                ( resultVar, state1 ) =
                    freshVar "val" state
            in
            ( resultVar
            , { state1 | ops = IR.PushValue valueExpr resultVar :: state1.ops }
            )

        DFail ->
            ( "fail", { state | ops = IR.ReturnNothing :: state.ops } )

        DMap fnExpr innerNode ->
            let
                ( innerVar, state1 ) =
                    compileDecoderNode innerNode state

                ( resultVar, state2 ) =
                    freshVar "map" state1
            in
            ( resultVar
            , { state2 | ops = IR.Apply1 fnExpr innerVar resultVar :: state2.ops }
            )

        DMap2 fnExpr d1 d2 ->
            let
                ( var1, state1 ) =
                    compileDecoderNode d1 state

                ( var2, state2 ) =
                    compileDecoderNode d2 state1

                ( resultVar, state3 ) =
                    freshVar "map2" state2
            in
            ( resultVar
            , { state3 | ops = IR.Apply2 fnExpr var1 var2 resultVar :: state3.ops }
            )

        DMap3 fnExpr d1 d2 d3 ->
            let
                ( var1, state1 ) =
                    compileDecoderNode d1 state

                ( var2, state2 ) =
                    compileDecoderNode d2 state1

                ( var3, state3 ) =
                    compileDecoderNode d3 state2

                ( resultVar, state4 ) =
                    freshVar "map3" state3
            in
            ( resultVar
            , { state4 | ops = IR.Apply3 fnExpr var1 var2 var3 resultVar :: state4.ops }
            )

        DMap4 fnExpr d1 d2 d3 d4 ->
            let
                ( var1, state1 ) =
                    compileDecoderNode d1 state

                ( var2, state2 ) =
                    compileDecoderNode d2 state1

                ( var3, state3 ) =
                    compileDecoderNode d3 state2

                ( var4, state4 ) =
                    compileDecoderNode d4 state3

                ( resultVar, state5 ) =
                    freshVar "map4" state4
            in
            ( resultVar
            , { state5 | ops = IR.Apply4 fnExpr var1 var2 var3 var4 resultVar :: state5.ops }
            )

        DMap5 fnExpr d1 d2 d3 d4 d5 ->
            let
                ( var1, state1 ) =
                    compileDecoderNode d1 state

                ( var2, state2 ) =
                    compileDecoderNode d2 state1

                ( var3, state3 ) =
                    compileDecoderNode d3 state2

                ( var4, state4 ) =
                    compileDecoderNode d4 state3

                ( var5, state5 ) =
                    compileDecoderNode d5 state4

                ( resultVar, state6 ) =
                    freshVar "map5" state5
            in
            ( resultVar
            , { state6 | ops = IR.Apply5 fnExpr var1 var2 var3 var4 var5 resultVar :: state6.ops }
            )

        DLengthPrefixedString lenDecoder ->
            let
                ( lenVar, state1 ) =
                    compileLengthDecoder lenDecoder state

                ( resultVar, state2 ) =
                    freshVar "lpstr" state1
            in
            ( resultVar
            , { state2 | ops = IR.ReadUtf8Var state.cursorName lenVar resultVar :: state2.ops }
            )

        DLengthPrefixedBytes lenDecoder ->
            let
                ( lenVar, state1 ) =
                    compileLengthDecoder lenDecoder state

                ( resultVar, state2 ) =
                    freshVar "lpbytes" state1
            in
            ( resultVar
            , { state2 | ops = IR.ReadBytesVar state.cursorName lenVar resultVar :: state2.ops }
            )

        DAndThen firstDecoder number bodyDecoder ->
            let
                ( firstVar, state1 ) =
                    compileDecoderNode firstDecoder state

                -- Only a length or a loop count consults this binding.
                stateWithBinding =
                    { state1 | paramBindings = ( number, firstVar ) :: state1.paramBindings }
            in
            compileDecoderNode bodyDecoder stateWithBinding

        DCountLoop countSource order itemRead ->
            let
                ( resultVar, state1 ) =
                    freshVar "list" state

                count =
                    case countSource of
                        CountFromParameter number ->
                            IR.CountPlaceholder (placeholderOf number state.paramBindings)

                        CountExpression expr ->
                            IR.CountExpression expr

                        CountConst n ->
                            IR.CountLiteral n
            in
            ( resultVar
            , { state1
                | ops =
                    IR.LoopDecodeList count state.cursorName itemRead order resultVar
                        :: state1.ops
              }
            )

        DSentinelLoop sentinel order itemRead ->
            let
                ( resultVar, state1 ) =
                    freshVar "list" state
            in
            ( resultVar
            , { state1
                | ops =
                    IR.LoopSentinelDecodeList sentinel state.cursorName itemRead order resultVar
                        :: state1.ops
              }
            )


{-| Adds the integer read for `lenDecoder` to `state`, and returns the
placeholder of the length it reads.
-}
compileLengthDecoder : LengthDecoder -> DecoderCompileState -> ( String, DecoderCompileState )
compileLengthDecoder lenDecoder state =
    case lenDecoder of
        LenU8 ->
            let
                ( resultVar, state1 ) =
                    freshVar "len8" state
            in
            ( resultVar
            , { state1 | ops = IR.ReadU8 state.cursorName resultVar :: state1.ops }
            )

        LenI8 ->
            let
                ( resultVar, state1 ) =
                    freshVar "len8" state
            in
            ( resultVar
            , { state1 | ops = IR.ReadI8 state.cursorName resultVar :: state1.ops }
            )

        LenU16 endian ->
            let
                ( resultVar, state1 ) =
                    freshVar "len16" state
            in
            ( resultVar
            , { state1 | ops = IR.ReadU16 state.cursorName endian resultVar :: state1.ops }
            )

        LenI16 endian ->
            let
                ( resultVar, state1 ) =
                    freshVar "len16" state
            in
            ( resultVar
            , { state1 | ops = IR.ReadI16 state.cursorName endian resultVar :: state1.ops }
            )

        LenU32 endian ->
            let
                ( resultVar, state1 ) =
                    freshVar "len32" state
            in
            ( resultVar
            , { state1 | ops = IR.ReadU32 state.cursorName endian resultVar :: state1.ops }
            )

        LenI32 endian ->
            let
                ( resultVar, state1 ) =
                    freshVar "len32" state
            in
            ( resultVar
            , { state1 | ops = IR.ReadI32 state.cursorName endian resultVar :: state1.ops }
            )


{-| Returns a new placeholder, `prefix` followed by `_` and the next number,
and the state with that number used.
-}
freshVar : String -> DecoderCompileState -> ( String, DecoderCompileState )
freshVar prefix state =
    ( prefix ++ "_" ++ String.fromInt state.varCounter
    , { state | varCounter = state.varCounter + 1 }
    )


{-| Returns the placeholder of the first decoder's result for the parameter with this number. The parameter is that of an enclosing
`DAndThen`, since it was in scope where it was read.
-}
placeholderOf : Int -> List ( Int, String ) -> String
placeholderOf number bindings =
    case bindings of
        ( bound, placeholder ) :: outer ->
            if bound == number then
                placeholder

            else
                placeholderOf number outer

        [] ->
            crash "BytesFusion.Reify: the parameter of an andThen callback is read outside the callback"
