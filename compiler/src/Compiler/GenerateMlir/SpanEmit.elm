module Compiler.GenerateMlir.SpanEmit exposing
    ( Emit, begin, done, fresh, op, op1, region, ifThenElse, ifThenElseTo, whileLoop
    , constI64, constI32, arith, cmpI, select, truncI32, fromEnd
    )

{-| Some operations compile to a long sequence of MLIR ops, with branches and loops
in it. Writing one out means passing two things from each op to the next: the
code generation context, which gives out fresh variable names, and the ops
emitted so far. This module is a small builder that does the passing.

An `Emit` holds the two. `begin` makes one from a context, a helper that
emits an op adds it, and `done` gives back the context and the ops in order.
Operands are given as the names of SSA variables, and a helper that binds its result
to a new variable returns that name together with the new `Emit`.

@docs Emit, begin, done, fresh, op, op1, region, ifThenElse, ifThenElseTo, whileLoop
@docs constI64, constI32, arith, cmpI, select, truncI32, fromEnd

-}

import Compiler.GenerateMlir.Context as Ctx
import Compiler.GenerateMlir.Ops as Ops
import Dict
import Mlir.Mlir exposing (MlirAttr(..), MlirOp, MlirRegion, MlirType(..))



-- ====== ARITHMETIC ======


{-| Emits an `i64` constant.
-}
constI64 : Int -> Emit -> ( String, Emit )
constI64 value e0 =
    let
        ( v, e1 ) =
            fresh e0

        ( c, o ) =
            Ops.arithConstantInt e1.ctx v value
    in
    ( v, { ctx = c, ops = o :: e1.ops } )


{-| Emits an `i32` constant.
-}
constI32 : Int -> Emit -> ( String, Emit )
constI32 value e0 =
    let
        ( v, e1 ) =
            fresh e0

        ( c, o ) =
            Ops.arithConstantInt32 e1.ctx v value
    in
    ( v, { ctx = c, ops = o :: e1.ops } )


{-| Emits the op `name`, such as `arith.addi`, on `a` and `b`, with operands and
result all of type `ty`.
-}
arith : String -> String -> String -> MlirType -> Emit -> ( String, Emit )
arith name a b ty =
    op1 name [ ( a, ty ), ( b, ty ) ] ty []


{-| Emits the truncation of the `i64` `a` to an `i32`.
-}
truncI32 : String -> Emit -> ( String, Emit )
truncI32 a =
    op1 "arith.trunci" [ ( a, I64 ) ] I32 []


{-| Emits `x + len` when the `i64` `x` is negative, and `x` otherwise: an index that
counts from the end when it is negative, as in JavaScript. `zero` is a variable
holding 0. The result is not clamped, so it can still be negative or past `len`.
-}
fromEnd : String -> String -> String -> Emit -> ( String, Emit )
fromEnd x len zero e0 =
    let
        ( neg, e1 ) =
            fresh e0

        e2 =
            op "arith.cmpi"
                [ ( x, I64 ), ( zero, I64 ) ]
                [ ( neg, I1 ) ]
                [ ( "predicate", IntAttr (Just I64) 2 ) ]
                e1

        ( shifted, e3 ) =
            arith "arith.addi" x len I64 e2
    in
    op1 "arith.select" [ ( neg, I1 ), ( shifted, I64 ), ( x, I64 ) ] I64 [] e3



-- ====== EMISSION ======


{-| The code generation context and the ops emitted so far, latest first.
-}
type alias Emit =
    { ctx : Ctx.Context
    , ops : List MlirOp
    }


{-| Returns an `Emit` with no ops.
-}
begin : Ctx.Context -> Emit
begin ctx =
    { ctx = ctx, ops = [] }


{-| Returns the context and the ops in the order they were emitted.
-}
done : Emit -> ( Ctx.Context, List MlirOp )
done e =
    ( e.ctx, List.reverse e.ops )


{-| Returns a fresh variable name. It emits nothing.
-}
fresh : Emit -> ( String, Emit )
fresh e =
    let
        ( v, c ) =
            Ctx.freshVar e.ctx
    in
    ( v, { e | ctx = c } )


{-| Emits the op `name` with `operands`, `results` and `attrs`. The operands' types
are also written as the `_operand_types` attribute.
-}
op : String -> List ( String, MlirType ) -> List ( String, MlirType ) -> List ( String, MlirAttr ) -> Emit -> Emit
op name operands results attrs e =
    let
        ( c, o ) =
            Ops.mlirOp e.ctx name
                |> Ops.opBuilder.withOperands (List.map Tuple.first operands)
                |> Ops.opBuilder.withResults results
                |> Ops.opBuilder.withAttrs
                    (Dict.fromList
                        (( "_operand_types", ArrayAttr Nothing (List.map (Tuple.second >> TypeAttr) operands) ) :: attrs)
                    )
                |> Ops.opBuilder.build
    in
    { ctx = c, ops = o :: e.ops }


{-| Emits the op `name` with one result of type `ty`, and returns the fresh variable
that holds it.
-}
op1 : String -> List ( String, MlirType ) -> MlirType -> List ( String, MlirAttr ) -> Emit -> ( String, Emit )
op1 name operands ty attrs e0 =
    let
        ( v, e1 ) =
            fresh e0
    in
    ( v, op name operands [ ( v, ty ) ] attrs e1 )


