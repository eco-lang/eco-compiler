module MatmulSum exposing (main)

{-| Checks that `Tensor.Graph`, which runs tensor operations on the MAX inference engine, gives the
results that `Tensor` computes itself. It is a program that runs a few cases and prints a line or
more for each. It needs MAX to be available: otherwise one error line takes the place of the results
of all cases but the last.

  - The exact case computes `sum (matmul a b)` from matrices of small integers. Every product and
    partial sum is an integer that an `F32` holds exactly, so the order of the additions does not
    matter and the two results must be equal.
  - The tolerance case is the same with entries that an `F32` cannot hold exactly. The results must
    agree to within a relative 1e-5.
  - The broadcast case adds a vector to each row of a matrix. The whole tensors must be equal.
  - The cached case runs the graph of the exact case again, for which `Tensor.Graph` can use the
    graph it has already compiled. The result must equal the first one.
  - The refused case multiplies matrices whose shapes do not fit, and must fail with `Refused`.

The `CHECK` lines below are lines that a passing run prints, in this order. The program prints a few
others between them.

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


{-| What the program is told as it runs.

`Done` carries the text of the finished report.

`Printed` says that writing the report to standard output has ended.

-}
type Msg
    = Done String
    | Printed


{-| The program. It makes the report and writes it to standard output.
-}
main : Platform.Program System.Environment System.Environment Msg
main =
    Platform.worker
        { init = \env -> ( env, Task.perform Done report )
        , update = update
        , subscriptions = \_ -> Sub.none
        }


{-| Writes the report once it is done.
-}
update : Msg -> System.Environment -> ( System.Environment, Cmd Msg )
update msg env =
    case msg of
        Done text ->
            ( env, Stream.logLine text env.stdout |> Task.perform (\_ -> Printed) )

        Printed ->
            ( env, Cmd.none )


{-| Returns the entry in row `i` and column `j` of the matrices of the exact case: an integer
between -5 and 5, both included.
-}
entry : Int -> Int -> Float
entry i j =
    toFloat (modBy 11 (i * 7 + j * 3) - 5)


{-| Builds an `F32` matrix with `f` applied to each `entry`. Ends the program if `rows` and `cols`
are not a valid shape.
-}
matrix : (Float -> Float) -> Int -> Int -> Tensor
matrix f rows cols =
    let
        xs =
            List.concatMap (\i -> List.map (\j -> f (entry i j)) (List.range 0 (cols - 1))) (List.range 0 (rows - 1))
    in
    Tensor.fromList F32 [ rows, cols ] xs |> orCrash


{-| Builds an `F32` tensor of rank 1 from its elements.
-}
vector : List Float -> Tensor
vector xs =
    Tensor.fromList F32 [ List.length xs ] xs |> orCrash


{-| Returns the tensor, or ends the program if there is none.
-}
orCrash : Maybe Tensor -> Tensor
orCrash m =
    case m of
        Just t ->
            t

        Nothing ->
            Debug.todo "invalid tensor shape"


{-| The graph of `sum (matmul a b)`, where `a` and `b` are the first and the second input.
-}
matmulSum : Graph.Node
matmulSum =
    Graph.sum (Graph.matmul (Graph.input 0) (Graph.input 1))


{-| Returns the first element of a tensor, or NaN if it is empty.
-}
first : Tensor -> Float
first t =
    Tensor.toList t |> List.head |> Maybe.withDefault (0 / 0)


{-| Returns the name of the constructor and its message in quotes.
-}
errorText : Graph.Error -> String
errorText e =
    case e of
        Graph.MaxUnavailable m ->
            "MaxUnavailable " ++ quote m

        Graph.Refused m ->
            "Refused " ++ quote m

        Graph.Failed m ->
            "Failed " ++ quote m


{-| Puts `s` in double quotes. It escapes nothing.
-}
quote : String -> String
quote s =
    "\"" ++ s ++ "\""


{-| Returns `True` or `False` as text.
-}
boolText : Bool -> String
boolText b =
    if b then
        "True"

    else
        "False"


{-| Runs the cases one after the other and gives the lines to print, joined into one text.

If any graph but that of the refused case fails, one line with the error replaces the lines of all
the other cases.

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
