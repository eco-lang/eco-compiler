module HashIdentityTest exposing (main)

{-| `TestHash.hash` of a corpus of values, called directly (a `TestHash.hash` passed as a function value calls
the kernel instead), with the hashes the compiler computes inline (`eco.hash` of an
Int, Float, Char or Bool, plans/seq-data-structures-performance.md D1). HashIdentityGenericTest.elm is
the same program run with ECO_HASH_INLINE=0, so that every hash comes from the runtime walker; the two
must print the same numbers. The numbers are native ones (JavaScript has its own hash), so both files
skip JavaScript.

-}

-- SKIP-JS: the JavaScript hash gives other numbers
-- SKIP-JVM: the values line pins hashes of the native default representation (tagged unions, nullable Maybe), which the JVM profile turns off
-- CHECK: ints: [1766246582,3422327743,2079506285,683080085,948621581,2379943564]
-- CHECK: floats: [1251439042,1251439042,593676089,2902364805,2409162822]
-- CHECK: chars: [2277228005,583401031,2642981514]
-- CHECK: bools: [311195553,601926293]
-- CHECK: strings: [92598572,1263390026,770305177,816104831]
-- CHECK: collide: [2998167067,2998167067,2998167067]
-- CHECK: values: [2963535345,866040821,3732251940,2612630852,2240964614]
import System
import Task
import TestHash


type Shape
    = Dot
    | Circle Float
    | Box { w : Int, h : Int }


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report ()))


report : () -> ()
report () =
    let
        _ =
            Debug.log "ints" ([ TestHash.hash (0), TestHash.hash (1), TestHash.hash (-1), TestHash.hash ((2 ^ 62 - 1) * 2 + 1), TestHash.hash (-((2 ^ 62 - 1) * 2 + 1)), TestHash.hash (123456789) ])

        _ =
            Debug.log "floats" ([ TestHash.hash (0.0), TestHash.hash (-0.0), TestHash.hash (1.5), TestHash.hash (1 / 0), TestHash.hash (-2.25e300) ])

        _ =
            Debug.log "chars" ([ TestHash.hash ('a'), TestHash.hash ('\u{0000}'), TestHash.hash ('\u{10FFFF}') ])

        _ =
            Debug.log "bools" ([ TestHash.hash (True), TestHash.hash (False) ])

        _ =
            Debug.log "strings" ([ TestHash.hash (""), TestHash.hash ("a"), TestHash.hash ("hello world"), TestHash.hash (String.repeat 5000 "xy") ])

        -- Three Strings with one raw CRC32C, so one String hash (built by solving the CRC's linear system:
        -- experiments/string-hash-lab/v4ref.py collide 8): SeqDictCollisionTest and SeqDictMapTest use them.
        _ =
            Debug.log "collide" [ TestHash.hash "collisio", TestHash.hash "klsygdlo", TestHash.hash "fskwtmhm" ]

        _ =
            Debug.log "values"
                [ TestHash.hash ( 1, "a" )
                , TestHash.hash { w = 1, h = 2 }
                , TestHash.hash [ Dot, Circle 2.5, Box { w = 3, h = 4 } ]
                , TestHash.hash (Just ( 1.5, 'c' ))
                , TestHash.hash [ [ 1, 2 ], [ 3 ] ]
                ]
    in
    ()
