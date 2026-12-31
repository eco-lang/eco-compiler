module Compiler.MonoOpt.LambdaHome exposing (Keys, Verdict(..), Held, heldBy, moreCautious, standard)

{-| What `Compiler.MonoOpt.LambdaHomeRun` needs of one node to give the lambdas of a program their homes, and has the
explanation of: which lambdas the node holds, and how each of them gets its home (`heldBy`). `standard` makes the
specialization that is for a lambda alone.

@docs Keys, Verdict, Held, heldBy, moreCautious, standard

-}

import Compiler.Core.Name exposing (Name)
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.Monomorphize.LambdaFacts as LambdaFacts
import Set exposing (Set)


{-| What the keys of the lambda members say (`Compiler.IR.Mono.LambdaFacts`). `signatures` has the captured values
whose lambda sets a member's key has, and `complete` has the members whose key says all that the lambda's code
depends on. `homeTypes` has what is not fixed in the type of a specialization, and is absent when all is.
-}
type alias Keys =
    { homeTypes : Reads.SpecTable Mono.HomeType
    , signatures : Reads.MemberTable (List Name)
    , complete : Reads.MemberTable ()
    }


{-| How a lambda gets its home, as the docstring of `Compiler.MonoOpt.LambdaHomeRun` describes.
-}
type Verdict
    = Proven
    | Standard
    | Without


{-| A lambda with a member that a node holds, with its closure and how it gets its home by what this node says.
-}
type alias Held =
    { member : Int
    , verdict : Verdict
    , info : Mono.ClosureInfo
    , body : Mono.MonoExpr
    , tipe : Mono.MonoType
    }


{-| Returns the lambdas that the node of `specId` holds, each member once with its first closure. Nothing may have been inlined into
the node yet.

A member with two closures in the node is without a home.

-}
heldBy : Keys -> Mono.SpecId -> Mono.MonoNode -> Reads.Noted (List Held)
heldBy keys specId node =
    case LambdaFacts.bodyOf node of
        Just ( params, expr ) ->
            Traverse.foldExprAccFirst (addClosure keys specId params) (Reads.known []) expr
                |> Reads.map List.reverse

        Nothing ->
            Reads.known []


{-| Adds the expression to the lambdas, the last one first, when it is a closure with a member. `params` are the names
of the node's parameters.
-}
addClosure : Keys -> Mono.SpecId -> List Name -> Reads.Noted (List Held) -> Mono.MonoExpr -> Reads.Noted (List Held)
addClosure keys specId params acc expr =
    case expr of
        Mono.MonoClosure info body tipe ->
            case info.lssMember of
                Just member ->
                    let
                        verdict : Reads.Noted Verdict
                        verdict =
                            case isProven keys specId params member of
                                Reads.Known () ->
                                    Reads.known Proven

                                Reads.Absent ->
                                    case Reads.ofMember member keys.complete of
                                        Reads.Known () ->
                                            Reads.known Standard

                                        Reads.Absent ->
                                            Reads.known Without

                                        Reads.NotLoaded miss ->
                                            Reads.withMiss miss (Reads.known Without)

                                Reads.NotLoaded miss ->
                                    Reads.withMiss miss (Reads.known Without)

                        add : List Held -> Reads.Notes -> Reads.Noted (List Held)
                        add held notes =
                            if List.any (\other -> other.member == member) held then
                                List.map
                                    (\other ->
                                        if other.member == member then
                                            { other | verdict = Without }

                                        else
                                            other
                                    )
                                    held
                                    |> Reads.noted notes

                            else
                                verdict
                                    |> Reads.andNotes notes
                                        (\ofMember after ->
                                            Reads.noted after ({ member = member, verdict = ofMember, info = info, body = body, tipe = tipe } :: held)
                                        )
                    in
                    Reads.andNotes Reads.noNotes add acc

                Nothing ->
                    acc

        _ ->
            acc


{-| Returns the verdict for a lambda that has these two.
-}
moreCautious : Verdict -> Verdict -> Verdict
moreCautious a b =
    case ( a, b ) of
        ( Proven, _ ) ->
            b

        ( _, Proven ) ->
            a

        ( Standard, _ ) ->
            b

        ( Without, _ ) ->
            Without


