module SeqDictRandomizedTest exposing (main)

{-| Faults in a hash trie can depend on a particular sequence of operations that nobody thinks to
write down. `SeqDictModel` applies 3,000 pseudo-random inserts and removes, with keys of several
kinds, to a SeqDict and to a plain list of pairs, and compares the two: the lookup of the key in
hand and the size after each step, and the order and every lookup at the end. It also makes some
fixed checks of SeqDict and SeqSet, `==` among them. The program logs `PASS`, or the names of the
checks that failed.

The pseudo-random SeqDict is compared through `toList` and never by `==`, so
`ECO_SEQDICT_VALIDATE=1`, which makes the native `==` check the structure of its operands, does not
cover it.


## eco

`==` on two SeqDicts compares their entries in insertion order (`seqDictEq` in
elm-kernel/src/core/Utils.cpp natively, and on JavaScript the kernel override
compiler/kernel-overrides/SeqDictEquality.js): removing an entry leaves a hole in a SeqDict's
insertion-order Array, so two SeqDicts with the same entries can differ structurally.

-}

-- ENV: ECO_SEQDICT_VALIDATE=1
-- CHECK: SeqDictRandomized: "PASS"

import SeqDictModel
import System
import Task


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report ()))


{-| Runs the model, with the checks of `==`, and logs the outcome.
-}
report : () -> ()
report () =
    let
        _ =
            case SeqDictModel.run { contentEquality = True } of
                [] ->
                    Debug.log "SeqDictRandomized" "PASS"

                errors ->
                    Debug.log "SeqDictRandomized" (String.join "\n" errors)
    in
    ()
