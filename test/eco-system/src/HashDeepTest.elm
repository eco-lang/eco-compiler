module HashDeepTest exposing (main)

{-| Checks the hash of large values and of containers with a `Hashed` inside.

  - `big`: two equal lists of 100,000 elements have the same hash, and so do two equal chains
    nested 100,000 deep. Neither may overflow the stack.
  - `nested`: a `Hashed` in a tuple counts as its stored hash. Tuples of equal `Hashed` have the
    same hash, a tuple of a `Hashed` hashes differently from the tuple of its plain value, and
    tuples of different `Hashed` hash differently.

-}

-- CHECK: big: [True,True]
-- CHECK: nested: [True,True,True]

import Hash exposing (hashed)
import System
import Task
import TestHash


{-| A list of Ints as an ordinary custom type, nested as deep as it is long.
-}
type Chain
    = End
    | Link Int Chain


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report ()))


{-| Builds a chain of `n` links.
-}
chain : Int -> Chain
chain n =
    List.foldl Link End (List.range 1 n)


{-| Logs what the `CHECK` lines compare.
-}
report : () -> ()
report () =
    let
        long1 =
            List.range 1 300

        long2 =
            0 :: List.range 2 300

        _ =
            Debug.log "big"
                [ TestHash.sameHash (List.range 1 100000) (List.range 1 100000)
                , TestHash.sameHash (chain 100000) (chain 100000)
                ]

        _ =
            Debug.log "nested"
                [ TestHash.hash ( hashed long1, 1 ) == TestHash.hash ( hashed (List.range 1 300), 1 )
                , TestHash.hash ( hashed long1, 1 ) /= TestHash.hash ( long1, 1 )
                , TestHash.hash ( hashed long1, 1 ) /= TestHash.hash ( hashed long2, 1 )
                ]
    in
    ()
