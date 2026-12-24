module HashTypedTest exposing (main)

{-| Checks the hash of tuples and records, which natively has two implementations. Where the type
is known, compiled code hashes the fields one by one and leaves a list or a custom type to the
runtime. Elsewhere the runtime walks the whole value. If they gave different numbers, a value could
be missing from a `SeqDict` that holds it. On JavaScript both sides of each comparison are the same
kernel function.

Each comparison but the last of `hashed` is of `TestHash.hash` of a value with `viaKernel` of an
equal one.

  - `tuples`, `records` and `built` have fields of primitive types and Strings.
  - `nested` has lists, custom types, records and tuples inside one another.
  - `bounds` reaches the limits at which a hash stops: 16 levels of nesting, with a deeper tower of
    tuples, and 256 items, with a list of 255 or 300 elements before other fields.
  - `hashed` has `Hash.Hashed` values, alone and as fields. Its last check is that tuples of
    different `Hashed` hash differently.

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


{-| A recursive type with a constant and with Float, Int and String fields.
-}
type Shape
    = Circle Float
    | Square Int
    | Empty
    | Named String Shape


{-| A record with a String, a custom type and a list, used as a field of larger values.
-}
type alias Inner =
    { label : String, shape : Shape, tags : List String }


{-| Puts `t` one level deeper, in a tuple after `n`.
-}
deep : Int -> b -> ( Int, b )
deep n t =
    ( n, t )


{-| Returns the hash of `x` as the kernel computes it: the hash that `Hash.hashed` stores. For the
tuples, records and `Hashed` values given to it here, `Hash.hashed` is a kernel call.
-}
viaKernel : a -> Int
viaKernel x =
    TestHash.hash (hashed x)


{-| Logs what the `CHECK` lines compare.
-}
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
