module TaggedUnionDerefExtTest exposing (main)

{-| The program of `TaggedUnionTest`, with `ECO_INLINE_DEREF_EXT=0`: many of the heap reads
in compiled code are then calls of the runtime's functions instead of inline loads. Those functions
must never receive a word that still carries a constructor index. In a runtime built with heap
validation, several of them abort when they do.

Some constructors of a custom type need no heap object. In a _tagged union_ each word carries the
index of its constructor, so a constructor whose one field is boxed can be that field's own word
with the index added. A mistake in adding, testing or removing the index would show as a wrong
branch, a wrong field or a false equality, and a collection that dropped it would do the same later
on.

In the types here that form is taken by `Named`, `Ok`, `Err` and `Var`. The other constructors are
constant words when they have no field, and heap objects otherwise: `Neg` is one because its field
is itself a tagged union. `Named ""` puts the index on a constant word, the empty string.

The values are matched with `case`, compared with `==`, printed, and held in a record, a list, an
array, `Dict` values, a closure and a top-level constant. `Named` is also passed as a function.
After a loop that allocates three million more, meant to run minor collections, two of the first
values are read again. No `Maybe Shape` appears: a `Maybe` that needs no object for `Just` never has
a tagged union as its payload.

-}

-- ENV: ECO_INLINE_DEREF_EXT=0
-- CHECK: shapes: [Empty,Named "a",Sized 3,Pair "p" 4,Named ""]
-- CHECK: describe: ["empty","named a","sized 3","pair p 4","named "]
-- CHECK: eqs: [True,False,False,True,False]
-- CHECK: results: [Ok { n = 1 },Err "bad"]
-- CHECK: resultN: [1,0]
-- CHECK: eval: -9
-- CHECK: exprs: Add (Lit 3) (Neg (Add (Lit 10) (Var "ab")))
-- CHECK: inRecord: { s = Named "r" }
-- CHECK: inArray: [Named "x",Named "y"]
-- CHECK: dict: [(1,Named "d"),(2,Empty)]
-- CHECK: closure: "named c"
-- CHECK: topLevel: Named "top"
-- CHECK: mapped: [Named "m1",Named "m2"]
-- CHECK: churn: 3000000
-- CHECK: after: [Empty,Named "a",Sized 3,Pair "p" 4,Named ""]
-- CHECK: afterExpr: -9

import Array
import Dict
import Html exposing (text)


{-| A type with a constructor without fields, one with a boxed field, one with a raw `Int` field and
one with two fields.
-}
type Shape
    = Empty
    | Named String
    | Sized Int
    | Pair String Int


{-| The payload of `Ok`, a record, so that both constructors of the `Result` have a boxed field.
-}
type alias Rec =
    { n : Int }


{-| A recursive type. Of its constructors, `Var` alone is represented by the word of its field.
-}
type Expr
    = Lit Int
    | Var String
    | Neg Expr
    | Add Expr Expr


{-| A tagged value held by a top-level constant.
-}
topLevel : Shape
topLevel =
    Named "top"


{-| Returns a text that names the constructor and shows its fields.
-}
describe : Shape -> String
describe s =
    case s of
        Empty ->
            "empty"

        Named name ->
            "named " ++ name

        Sized k ->
            "sized " ++ String.fromInt k

        Pair a b ->
            "pair " ++ a ++ " " ++ String.fromInt b


{-| Returns the value of an expression, counting a variable as the length of its name.
-}
eval : Expr -> Int
eval e =
    case e of
        Lit k ->
            k

        Var name ->
            String.length name

        Neg x ->
            negate (eval x)

        Add a b ->
            eval a + eval b


{-| Returns the `n` of an `Ok`, and 0 for an `Err`.
-}
resultN : Result String Rec -> Int
resultN r =
    case r of
        Ok rec ->
            rec.n

        Err _ ->
            0


main =
    let
        shapes =
            [ Empty, Named "a", Sized 3, Pair "p" 4, Named "" ]

        _ =
            Debug.log "shapes" shapes

        _ =
            Debug.log "describe" (List.map describe shapes)

        _ =
            Debug.log "eqs"
                [ Named "a" == Named "a"
                , Named "a" == Named "b"
                , Named "" == Empty
                , Pair "p" 4 == Pair "p" 4
                , Named "p" == Sized 4
                ]

        results : List (Result String Rec)
        results =
            [ Ok { n = 1 }, Err "bad" ]

        _ =
            Debug.log "results" results

        _ =
            Debug.log "resultN" (List.map resultN results)

        expr =
            Add (Lit 3) (Neg (Add (Lit 10) (Var "ab")))

        _ =
            Debug.log "eval" (eval expr)

        _ =
            Debug.log "exprs" expr

        _ =
            Debug.log "inRecord" { s = Named "r" }

        _ =
            Debug.log "inArray" (Array.toList (Array.fromList [ Named "x", Named "y" ]))

        _ =
            Debug.log "dict" (Dict.toList (Dict.fromList [ ( 1, Named "d" ), ( 2, Empty ) ]))

        f =
            \() -> describe (Named "c")

        _ =
            Debug.log "closure" (f ())

        _ =
            Debug.log "topLevel" topLevel

        _ =
            Debug.log "mapped" (List.map Named [ "m1", "m2" ])

        churn =
            List.range 1 3000000
                |> List.map (\i -> Named (String.fromInt i))
                |> List.filter (\s -> s /= Empty)
                |> List.length

        _ =
            Debug.log "churn" churn

        -- The values built before the churn, which ran minor collections, read again.
        _ =
            Debug.log "after" shapes

        _ =
            Debug.log "afterExpr" (eval expr)
    in
    text "done"
