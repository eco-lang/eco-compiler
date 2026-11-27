module HashedIdentityTest exposing (main)

{-| `TestHash.hash` of `Hash.Hashed` values, on their own and as tuple and record fields,
with the stored hash read inline (plans/hashed-values-and-hash-consing.md F4: `eco.hash` and
`eco.hash.mix` of kind `hashed`). HashedIdentityGenericTest.elm is the same program run with
ECO_HASH_INLINE=0, so that every `Hashed` is hashed by the runtime walker (`eco_hash_value`,
`eco_hash_walk`); the two must print the same numbers. The numbers are native ones (JavaScript has its
own hash), so both files skip JavaScript.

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
