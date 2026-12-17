module Tensor.Graph exposing
    ( Graph, Node
    , input, matmul, add, sum
    , run, Error(..)
    )

{-| A small graph of tensor operations run by Modular MAX: the spike of
`plans/eco-0.3.0-elm-explorations-13-tensor-max-study.md` (Route 1, library
level). Not part of eco/experimental.

A `Node` records operations on symbolic tensors; `run` turns the graph into one
MAX `mo` graph, compiles it (once per graph shape and process), runs it on
copies of the given tensors and returns the result as a new `Tensor`.

    run (sum (matmul (input 0) (input 1))) [ a, b ]

`run` is a `Task`: it loads MAX (a 300 MB library) on first use, writes the
graph to a temporary file for MAX's compiler, and fails with `MaxUnavailable`
where MAX is not installed, so its outcome depends on the machine as well as
on its arguments.

Rules, as `Tensor`'s eager operations have them: one element type in a graph
(F64, F32, I64, I32 or U8; Boolean tensors have no arithmetic); `matmul` of two
rank-2 tensors with matching inner dimensions; `add` with numpy broadcasting.
A graph that breaks a rule fails with `Refused` before MAX sees it. Empty
tensors are refused too. MAX's summation order is not `Tensor`'s, so a
Float result may differ from the eager one in the last bits.

Native backend only: on JavaScript (and the JVM) `run` fails with
`MaxUnavailable "native only"`.

@docs Graph, Node
@docs input, matmul, add, sum
@docs run, Error

-}

import Eco.Kernel.TensorMax
import Task exposing (Task)
import Tensor exposing (Tensor)


{-| A symbolic tensor: an input of `run`, or an operation on other nodes.
-}
type Node
    = Input Int
    | Matmul Node Node
    | Add Node Node
    | Sum Node


{-| A graph is the node of its result.
-}
type alias Graph =
    Node


{-| Why `run` gave no tensor.

  - `MaxUnavailable`: MAX could not be loaded (not installed, not the version
    eco was built for, or not the native backend).
  - `Refused`: the graph or its inputs break a rule above.
  - `Failed`: MAX reported an error while compiling or running.

-}
type Error
    = MaxUnavailable String
    | Refused String
    | Failed String


{-| The `i`-th tensor given to `run`, counting from 0.
-}
input : Int -> Node
input =
    Input


{-| The matrix product of two rank-2 nodes.
-}
matmul : Node -> Node -> Node
matmul =
    Matmul


{-| The element-wise sum, with numpy broadcasting.
-}
add : Node -> Node -> Node
add =
    Add


{-| The sum of all elements, as a tensor of shape `[1]`.
-}
sum : Node -> Node
sum =
    Sum


{-| Runs the graph whose result is `node` on `inputs`.
-}
run : Node -> List Tensor -> Task Error Tensor
run node inputs =
    case serialise node of
        Ok ops ->
            kernelRun ops inputs
                |> Task.mapError toError

        Err msg ->
            Task.fail (Refused msg)


{-| The op list the kernel reads: one node per line (`input k`, `matmul a b`,
`add a b`, `sum a`), operands by line number, the result last.
-}
serialise : Node -> Result String String
serialise node =
    let
        ( _, lines, bad ) =
            emit node ( 0, [], Nothing )
    in
    case bad of
        Just msg ->
            Err msg

        Nothing ->
            Ok (String.join "\n" (List.reverse lines))


emit : Node -> ( Int, List String, Maybe String ) -> ( Int, List String, Maybe String )
emit node state =
    case node of
        Input k ->
            if k < 0 then
                let
                    ( n, lines, _ ) =
                        state
                in
                ( n, lines, Just ("input " ++ String.fromInt k ++ ": inputs count from 0") )

            else
                push ("input " ++ String.fromInt k) state

        Matmul a b ->
            binary "matmul" a b state

        Add a b ->
            binary "add" a b state

        Sum a ->
            let
                stateA =
                    emit a state
            in
            push ("sum " ++ String.fromInt (lastIndex stateA)) stateA


binary : String -> Node -> Node -> ( Int, List String, Maybe String ) -> ( Int, List String, Maybe String )
binary op a b state =
    let
        stateA =
            emit a state

        ia =
            lastIndex stateA

        stateB =
            emit b stateA
    in
    push (op ++ " " ++ String.fromInt ia ++ " " ++ String.fromInt (lastIndex stateB)) stateB


push : String -> ( Int, List String, Maybe String ) -> ( Int, List String, Maybe String )
push line ( n, lines, bad ) =
    ( n + 1, line :: lines, bad )


lastIndex : ( Int, List String, Maybe String ) -> Int
lastIndex ( n, _, _ ) =
    n - 1


toError : ( Int, String ) -> Error
toError ( kind, msg ) =
    case kind of
        0 ->
            MaxUnavailable msg

        1 ->
            Refused msg

        _ ->
            Failed msg


kernelRun : String -> List Tensor -> Task ( Int, String ) Tensor
kernelRun ops inputs =
    Eco.Kernel.TensorMax.run ops inputs
