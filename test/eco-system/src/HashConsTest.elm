module HashConsTest exposing (main)

{-| Checks hash-consing, which keeps one copy of each distinct value, with `HashedSet.intern` on a
recursive type whose parts are `Hashed`. A wrong hash or a wrong `==` on `Hashed` parts could leave
duplicates in the table, or merge types that differ. The hash of a type is made from the stored
hashes of its parts.

A thousand small types are built bottom-up twice through one table.

  - `distinct`: after each build the table has as many entries as there are distinct types, counted
    independently on `PTy`.
  - `rebuilt`: the second build gives types equal to those of the first.
  - `shapes`: the types built are the intended ones, and two equal types built separately have the
    same hash.

-}

-- CHECK: distinct: True
-- CHECK: rebuilt: True
-- CHECK: shapes: [True,True]

import Hash exposing (Hashed, hashed, value)
import HashedSet exposing (HashedSet)
import SeqSet
import System
import Task
import TestHash


{-| A type expression whose parts are `Hashed`, the values that are interned.
-}
type Ty
    = TInt
    | TBool
    | TList (Hashed Ty)
    | TFun (Hashed Ty) (Hashed Ty)


{-| The same type expressions without `Hashed`, to count the distinct ones independently.
-}
type PTy
    = PInt
    | PBool
    | PList PTy
    | PFun PTy PTy


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report ()))


{-| Returns the copy of `ty` that the table keeps, and the table with `ty` in it.
-}
intern : Ty -> HashedSet Ty -> ( Hashed Ty, HashedSet Ty )
intern ty table =
    HashedSet.intern (hashed ty) table


{-| Builds type number `i` out of types with smaller numbers, interning it and each of its parts.
-}
build : Int -> HashedSet Ty -> ( Hashed Ty, HashedSet Ty )
build i table =
    case modBy 4 i of
        0 ->
            intern TInt table

        1 ->
            intern TBool table

        2 ->
            let
                ( e, t1 ) =
                    build (i // 3) table
            in
            intern (TList e) t1

        _ ->
            let
                ( a, t1 ) =
                    build (i // 2) table

                ( b, t2 ) =
                    build (i // 5) t1
            in
            intern (TFun a b) t2


{-| Builds type number `i` as `build` does, without `Hashed` or a table.
-}
plain : Int -> PTy
plain i =
    case modBy 4 i of
        0 ->
            PInt

        1 ->
            PBool

        2 ->
            PList (plain (i // 3))

        _ ->
            PFun (plain (i // 2)) (plain (i // 5))


{-| Returns the type without its `Hashed`.
-}
toPlain : Ty -> PTy
toPlain ty =
    case ty of
        TInt ->
            PInt

        TBool ->
            PBool

        TList e ->
            PList (toPlain (value e))

        TFun a b ->
            PFun (toPlain (value a)) (toPlain (value b))


{-| Returns every subterm of a type, itself included, with repeats.
-}
subterms : PTy -> List PTy
subterms ty =
    ty
        :: (case ty of
                PList e ->
                    subterms e

                PFun a b ->
                    subterms a ++ subterms b

                _ ->
                    []
           )


{-| Builds types 1 to 1000 through `table`, and returns them last first with the table.
-}
buildAll : HashedSet Ty -> ( List (Hashed Ty), HashedSet Ty )
buildAll table =
    List.foldl
        (\i ( acc, t ) ->
            let
                ( ty, t1 ) =
                    build i t
            in
            ( ty :: acc, t1 )
        )
        ( [], table )
        (List.range 1 1000)


{-| Logs what the `CHECK` lines compare.
-}
report : () -> ()
report () =
    let
        ( first, table1 ) =
            buildAll HashedSet.empty

        ( second, table2 ) =
            buildAll table1

        distinct =
            SeqSet.size (SeqSet.fromList (List.concatMap (\i -> subterms (plain i)) (List.range 1 1000)))

        _ =
            Debug.log "distinct" (HashedSet.size table1 == distinct && HashedSet.size table2 == distinct)

        _ =
            Debug.log "rebuilt" (first == second)

        _ =
            Debug.log "shapes"
                [ List.map (value >> toPlain) first == List.reverse (List.map plain (List.range 1 1000))
                , TestHash.hash (TList (hashed TInt)) == TestHash.hash (TList (hashed TInt))
                ]
    in
    ()
