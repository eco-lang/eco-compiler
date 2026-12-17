module MatmulSum exposing (main)

{-| The acceptance program of sub-plan 13's spike
(plans/eco-0.3.0-elm-explorations-13-tensor-max-study.md): `sum (matmul a b)`
computed eagerly by `Tensor` and by MAX through `Tensor.Graph`, native, with
MAX enabled.

  - Exact case: `a : [64,32]` and `b : [32,16]`, F32, entries
    `(i*7 + j*3) mod 11 - 5` (row i, column j), so every product and partial
    sum is a small integer, exact in f32 whatever the summation order: the two
    results must be equal.
  - Tolerance case: the same entries scaled by 0.1 and shifted by 0.03, so
    neither is exact; the results must agree within a relative 1e-5.
  - Broadcast case: `a + bias` with `bias : [32]`, the whole [64,32] result
    compared with `Tensor.add` (exact: one rounding per element either way).
  - The exact graph is run a second time; that run is served by the kernel's
    process cache (the kernel prints its compile and run times on stderr).
  - A graph with mismatched shapes is refused before MAX sees it.

-}

-- CHECK: exact eager: 219
-- CHECK: exact max: 219
-- CHECK: exact equal: True
-- CHECK: tolerance within 1e-5: True
-- CHECK: broadcast equal: True
-- CHECK: cached run equal: True
-- CHECK: refused: Refused "matmul: shapes [64,32] and [64,32] do not match"

import Stream
import System
import Task exposing (Task)
import Tensor exposing (DType(..), Tensor)
import Tensor.Graph as Graph


type Msg
    = Done String
    | Printed


main : Platform.Program System.Environment System.Environment Msg
main =
    Platform.worker
        { init = \env -> ( env, Task.perform Done report )
        , update = update
        , subscriptions = \_ -> Sub.none
        }


update : Msg -> System.Environment -> ( System.Environment, Cmd Msg )
update msg env =
    case msg of
        Done text ->
            ( env, Stream.logLine text env.stdout |> Task.perform (\_ -> Printed) )

        Printed ->
            ( env, Cmd.none )


entry : Int -> Int -> Float
entry i j =
    toFloat (modBy 11 (i * 7 + j * 3) - 5)


matrix : (Float -> Float) -> Int -> Int -> Tensor
matrix f rows cols =
    let
        xs =
            List.concatMap (\i -> List.map (\j -> f (entry i j)) (List.range 0 (cols - 1))) (List.range 0 (rows - 1))
    in
    Tensor.fromList F32 [ rows, cols ] xs |> orCrash


vector : List Float -> Tensor
vector xs =
    Tensor.fromList F32 [ List.length xs ] xs |> orCrash


{-| The shapes above are valid, so a constructor never gives Nothing here.
-}
orCrash : Maybe Tensor -> Tensor
orCrash m =
    case m of
        Just t ->
            t

        Nothing ->
            Debug.todo "invalid tensor shape"


matmulSum : Graph.Node
matmulSum =
    Graph.sum (Graph.matmul (Graph.input 0) (Graph.input 1))


first : Tensor -> Float
first t =
    Tensor.toList t |> List.head |> Maybe.withDefault (0 / 0)


errorText : Graph.Error -> String
errorText e =
    case e of
        Graph.MaxUnavailable m ->
            "MaxUnavailable " ++ quote m

        Graph.Refused m ->
            "Refused " ++ quote m

        Graph.Failed m ->
            "Failed " ++ quote m


quote : String -> String
quote s =
    "\"" ++ s ++ "\""


boolText : Bool -> String
boolText b =
    if b then
        "True"

    else
        "False"


{-| Runs every case and gives the lines to print; a MAX error becomes a line.
-}
report : Task Never String
report =
    let
        a =
            matrix identity 64 32

        b =
            matrix identity 32 16

        eager =
            Tensor.sum (Tensor.matmul a b)

        a2 =
            matrix (\x -> x * 0.1 + 0.03) 64 32

        b2 =
            matrix (\x -> x * 0.1 + 0.03) 32 16

        eager2 =
            Tensor.sum (Tensor.matmul a2 b2)

        bias =
            vector (List.map (\j -> toFloat (modBy 5 j) - 2.5) (List.range 0 31))

        lines =
            Graph.run matmulSum [ a, b ]
                |> Task.andThen
                    (\r1 ->
                        Graph.run matmulSum [ a2, b2 ]
                            |> Task.andThen
                                (\r2 ->
                                    Graph.run (Graph.add (Graph.input 0) (Graph.input 1)) [ a, bias ]
                                        |> Task.andThen
                                            (\r3 ->
                                                Graph.run matmulSum [ a, b ]
                                                    |> Task.map
                                                        (\r4 ->
                                                            [ "exact eager: " ++ String.fromFloat eager
                                                            , "exact max: " ++ String.fromFloat (first r1)
                                                            , "exact max shape: " ++ Debug.toString (Tensor.shape r1)
                                                            , "exact equal: " ++ boolText (first r1 == eager)
                                                            , "tolerance eager: " ++ String.fromFloat eager2
                                                            , "tolerance max: " ++ String.fromFloat (first r2)
                                                            , "tolerance within 1e-5: "
                                                                ++ boolText (abs (first r2 - eager2) <= 1.0e-5 * abs eager2)
                                                            , "broadcast equal: " ++ boolText (r3 == Tensor.add a bias)
                                                            , "cached run equal: " ++ boolText (r4 == r1)
                                                            ]
                                                        )
                                            )
                                )
                    )
                |> Task.onError (\e -> Task.succeed [ "error: " ++ errorText e ])

        refused =
            Graph.run matmulSum [ a, a ]
                |> Task.map (\_ -> "refused: (it ran)")
                |> Task.onError (\e -> Task.succeed ("refused: " ++ errorText e))
    in
    Task.map2 (\ls r -> String.join "\n" (ls ++ [ r ])) lines refused
