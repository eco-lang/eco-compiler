module HashedIdentityTest exposing (main)

{-| Pins the native hashes of `Hash.Hashed` values, alone and as fields of tuples and records.
Compiled code reads the stored hash of a `Hashed` inline, and the runtime has code of its own for
it. If the two gave different numbers, a key with a `Hashed` in it could be missing from a
`SeqDict` that holds it.

HashedIdentityGenericTest is the same program with the inline code turned off, and must print the
same numbers. JavaScript has a hash of its own, so both files skip it.

-}

-- SKIP-JS: the JavaScript hash gives other numbers
-- CHECK: alone: [4050385010,3742212023,3448930348,2963535345]
-- CHECK: fields: [611092403,2044774761,3596694188,1482168284,4122524957,4164087311]
-- CHECK: value: 43
import Hash exposing (hashed, value)
import System
import Task
import TestHash


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report ()))


{-| Logs the hashes of `Hashed` values alone and as fields, and one value read back.
-}
report : () -> ()
report () =
    let
        _ =
            Debug.log "alone"
                [ TestHash.hash (hashed 42)
                , TestHash.hash (hashed "abc")
                , TestHash.hash (hashed [ 1, 2, 3 ])
                , TestHash.hash (hashed ( 1, "a" ))
                ]

        _ =
            Debug.log "fields"
                [ TestHash.hash ( hashed 1, 2 )
                , TestHash.hash ( 2, hashed 1 )
                , TestHash.hash { a = hashed "x", b = 'c' }
                , TestHash.hash ( 1, ( hashed [ 'a' ], hashed () ) )
                , TestHash.hash ( hashed ( hashed 1, 2 ), 3 )
                , TestHash.hash ( hashed 1, hashed 1, hashed 2 )
                ]

        _ =
            Debug.log "value" (value (hashed 42) + 1)
    in
    ()
