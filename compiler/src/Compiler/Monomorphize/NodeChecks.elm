module Compiler.Monomorphize.NodeChecks exposing (concern)

{-| Every build runs some checks over all nodes of the monomorphizer's graph (`Builder.Generate.monoChecks`):
the stage arity limit (`Compiler.Monomorphize.ValidateLimits`), the types of `Dynamic`
(`Compiler.Monomorphize.DynamicTypes`), which also rewrites a node, and the kernel functions and effect
managers that the compiler does not know (`Compiler.MonoOpt.KernelVisible.unknownNative`). A build that takes
a node from the state file and reads it only when a pass asks for it must not need the node for these checks.

So the state file says of each record whether one of the checks concerns its node (`concern`), and a node
that a check concerns is read at once (`Compiler.Monomorphize.Solver.SpecState.installReached`). About any
other node the checks have nothing to say and nothing to change, whatever the rest of the program is.

A check that is added to those of every build and reads nodes must be added here, with what it looks for
in a node, and the format version of the state file must go up, or a build that takes nodes from the state
file skips the check for them without a word.

The check of the port types reads no node (`Compiler.Monomorphize.PortTypes`).

@docs concern

-}

import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.MonoOpt.KernelVisible as KernelVisible
import Compiler.Monomorphize.DynamicTypes as DynamicTypes
import Compiler.Monomorphize.ValidateLimits as ValidateLimits


{-| Tells whether one of the checks of every build has something to say about `node`, or changes it: it has a
closure over the stage arity limit, it refers to the Dynamic kernel `from` or `witnessFor`, or it uses a
kernel function or is the leaf of an effect manager that the compiler's tables do not list.

The answer depends on the node alone, and on nothing in it that a step between the work loop and the checks
changes: those steps change types and the numbers of specializations, not which closures and kernel
functions a node has.

-}
concern : Mono.MonoNode -> Bool
concern node =
    not (List.isEmpty (KernelVisible.unknownNative node))
        || (case bodyOf node of
                Just expr ->
                    Traverse.foldExpr (\e found -> found || ValidateLimits.isOverLimit e || DynamicTypes.namesTyped e) False expr

                Nothing ->
                    False
           )


{-| Returns the expression a node holds, or `Nothing` for a node kind that holds none.
-}
bodyOf : Mono.MonoNode -> Maybe Mono.MonoExpr
bodyOf node =
    case node of
        Mono.MonoDefine expr _ ->
            Just expr

        Mono.MonoTailFunc _ expr _ ->
            Just expr

        Mono.MonoPortIncoming expr _ ->
            Just expr

        Mono.MonoPortOutgoing expr _ ->
            Just expr

        _ ->
            Nothing
