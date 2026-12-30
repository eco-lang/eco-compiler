module ListFusedCallbackOrderTest exposing (main)

{-| Where one list function feeds the next, an optimized build may join the two into one loop. Each callback
must still see its elements in eco's order: first to last in `List.map` and `List.filter`, whatever comes after
them. Stock Elm starts from the last element on lists this short.

In each case only one of the callbacks logs, so the lines do not depend on whether the two were joined. The
lists come from `List.range`, because a list that is written out takes another path.

-}

-- CHECK: filterMap: 2
-- CHECK-NEXT: filterMap: 3
-- CHECK-NEXT: filterMap: 4
-- CHECK: r1: [20,30,40]
-- CHECK: filterThenMap: 1
-- CHECK-NEXT: filterThenMap: 2
-- CHECK-NEXT: filterThenMap: 3
-- CHECK-NEXT: filterThenMap: 4
-- CHECK: r2: [20,30,40]
-- CHECK: mapFilter: 1
-- CHECK-NEXT: mapFilter: 2
-- CHECK-NEXT: mapFilter: 3
-- CHECK-NEXT: mapFilter: 4
-- CHECK: r3: [20,30,40]
-- CHECK: mapAppend: 1
-- CHECK-NEXT: mapAppend: 2
-- CHECK-NEXT: mapAppend: 3
-- CHECK-NEXT: mapAppend: 4
-- CHECK: r4: [10,20,30,40,99]
-- CHECK: mapConcat: 1
-- CHECK-NEXT: mapConcat: 2
-- CHECK-NEXT: mapConcat: 3
-- CHECK-NEXT: mapConcat: 4
-- CHECK: r5: [1,1,2,2,3,3,4,4]
-- CHECK: mapFoldr: 1
-- CHECK-NEXT: mapFoldr: 2
-- CHECK-NEXT: mapFoldr: 3
-- CHECK-NEXT: mapFoldr: 4
-- CHECK: r6: "10,20,30,40,"
-- CHECK: reverseMap: 4
-- CHECK-NEXT: reverseMap: 3
-- CHECK-NEXT: reverseMap: 2
-- CHECK-NEXT: reverseMap: 1
-- CHECK: r7: [40,30,20,10]
-- CHECK: reverseAny: 4
-- CHECK-NEXT: reverseAny: 3
-- CHECK-NEXT: reverseAny: 2
-- CHECK: r8: True
-- CHECK: mapFoldl: 1
-- CHECK-NEXT: mapFoldl: 2
-- CHECK-NEXT: mapFoldl: 3
-- CHECK-NEXT: mapFoldl: 4
-- CHECK: r9: 100

import Html exposing (text)


main : Html.Html msg
main =
    let
        xs =
            List.range 1 4

        _ =
            Debug.log "r1" (List.map (\x -> Debug.log "filterMap" x * 10) (List.filter (\x -> x > 1) xs))

        _ =
            Debug.log "r2" (List.map (\x -> x * 10) (List.filter (\x -> Debug.log "filterThenMap" x > 1) xs))

        _ =
            Debug.log "r3" (List.filter (\x -> x > 10) (List.map (\x -> Debug.log "mapFilter" x * 10) xs))

        _ =
            Debug.log "r4" (List.map (\x -> Debug.log "mapAppend" x * 10) xs ++ [ 99 ])

        _ =
            Debug.log "r5" (List.concat (List.map (\x -> List.repeat 2 (Debug.log "mapConcat" x)) xs))

        _ =
            Debug.log "r6"
                (List.foldr (\s acc -> s ++ "," ++ acc) "" (List.map (\x -> String.fromInt (Debug.log "mapFoldr" x * 10)) xs))

        _ =
            Debug.log "r7" (List.map (\x -> Debug.log "reverseMap" x * 10) (List.reverse xs))

        _ =
            Debug.log "r8" (List.any (\x -> Debug.log "reverseAny" x == 2) (List.reverse xs))

        _ =
            Debug.log "r9" (List.foldl (+) 0 (List.map (\x -> Debug.log "mapFoldl" x * 10) xs))
    in
    text "done"