{-| Tells whether `specId` is the only specialization that
can hold the lambda of `member` in its source: `Known ()` or `Absent`. Its parameters have the names `params`.

It is when each part of its type has no lambda set in it, or is the type of a parameter that the
member's key describes, or has only type variables for which such a parameter gives the types. That a
parameter is captured is not enough: a captured local function can be missing in the key.

-}
isProven : Keys -> Mono.SpecId -> List Name -> Int -> Reads.Read ()
isProven keys specId params member =
    let
        ifProven : Bool -> Reads.Read ()
        ifProven proven =
            if proven then
                Reads.Known ()

            else
                Reads.Absent
    in
    case Reads.ofSpec specId keys.homeTypes of
        Reads.Absent ->
            Reads.Known ()

        Reads.NotLoaded miss ->
            Reads.NotLoaded miss

        Reads.Known Mono.Unfixed ->
            Reads.Absent

        Reads.Known (Mono.Parts parts) ->
            case Reads.ofMember member keys.signatures of
                Reads.Known described ->
                    ifProven (areDescribed described params parts)

                Reads.Absent ->
                    ifProven (areDescribed [] params parts)

                Reads.NotLoaded miss ->
                    Reads.NotLoaded miss


{-| Tells whether the parts of a type are as `isProven` says, for a member whose key describes the parameters
`described`.
-}
areDescribed : List Name -> List Name -> List Mono.TypePart -> Bool
areDescribed described params parts =
    let
        -- The result, and what comes after the parameters by name, has no name.
        paired : List ( Bool, Mono.TypePart )
        paired =
            List.map2 Tuple.pair
                (List.map (\name -> List.member name described) params ++ List.repeat (List.length parts) False)
                parts

        known : Set Int
        known =
            List.foldl
                (\( isDescribed, part ) acc ->
                    if isDescribed then
                        Set.union part.vars acc

                    else
                        acc
                )
                Set.empty
                paired
    in
    List.all
        (\( isDescribed, part ) ->
            not part.arrow || isDescribed || (not part.declaredArrow && Set.isEmpty (Set.diff part.vars known))
        )
        paired


{-| Returns the standard specialization of a lambda: a function from the captured
values to the closure, or the closure itself when it captures nothing. The closures in it get the lambda ids from the
given one on, and the next one after them is returned with the node and its type.
-}
standard : Held -> Int -> ( Mono.MonoNode, Mono.MonoType, Int )
standard { info, body, tipe } firstLambda =
    let
        params : List ( Name, Mono.MonoType )
        params =
            List.map (\( name, value, _ ) -> ( name, Mono.typeOf value )) info.captures

        ofParams : Mono.ClosureInfo
        ofParams =
            { info | captures = List.map (\( name, value, unboxed ) -> ( name, Mono.MonoVarLocal name (Mono.typeOf value), unboxed )) info.captures }

        ( closure, next ) =
            Traverse.traverseExpr renumber firstLambda (Mono.MonoClosure ofParams body tipe)
    in
    if List.isEmpty params then
        ( Mono.MonoDefine closure tipe, tipe, next )

    else
        let
            makerType : Mono.MonoType
            makerType =
                Mono.mFunction Mono.topWiden (List.map Tuple.second params) tipe

            (Mono.AnonymousLambda lambdaHome _) =
                info.lambdaId

            maker : Mono.ClosureInfo
            maker =
                { lambdaId = Mono.AnonymousLambda lambdaHome next
                , srcLambda = Nothing
                , lssMember = Nothing
                , captures = []
                , params = params
                , closureKind = Nothing
                , captureAbi = Nothing
                }
        in
        ( Mono.MonoDefine (Mono.MonoClosure maker closure makerType) makerType, makerType, next + 1 )


{-| Gives a closure the next lambda id.
-}
renumber : Int -> Mono.MonoExpr -> ( Maybe Mono.MonoExpr, Int )
renumber next expr =
    case expr of
        Mono.MonoClosure info body tipe ->
            let
                (Mono.AnonymousLambda home _) =
                    info.lambdaId
            in
            ( Just (Mono.MonoClosure { info | lambdaId = Mono.AnonymousLambda home next } body tipe), next + 1 )

        _ ->
            ( Nothing, next )
