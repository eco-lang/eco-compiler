module Compiler.GenerateJs.KernelOverride exposing (marker, section)

{-| A program compiled to JavaScript includes the kernel code of the packages it uses, the
JavaScript those packages are partly written in. Some of that code does not do what eco needs. This
module writes eco's corrections into the output, so that the packages themselves stay as published.

A _kernel override_ is a piece of JavaScript that changes a kernel function by assigning a new value
to its name, or adds a definition a kernel lacks. The overrides are files in
`compiler/kernel-overrides`, and `Compiler.GenerateJs.KernelOverride.Files` holds their text.

`Compiler.GenerateJs.Generate` puts the section written here after the kernel code and before the
Elm code. An override can therefore refer to the function it replaces, and the Elm code that follows
sees the replacement. The output runs in strict mode, so an override that assigns a name nothing
defines throws when the program loads.

@docs marker, section

-}

import Compiler.GenerateJs.KernelOverride.Files as Files


{-| The comment line that opens the override section, with its line break.

It must equal `MARKER` in `compiler/scripts/kernel-overrides-lib.js`. The script
`compiler/scripts/apply-overrides.js`, which adds the overrides to JavaScript built by the stock Elm
compiler, writes that line and refuses an output that already has it.

-}
marker : String
marker =
    "// KERNEL OVERRIDES (compiler/kernel-overrides)\n"


{-| Returns the override section: a line break, `marker`, and the texts of the overrides whose
required kernel modules all satisfy `isPresent`, in the order given. It is the empty string when no
override qualifies.

`isPresent` is asked about a kernel module by its prefix and home, such as ( "Elm", "Bytes" ).

-}
section : (( String, String ) -> Bool) -> List Files.KernelOverride -> String
section isPresent overrides =
    case List.filter (\o -> List.all isPresent o.requires) overrides of
        [] ->
            ""

        chosen ->
            "\n" ++ marker ++ String.concat (List.map .text chosen)
