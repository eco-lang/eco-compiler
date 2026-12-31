module Compiler.Monomorphize.Solver.ProgramHash exposing (Facts, hash)

{-| After the solver's work loop a build goes on from two things: the records of
the live specializations (_specs_), which the state file holds
(`Compiler.Monomorphize.Solver.SpecState`), and a few facts of the program that no
record covers. This module hashes the second. When both are those of an earlier
build that succeeded, all that follows would do the same again, and the build can
take the output of that build (`Compiler.Pipeline.KeptOutput`).

The steps after the loop read of the program:

  - the declarations of the custom types and the imports of each module
    (`TypeEnv.GlobalTypeEnv`), for the constructor shapes, the representation of
    types and the module that a spec's code belongs to;
  - which globals are other names of a kernel function, and with which arity
    (`DefFacts.Settled.header`, which has the entry module too);
  - of a global that a lambda-set member names, or that a lambda named by one is in:
    its declared type, its declared arity, whether it has a node, whether it is a
    constructor under another name, and the place and the free locals of each lambda
    in it. The names of specs are written with these
    (`Compiler.Monomorphize.Solver.MemberNames`), and so are the facts about members
    (`Mono.MemberOrigin`, `Mono.LambdaFacts`).

The same is read of the global of a live spec, but that is in the spec's record: a
record holds only while the hash of the global's definition does (`ReadSet`). A member
can name a global without a live spec, which no record covers. So for every global that
is named, the hashes of its definition go in, which cover its body, its annotation and
what its body reads of others (`DefFacts`).

A definition that no record names is not covered. That is the point: a function that
nothing uses can be added or changed and the hash stays.

@docs Facts, hash

-}

import Bytes.Encode as BE
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Compiler.Monomorphize.Solver.DefFacts as DefFacts
import Dict exposing (Dict)
import Eco.Hash


{-| What is hashed. `named` has the names (`BodyHash.globalName`) of the globals that
the records name in a lambda-set member, `definitions` the settled definitions of the
program, and `isConstructor` tells whether a global is a constructor, be it through links
and aliases.
-}
type alias Facts =
    { typeEnv : TypeEnv.GlobalTypeEnv
    , named : Dict String ()
    , definitions : DefFacts.Settled
    , isConstructor : TOpt.Global -> Bool
    }


{-| Returns the 128-bit hash of the facts, as 32 hex digits.
-}
hash : Facts -> String
hash facts =
    let
        found : Dict String String
        found =
            DefFacts.linesOf facts.named facts.isConstructor facts.definitions

        -- A name that no module defines gets a line too, so that defining it changes the hash.
        lines : List String
        lines =
            Dict.foldr (\name _ acc -> (name ++ " " ++ Maybe.withDefault "none" (Dict.get name found)) :: acc) [] facts.named
    in
    String.join "\n"
        ("program"
            :: facts.definitions.header
            :: Eco.Hash.bytes128 (BE.encode (TypeEnv.globalTypeEnvEncoder facts.typeEnv))
            :: lines
        )
        |> BE.string
        |> BE.encode
        |> Eco.Hash.bytes128
