module Tensor.Graph exposing
    ( Graph, Node
    , input, matmul, add, sum
    , run, Error(..)
    )

{-| This module is an experiment in running tensor operations on MAX, Modular's inference engine,
which compiles a graph of operations as a whole. `Tensor`'s own functions compute their result at
once, so there is no graph to give it. This module records one instead.

A `Node` stands for a tensor that has not been computed. `matmul`, `add` and `sum` make new nodes
from others, and `run` computes a node from the tensors that its `input` nodes stand for:

    run (sum (matmul (input 0) (input 1))) [ a, b ]

`run` checks the graph and refuses one that breaks these rules:

  - Each `input` has a tensor at its index in the list.
  - The inputs it uses have one element type, which is not `Boolean`, and none of them is empty.
  - `matmul` takes two tensors of rank 2 whose inner dimensions are equal.
  - `add` takes two tensors whose shapes broadcast, as for `Tensor.add`.
  - No node has more elements than a `Tensor` may have.

It then loads MAX, if this is the first graph to get that far, has MAX compile the graph, and runs
it on copies of the tensors. A compiled graph is kept while the program runs and is used again for
a graph with the same operations, shapes and element type, unless the environment variable
`ECO_TENSOR_MAX_NO_PROCESS_CACHE` turns that off. The outcome depends on the machine as well as on
the arguments, since MAX may not be installed, and so `run` is a `Task`.

MAX need not add numbers in the order `Tensor` does, so an `F64` or `F32` result can differ from
`Tensor`'s by rounding.

Only the native kernel can run a graph. The JavaScript kernel fails with `MaxUnavailable` and
does not check the graph.

@docs Graph, Node
@docs input, matmul, add, sum
@docs run, Error

-}

import Eco.Kernel.TensorMax
import Task exposing (Task)
import Tensor exposing (Tensor)


{-| A tensor described by the operations that give it.

A node is made by `input`, `matmul`, `add` or `sum`. Making one checks nothing: a node whose shapes
do not fit is found by `run`.

-}
type Node
    = Input Int
    | Matmul Node Node
    | Add Node Node
    | Sum Node


{-| A graph of operations, given as the node of its result. This is another name for `Node`, not a new
type.
-}
type alias Graph =
    Node


{-| The reason `run` gave no tensor. Each constructor carries a message for people to read.

`MaxUnavailable` means that MAX could not be used, for example because it is not installed, because
it is not the version the program was built for, or because the program does not run natively.

`Refused` means that the graph or its inputs break one of the rules in the module's description.

`Failed` means that something went wrong after that, such as an error MAX reported while it
compiled or ran the graph.

-}
type Error
    = MaxUnavailable String
    | Refused String
    | Failed String


{-| Returns the node for the tensor at index `i` of the list given to `run`, counting from 0.
-}
input : Int -> Node
input =
    Input


{-| Returns the node for the matrix product of two tensors of rank 2.
-}
matmul : Node -> Node -> Node
matmul =
    Matmul


{-| Returns the node for the element-wise sum of two tensors, with the broadcasting of `Tensor.add`.
-}
add : Node -> Node -> Node
add =
    Add


{-| Returns the node for the sum of all elements. It is a tensor of shape `[ 1 ]`, where `Tensor.sum`
gives a `Float`.
-}
sum : Node -> Node
sum =
    Sum


{-| Computes `node` from `inputs`, the tensors its `input` nodes stand for. A tensor the graph does not
use is ignored.

Natively the task does all its work in one step, compiling included, so no other Elm code in the
program runs until it has finished.

-}
run : Node -> List Tensor -> Task Error Tensor
run node inputs =
    case serialise node of
        Ok ops ->
            kernelRun ops inputs
                |> Task.mapError toError

        Err msg ->
            Task.fail (Refused msg)


{-| Writes a graph as the text the kernel reads, or returns a message when an input index is negative.

The text has one line per node: `input k`, `matmul a b`, `add a b` or `sum a`. An operand is the
number of an earlier line, counting from 0, and the last line is the result. A node that is used
twice is written twice.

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


{-| Adds the lines of `node` and of the nodes it is made from to the state.

The state is the number of lines so far, the lines with the latest first, and the message about a
negative input index if one was met. The last line added is the one for `node`. After such a
message the line numbers are not valid, and `serialise` returns the message instead of the lines.

-}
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


{-| Adds the lines of both operands to the state, and then the line for `op` applied to them.
-}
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


{-| Adds one line to the state.
-}
push : String -> ( Int, List String, Maybe String ) -> ( Int, List String, Maybe String )
push line ( n, lines, bad ) =
    ( n + 1, line :: lines, bad )


{-| Returns the number of the line added last.
-}
lastIndex : ( Int, List String, Maybe String ) -> Int
lastIndex ( n, _, _ ) =
    n - 1


{-| Converts a failure of the kernel, a kind and a message, to an `Error`.
-}
toError : ( Int, String ) -> Error
toError ( kind, msg ) =
    case kind of
        0 ->
            MaxUnavailable msg

        1 ->
            Refused msg

        _ ->
            Failed msg


{-| Runs the operations in `ops`, written as `serialise` writes them, on `inputs`. Fails with a number
for the kind of failure, which `toError` reads, and a message.
-}
kernelRun : String -> List Tensor -> Task ( Int, String ) Tensor
kernelRun ops inputs =
    Eco.Kernel.TensorMax.run ops inputs