-- ====== REGIONS ======


{-| Builds a region with no arguments, ended by an `scf.yield` of the values `body`
returns. `body` is given an empty op list, so its ops go into the region and not
into the `Emit` that `region` returns.
-}
region : (Emit -> ( List ( String, MlirType ), Emit )) -> Emit -> ( MlirRegion, Emit )
region body e0 =
    let
        ( yields, e1 ) =
            body { ctx = e0.ctx, ops = [] }

        ( c, yieldOp ) =
            Ops.scfYieldMany e1.ctx yields
    in
    ( Ops.mkRegion [] (List.reverse e1.ops) yieldOp, { e0 | ctx = c } )


{-| Emits an `scf.if` on `cond`, an `i1`. Each branch gives one value of type `ty`,
and the result is that of the branch taken.
-}
ifThenElse : String -> MlirType -> (Emit -> ( String, Emit )) -> (Emit -> ( String, Emit )) -> Emit -> ( String, Emit )
ifThenElse cond ty thenBody elseBody e0 =
    let
        ( r, e1 ) =
            fresh e0
    in
    ( r, ifThenElseTo r cond ty thenBody elseBody e1 )


{-| Emits what `ifThenElse` does, with the result bound to the given variable `r`.
-}
ifThenElseTo : String -> String -> MlirType -> (Emit -> ( String, Emit )) -> (Emit -> ( String, Emit )) -> Emit -> Emit
ifThenElseTo r cond ty thenBody elseBody e0 =
    let
        one body e =
            let
                ( v, eb ) =
                    body e
            in
            ( [ ( v, ty ) ], eb )

        ( thenR, e1 ) =
            region (one thenBody) e0

        ( elseR, e3 ) =
            region (one elseBody) e1

        ( c, ifOp ) =
            Ops.mlirOp e3.ctx "scf.if"
                |> Ops.opBuilder.withOperands [ cond ]
                |> Ops.opBuilder.withResults [ ( r, ty ) ]
                |> Ops.opBuilder.withRegions [ thenR, elseR ]
                |> Ops.opBuilder.withAttrs (Dict.singleton "_operand_types" (ArrayAttr Nothing [ TypeAttr I1 ]))
                |> Ops.opBuilder.build
    in
    { ctx = c, ops = ifOp :: e3.ops }


{-| Emits an `arith.cmpi` of two `i64`s. `pred` is the number `arith.cmpi` gives the
predicate: 0 eq, 1 ne, 2 slt, 3 sle, 4 sgt, 5 sge.
-}
cmpI : Int -> String -> String -> Emit -> ( String, Emit )
cmpI pred a b =
    op1 "arith.cmpi" [ ( a, I64 ), ( b, I64 ) ] I1 [ ( "predicate", IntAttr (Just I64) pred ) ]


{-| Emits an `arith.select`: `a` when `c` is true and `b` otherwise, both of type
`ty`.
-}
select : String -> String -> String -> MlirType -> Emit -> ( String, Emit )
select c a b ty =
    op1 "arith.select" [ ( c, I1 ), ( a, ty ), ( b, ty ) ] ty []


{-| Emits an `scf.while` whose loop values start as `inits`, each a value and its
type. Before each iteration `cond` is given the current values and returns an
`i1`, whether to go on. `body` is given the same values and returns the next
ones, in the order of `inits`. The result is the loop values for which the
condition was false.
-}
whileLoop : List ( String, MlirType ) -> (List String -> Emit -> ( String, Emit )) -> (List String -> Emit -> ( List String, Emit )) -> Emit -> ( List String, Emit )
whileLoop inits cond body e0 =
    let
        types =
            List.map Tuple.second inits

        freshN e =
            List.foldl
                (\_ ( acc, ee ) ->
                    let
                        ( v, ef ) =
                            fresh ee
                    in
                    ( acc ++ [ v ], ef )
                )
                ( [], e )
                types

        ( beforeArgs, e1 ) =
            freshN e0

        ( afterArgs, e2 ) =
            freshN e1

        ( results, e3 ) =
            freshN e2

        ( c, b1 ) =
            cond beforeArgs { ctx = e3.ctx, ops = [] }

        ( ctxB, condOp ) =
            Ops.scfCondition b1.ctx c (List.map2 Tuple.pair beforeArgs types)

        beforeR =
            Ops.mkRegion (List.map2 Tuple.pair beforeArgs types) (List.reverse b1.ops) condOp

        ( ys, a1 ) =
            body afterArgs { ctx = ctxB, ops = [] }

        ( ctxA, yieldOp ) =
            Ops.scfYieldMany a1.ctx (List.map2 Tuple.pair ys types)

        afterR =
            Ops.mkRegion (List.map2 Tuple.pair afterArgs types) (List.reverse a1.ops) yieldOp

        ( ctxW, whileOp ) =
            Ops.scfWhile ctxA (List.map3 (\r ( i, _ ) t -> ( r, i, t )) results inits types) beforeR afterR
    in
    ( results, { ctx = ctxW, ops = whileOp :: e3.ops } )
