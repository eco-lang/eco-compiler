module Compiler.Type.Constrain.Erased.Module exposing (constrain, constrainWithWideInts)

{-| A type check that leads to erased code (`Compiler.Compile.typeCheck`) wants
the annotations of a module's top-level definitions, not the type of each
expression, so it can do without the record that reading those types back
requires. This module gives it the module's constraint without that record.

The constraint comes from the generator that the typed path uses too,
`Compiler.Type.Constrain.Typed.Module`, run with node recording off: no map from
expression and pattern ids to solver variables is kept, and no placeholder
variables are made for the expressions that have no variable of their own.

One kind of expression is still wanted. The type of an integer literal with a
`Can.WideInt` decides its value in JavaScript output, so `constrainWithWideInts`
also returns the solver variables of those literals.

@docs constrain, constrainWithWideInts

-}

import Compiler.IR.Canonical as Can
import Compiler.IR.Typed.TypeVars as Vars
import Compiler.Type.Constrain.Typed.Module as Typed
import Compiler.Type.State.IO exposing (IO)
import Compiler.Type.Type exposing (Constraint)


{-| Returns the constraint for a module with node recording off; see
`Compiler.Type.Constrain.Typed.Module.constrainErased`.
-}
constrain : Can.Module -> IO Constraint
constrain =
    Typed.constrainErased


{-| Returns the constraint as `constrain` does, with the node id and solver
variable of each integer literal with a `Can.WideInt`; see
`Compiler.Type.Constrain.Typed.Module.constrainErasedWithWideInts`.
-}
constrainWithWideInts : Can.Module -> IO ( Constraint, List ( Int, Vars.Variable ) )
constrainWithWideInts =
    Typed.constrainErasedWithWideInts
