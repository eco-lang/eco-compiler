module ErasedWrapperTaskTest exposing (main)

{-| `Task.map` with the constructor of `type MyVar a = MyVar Int`, whose type variable is not used
in the value, delivers the wrapped Int at two different types.

The program performs one task of a `MyVar String` holding 5 and one of a `MyVar Float` holding 7,
and logs the total when it reaches 12.


## eco

`MyVar n` is represented as the Int `n`. `Task.map` passes it to `Task.succeed`, whose kernel
function takes a value of any type and has a variant for a raw Int. The CHECK-MLIR line asserts that
this variant, `Elm_Kernel_Scheduler_succeed_Int`, is used, and the BOXES line that no Int, Float or
Char is boxed. The compiler itself has this shape in `Utils.Main.newEmptyMVar`, which maps a
function that builds an `MVar a`, a wrapper around an Int, over a task.

The test runs with the default monomorphization engine, the solver.
`compiler/tests/Compiler/GenerateMlir/KernelVariantSelectionTest.elm` checks the choice of a
variant for such a wrapper with both engines.

-}

-- BOXES: 0
-- CHECK: got: "12"
-- CHECK-MLIR: Elm_Kernel_Scheduler_succeed_Int

import Task exposing (Task)


{-| A wrapper around an Int. The type variable `a` appears in no field.
-}
type MyVar a
    = MyVar Int


{-| Returns a task that succeeds with `n` wrapped, at any type for `a`.
-}
newEmpty : Int -> Task Never (MyVar a)
newEmpty n =
    Task.succeed n |> Task.map MyVar


{-| Is `newEmpty` at `MyVar String`.
-}
asString : Int -> Task Never (MyVar String)
asString =
    newEmpty


{-| Is `newEmpty` at `MyVar Float`.
-}
asFloat : Int -> Task Never (MyVar Float)
asFloat =
    newEmpty


{-| The result of one of the two tasks.
-}
type Msg
    = GotS (MyVar String)
    | GotF (MyVar Float)


{-| The sum of the values received. It is a record so that the model itself is not an Int.
-}
type alias Model =
    { total : Int }


main : Program () Model Msg
main =
    Platform.worker
        { init = \_ -> ( { total = 0 }, Cmd.batch [ Task.perform GotS (asString 5), Task.perform GotF (asFloat 7) ] )
        , update =
            \msg model ->
                let
                    next =
                        case msg of
                            GotS (MyVar n) ->
                                model.total + n

                            GotF (MyVar n) ->
                                model.total + n

                    _ =
                        if next == 12 then
                            Debug.log "got" (String.fromInt next)

                        else
                            ""
                in
                ( { total = next }, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
