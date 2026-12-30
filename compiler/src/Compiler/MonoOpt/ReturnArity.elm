module Compiler.MonoOpt.ReturnArity exposing (collectStageArities)

{-| How a function value can be applied depends on how its type groups the
arguments, and this module reads that grouping off the type as a list.

A function type is a chain of `MFunction` stages, each taking one or more
arguments at once, as `Compiler.IR.Mono` describes. The _stage arity_ of a
stage is how many arguments it takes, and the list of stage arities, outermost
first, is what that module calls the type's segmentation. It shows where the
arguments of one stage end and those of the next begin.

@docs collectStageArities

-}

import Compiler.IR.Mono as Mono
import Hash


{-| Returns the stage arities of `monoType`, outermost stage first, or `[]` when
it is not a function type.

The type's stages are read as they stand, without regrouping. So
`MFunction _ [ a, b ] (MFunction _ [ c ] r)` gives `[ 2, 1 ]` when `r` is not a
function type, and the Elm type `Int -> Int -> Int` gives `[ 1, 1 ]` as two
stages of one argument but `[ 2 ]` as one stage of two.

-}
collectStageArities : Mono.MonoType -> List Int
collectStageArities monoType =
    case monoType of
        Mono.MFunction _ paramTypes resultType ->
            List.length paramTypes :: collectStageArities (Hash.value resultType)

        _ ->
            []
