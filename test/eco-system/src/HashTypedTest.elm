module HashTypedTest exposing (main)

{-| The value hash of a tuple or record is computed by the compiler's typed hash: an `eco.hash.mix` chain
over its fields, nested tuples and records unrolled, and every other field (a list, a custom type in
any representation, unit) handed to the walker resumed from the chain's state (`eco.hash.walk`,
plans/seq-data-structures-performance.md D2). It must give the number the runtime walker gives for
the same value, bounds included: `viaKernel` reads the stored hash of `Hash.hashed x`, which the kernel
computes with the walker (`TestHash.hash` reads a hash as `SeqSet` computes it, inline at a known type). `nested` mixes lists, tagged and nullary constructors, Maybe of a record and
records in tuples; `bounds` nests tuples past depth 16 and puts a 300-element list (which uses up the
walker's 256 items) before fields that must then be skipped; `hashed` hashes `Hash.Hashed` values on
their own and as fields, read inline from the object's stored hash (eco.hash and eco.hash.mix of kind
`hashed`), its last check a negative control. Every comparison must be `True`. On JavaScript both sides
are the JavaScript kernel.

-}

-- CHECK: tuples: [True,True,True,True,True,True]
-- CHECK: records: [True,True,True,True]
-- CHECK: built: [True,True]
-- CHECK: nested: [True,True,True,True,True,True,True]
-- CHECK: bounds: [True,True,True,True]
-- CHECK: hashed: [True,True,True,True,True]

import Hash exposing (hashed)
import System
import Task
import TestHash


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report ()))


type Shape
    = Circle Float
    | Square Int
    | Empty
    | Named String Shape


type alias Inner =
    { label : String, shape : Shape, tags : List String }


deep : Int -> b -> ( Int, b )
deep n t =
    ( n, t )


{-| The runtime walker's hash of `x`: the stored hash of a `Hashed` the kernel builds (`x` is a variable
here, so `hashed` is the kernel call, which walks it).
-}
viaKernel : a -> Int
viaKernel x =
    TestHash.hash (hashed x)


report : () -> ()
report () =
    let
        negZero =
            -0.0

        _ =
            Debug.log "hashed"
                [ TestHash.hash (hashed [ 1, 2, 3 ]) == viaKernel (hashed [ 1, 2, 3 ])
                , TestHash.hash ( hashed "k", 1 ) == viaKernel ( hashed "k", 1 )
                , TestHash.hash { k = hashed (Just 2.5), n = 3 } == viaKernel { k = hashed (Just 2.5), n = 3 }
                , TestHash.hash ( 1, ( hashed [ 'a' ], hashed () ) ) == viaKernel ( 1, ( hashed [ 'a' ], hashed () ) )
                , TestHash.hash ( hashed 1, 1 ) /= TestHash.hash ( hashed 2, 1 )
                ]

        _ =
            Debug.log "tuples"
                [ TestHash.hash ( 1, 2 ) == viaKernel ( 1, 2 )
                , TestHash.hash ( -7, "seven" ) == viaKernel ( -7, "seven" )
                , TestHash.hash ( 2.5, 'x', True ) == viaKernel ( 2.5, 'x', True )
                , TestHash.hash ( negZero, "" ) == viaKernel ( 0.0, "" )
                , TestHash.hash ( "a", String.repeat 5000 "b" ) == viaKernel ( "a", String.repeat 5000 "b" )
                , TestHash.hash ( False, 'z' ) == viaKernel ( False, 'z' )
                ]

        _ =
            Debug.log "records"
                [ TestHash.hash { a = 1, b = "two", c = True } == viaKernel { a = 1, b = "two", c = True }
                , TestHash.hash { x = 1.5, y = -2.5 } == viaKernel { x = 1.5, y = -2.5 }
                , TestHash.hash { name = "", code = 'q', count = 0 } == viaKernel { name = "", code = 'q', count = 0 }
                , TestHash.hash { only = 42 } == viaKernel { only = 42 }
                ]

        pairs =
            List.map (\i -> ( i, String.fromInt i )) (List.range 1 100)

        _ =
            Debug.log "built"
                [ List.all (\p -> TestHash.hash p == viaKernel p) pairs
                , List.all (\i -> TestHash.hash { k = i, s = String.fromInt i } == viaKernel { k = i, s = String.fromInt i }) (List.range 1 100)
                ]

        inner =
            { label = "in", shape = Named "n" (Circle 1.5), tags = [ "x", "y" ] }

        _ =
            Debug.log "nested"
                [ TestHash.hash ( [ 1, 2, 3 ], "list" ) == viaKernel ( [ 1, 2, 3 ], "list" )
                , TestHash.hash ( Square 4, Empty ) == viaKernel ( Square 4, Empty )
                , TestHash.hash { a = inner, b = ( 1, inner ) } == viaKernel { a = inner, b = ( 1, inner ) }
                , TestHash.hash ( Just inner, Nothing ) == viaKernel ( Just inner, Nothing )
                , TestHash.hash ( ( 1, ( 2.5, 'c' ) ), { r = ( "s", [ Circle 0.0 ] ) } ) == viaKernel ( ( 1, ( 2.5, 'c' ) ), { r = ( "s", [ Circle 0.0 ] ) } )
                , TestHash.hash ( (), [ () ] ) == viaKernel ( (), [ () ] )
                , List.all (\i -> TestHash.hash ( i, { s = Square i, l = List.range 0 i } ) == viaKernel ( i, { s = Square i, l = List.range 0 i } )) (List.range 0 40)
                ]

        tower =
            deep 1 (deep 2 (deep 3 (deep 4 (deep 5 (deep 6 (deep 7 (deep 8 (deep 9 (deep 10 (deep 11 (deep 12 (deep 13 (deep 14 (deep 15 (deep 16 (deep 17 ( 18, "bottom" )))))))))))))))))

        long =
            List.range 1 300

        _ =
            Debug.log "bounds"
                [ TestHash.hash tower == viaKernel tower
                , TestHash.hash { a = long, b = 7, c = ( 1, 2 ) } == viaKernel { a = long, b = 7, c = ( 1, 2 ) }
                , TestHash.hash ( long, { b = 7, c = "x" } ) == viaKernel ( long, { b = 7, c = "x" } )
                , TestHash.hash { a = List.range 1 255, b = 7, c = 8 } == viaKernel { a = List.range 1 255, b = 7, c = 8 }
                ]
    in
    ()
