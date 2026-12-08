module ErasedWrapperTaskTest exposing (main)

{-| `Task.map MyVar` where `MyVar a` is an erased wrapper over Int with a phantom
type variable, the shape of the compiler's `Utils.Main.newMVar`
(plans/primitive-boxing-elimination.md step 3). `Task.map`'s continuation calls
`Task.succeed (MyVar a)`, whose argument is an Int after `EraseWrappers`; the
call must select `Elm_Kernel_Scheduler_succeed_Int` and box nothing. (The
substitution engine kept the boxed root here; its unit test is
compiler/tests/Compiler/GenerateMlir/KernelVariantSelectionTest.elm. This test
runs under the solver engine.)

-}

-- BOXES: 0
-- CHECK: got: "12"
-- CHECK-MLIR: Elm_Kernel_Scheduler_succeed_Int

import Task exposing (Task)


type MyVar a
    = MyVar Int


newEmpty : Int -> Task Never (MyVar a)
newEmpty n =
    Task.succeed n |> Task.map MyVar


asString : Int -> Task Never (MyVar String)
asString =
    newEmpty


asFloat : Int -> Task Never (MyVar Float)
asFloat =
    newEmpty


type Msg
    = GotS (MyVar String)
    | GotF (MyVar Float)


{-| A record, so that the model itself is never a primitive (an Int model is boxed by the platform until steps
5 and 6a).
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
