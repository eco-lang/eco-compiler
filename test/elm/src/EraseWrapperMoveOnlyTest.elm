module EraseWrapperMoveOnlyTest exposing (main)

{-| A wrapper, a type with one constructor of one field, can be held as the bare field. The tests
check that this still happens when the wrapper is stored in an `Array` or a list, and that `==`,
`Debug.log` and the `Array` functions still see the wrapper's values.

elm/core reaches such values through kernel aliases such as `Elm.JsArray.push`, whose shared
specialization has a type variable for the element. A type variable normally keeps a wrapper from
being erased, but these kernels never look inside the element, so it does not here. `P` is erased
to an `Int` and `Q` to a `Float`, and the `CHECK-MLIR-NOT` lines check that the MLIR builds neither
constructor.

  - `P Int`: an `Array P` built with `push`, read with `get`, changed with `set`, summed with
    `foldl`, mapped, and appended.
  - `R Int`: an `Array R` sliced.
  - `Q Float`: a list of `Q` joined with `++`, compared and printed.
  - `Box { n : Int }`: an `Array Box` mapped, and a `Box` compared.

`R` is a type of its own because slicing `P` would keep `P` a heap value: `Array.slice` reaches
elm/core's `sliceLeft`, whose let-bound `helper` keeps a type variable that nothing fixes and
receives the elements as a call argument. No check says how `R` is held.

-}

-- CHECK: got: Just (P 2)
-- CHECK: set: [P 1,P 20,P 3]
-- CHECK: sum: 6
-- CHECK: mapped: [P 10,P 20,P 30]
-- CHECK: sliced: [R 2,R 3]
-- CHECK: appended: 6
-- CHECK: qs: [Q 1.5,Q 2.5,Q 3.5]
-- CHECK: qsEq: True
-- CHECK: boxes: [Box { n = 2 },Box { n = 4 }]
-- CHECK: boxEq: True
-- CHECK-MLIR-NOT: constructor = "P"
-- CHECK-MLIR-NOT: constructor = "Q"

import Array exposing (Array)
import Html exposing (text)


{-| The wrapper of an `Int` that must be erased although it is stored in an `Array`.
-}
type P
    = P Int


{-| The wrapper of a `Float` that must be erased although it is stored in a list.
-}
type Q
    = Q Float


{-| The wrapper used only with `Array.slice`, kept apart from `P`.
-}
type R
    = R Int


{-| A wrapper whose field is a record.
-}
type Box
    = Box { n : Int }


{-| Returns the number inside a `P`.
-}
unP : P -> Int
unP (P x) =
    x


main =
    let
        ps : Array P
        ps =
            Array.empty |> Array.push (P 1) |> Array.push (P 2) |> Array.push (P 3)

        _ =
            Debug.log "got" (Array.get 1 ps)

        _ =
            Debug.log "set" (Array.toList (Array.set 1 (P 20) ps))

        _ =
            Debug.log "sum" (Array.foldl (\p acc -> unP p + acc) 0 ps)

        _ =
            Debug.log "mapped" (Array.toList (Array.map (\p -> P (unP p * 10)) ps))

        _ =
            Debug.log "sliced" (Array.toList (Array.slice 1 3 (Array.fromList [ R 1, R 2, R 3 ])))

        _ =
            Debug.log "appended" (Array.length (Array.append ps ps))

        qs =
            [ Q 1.5 ] ++ [ Q 2.5, Q 3.5 ]

        _ =
            Debug.log "qs" qs

        _ =
            Debug.log "qsEq" (qs == [ Q 1.5, Q 2.5, Q 3.5 ])

        boxes =
            Array.fromList [ Box { n = 1 }, Box { n = 2 } ]
                |> Array.map (\(Box r) -> Box { n = r.n * 2 })

        _ =
            Debug.log "boxes" (Array.toList boxes)

        _ =
            Debug.log "boxEq" (Array.get 0 boxes == Just (Box { n = 2 }))
    in
    text "done"
