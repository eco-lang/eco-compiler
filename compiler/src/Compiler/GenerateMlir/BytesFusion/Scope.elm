module Compiler.GenerateMlir.BytesFusion.Scope exposing
    ( Scope, empty, bindLet, bindDestructor, bindParameter, bindOther
    , Local, local, variable, isLocal
    , letBound, pathOf, partOf, parameter
    , Mark, mark, destructuredSince
    , enterFusion, close
    )

{-| The local names in scope at one place of a function, and what bytes fusion may take each of them for.

Bytes fusion looks through a local variable to the expression a `let` bound it to. A name alone does not say which
variable is meant. Elm forbids shadowing, but only within one definition as it is written: two `let`s side by side can bind
the same name, a function named in the program has names of its own, and a lambda that was inlined with its caller's
arguments keeps the names of its parameters. So the rule is that of any language with nested scopes:

  - A name stands for its innermost binding around the place where it is read, whatever kind of binding that is. So
    every binding is entered here, also those that cannot be looked through: a parameter, a destructuring, a local
    function.
  - A binding ends with the expression it is for. A `Scope` is a value, so whoever leaves that expression goes on
    with the scope from before it. The body of another function starts from `empty`.
  - The expression a `let` bound may be used at another place only if every variable in it still stands there for the
    binding it stood for at the `let`. `letBound` and `pathOf` check that, and give nothing otherwise.

Each binding has a number, higher than those of all bindings around it. That is what makes the last check possible: a
variable of a bound expression was bound anew since the `let` exactly when the binding it now stands for has a higher number
than the `let`.


# Scopes

@docs Scope, empty, bindLet, bindDestructor, bindParameter, bindOther


# Variables

@docs Local, local, variable, isLocal


# Looking through a name

@docs letBound, pathOf, partOf, parameter


# Destructurings of one place

@docs Mark, mark, destructuredSince


# Expressions left inside a fused decoder

@docs enterFusion, close

-}

import Compiler.Core.Name exposing (Name)
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Closure as Closure
import Compiler.IR.Mono.Traverse as MonoTraverse
import Data.NonEmptyList as NE
import Dict exposing (Dict)
import Set exposing (Set)


{-| The bindings around a place.

`next` is the number of the next binding. `destructured` has the names bound by `bindDestructor`, the last one first.
`start` and `compiled` are set by `enterFusion`.

-}
type Scope
    = Scope
        { next : Int
        , bindings : Dict Name Binding
        , destructured : List ( Int, Name )
        , start : Int
        , compiled : Set Name
        }


type alias Binding =
    { number : Int
    , meaning : Meaning
    }


type Meaning
    = LetBound Name Mono.MonoExpr
    | Destructured Mono.MonoDestructor Local
    | Parameter
    | Other


{-| The scope with no names. A name that is not in a scope was bound outside all that the scope knows of, for instance
as a parameter of the function.
-}
empty : Scope
empty =
    Scope { next = 0, bindings = Dict.empty, destructured = [], start = 0, compiled = Set.empty }


bind : Name -> Meaning -> Scope -> Scope
bind name meaning (Scope s) =
    Scope { s | next = s.next + 1, bindings = Dict.insert name { number = s.next, meaning = meaning } s.bindings }


{-| Enters a `let` that binds `name` to the expression.
-}
bindLet : Name -> Mono.MonoExpr -> Scope -> Scope
bindLet name bound =
    bind name (LetBound name bound)


{-| Enters a destructuring, whose path `pathOf` then gives. The variable it takes apart is kept too, for `partOf`.
-}
bindDestructor : Mono.MonoDestructor -> Scope -> Scope
bindDestructor ((Mono.MonoDestructor name path _) as destructor) ((Scope s) as scope) =
    case bind name (Destructured destructor (variable (MonoTraverse.pathRoot path) scope)) scope of
        Scope s1 ->
            Scope { s1 | destructured = ( s.next, name ) :: s.destructured }


{-| Enters the parameter of an `andThen` callback, whose value is the result of a decoder. `parameter` recognises it.
-}
bindParameter : Name -> Scope -> Scope
bindParameter name =
    bind name Parameter


{-| Enters a binding of `name` that cannot be looked through.
-}
bindOther : Name -> Scope -> Scope
bindOther name =
    bind name Other


{-| One variable, as opposed to a name, which can stand for different variables at different places.
-}
type Local
    = Local Name Int


{-| Returns the variable `name` stands for.
-}
local : Name -> Scope -> Local
local name scope =
    Local name (numberOf name scope)


{-| As `local`, but for a name that a `let` bound to another variable it is that one, and so on.
-}
variable : Name -> Scope -> Local
variable name scope =
    case letBound name scope of
        Just (Mono.MonoVarLocal other _) ->
            if numberOf other scope < numberOf name scope then
                variable other scope

            else
                local name scope

        _ ->
            local name scope


{-| Returns whether `name` stands for the variable.
-}
isLocal : Scope -> Local -> Name -> Bool
isLocal scope (Local name number) candidate =
    candidate == name && numberOf candidate scope == number


{-| Returns the number of the binding `name` stands for, and -1 for a name bound outside the scope, which is lower than all.
-}
numberOf : Name -> Scope -> Int
numberOf name (Scope s) =
    case Dict.get name s.bindings of
        Just binding ->
            binding.number

        Nothing ->
            -1


{-| Returns the expression a `let` bound `name` to, if that is what `name` stands for and the expression means the same here
as it did there.
-}
letBound : Name -> Scope -> Maybe Mono.MonoExpr
letBound name ((Scope s) as scope) =
    case Dict.get name s.bindings of
        Just binding ->
            case binding.meaning of
                LetBound _ bound ->
                    -- A recursive definition reads itself, so its own number is allowed.
                    if binding.number == s.next - 1 || List.all (\n -> numberOf n scope <= binding.number) (freeLocals bound) then
                        Just bound

                    else
                        Nothing

                _ ->
                    Nothing

        Nothing ->
            Nothing


{-| Returns the path of the destructuring that bound `name`, if that is what `name` stands for and the variable the path starts
from is still the same one. Only destructurings entered with `bindDestructor` have one.
-}
pathOf : Name -> Scope -> Maybe Mono.MonoPath
pathOf name ((Scope s) as scope) =
    case Dict.get name s.bindings of
        Just binding ->
            case binding.meaning of
                Destructured (Mono.MonoDestructor _ path _) _ ->
                    if numberOf (MonoTraverse.pathRoot path) scope < binding.number then
                        Just path

                    else
                        Nothing

                _ ->
                    Nothing

        Nothing ->
            Nothing


{-| Returns the path of the destructuring that bound `name`, if that is what `name` stands for, and the variable it took apart
(see `variable`). Unlike `pathOf` it answers also when the name the path starts from stands for another variable by now: the value of
`name` is still that part of the variable, only the path cannot be read here.
-}
partOf : Name -> Scope -> Maybe ( Mono.MonoPath, Local )
partOf name (Scope s) =
    case Dict.get name s.bindings of
        Just binding ->
            case binding.meaning of
                Destructured (Mono.MonoDestructor _ path _) root ->
                    Just ( path, root )

                _ ->
                    Nothing

        Nothing ->
            Nothing


{-| Returns the number of the binding `name` stands for when that is the parameter of an `andThen` callback
(`bindParameter`). Two parameters whose callbacks are nested have different numbers.
-}
parameter : Name -> Scope -> Maybe Int
parameter name (Scope s) =
    case Dict.get name s.bindings of
        Just binding ->
            if binding.meaning == Parameter then
                Just binding.number

            else
                Nothing

        Nothing ->
            Nothing


{-| A place in the nesting of bindings.
-}
type Mark
    = Mark Int


{-| Returns the place the scope is for.
-}
mark : Scope -> Mark
mark (Scope s) =
    Mark s.next


{-| Returns the names bound by `bindDestructor` since the mark, the first one first.
-}
destructuredSince : Mark -> Scope -> List Name
destructuredSince (Mark first) (Scope s) =
    let
        collect : List ( Int, Name ) -> List Name -> List Name
        collect names acc =
            case names of
                ( number, name ) :: rest ->
                    if number >= first then
                        collect rest (name :: acc)

                    else
                        acc

                [] ->
                    acc
    in
    collect s.destructured []


{-| Marks the scope as the one where a fused decoder is emitted. The names in it have been compiled, and so have those of
`compiled` when they are bound later. All other names bound from here on are looked through and never compiled, and
`close` takes them out of an expression.
-}
enterFusion : Set Name -> Scope -> Scope
enterFusion compiled (Scope s) =
    Scope { s | start = s.next, compiled = compiled }


{-| Returns an expression that means at the place of `enterFusion` what `expr` means here, or `Nothing` when there is none.

Each name bound since then is replaced by the expression its `let` bound it to, or bound around the expression again. That is
done from the innermost binding outwards, because a bound expression can only read names bound outside it. There is
no such expression when `expr` needs a value that only exists while the decoder runs (a parameter), or when a name it needs stands
for another variable by now.

A lambda literal stays one, which the emitter can compile in place. Only the values it captures are closed: its body
has them by the names of the captures and stays as it is, since the same lambda can be compiled elsewhere too, and must be
the same code there.

-}
close : Scope -> Mono.MonoExpr -> Maybe Mono.MonoExpr
close ((Scope s) as scope) expr =
    case expr of
        Mono.MonoClosure info body closureType ->
            case closeCaptures scope info body of
                Just captures ->
                    Just (Mono.MonoClosure { info | captures = captures } body closureType)

                Nothing ->
                    closeBelow scope s.next expr

        _ ->
            closeBelow scope s.next expr


{-| Returns the captures of a closure with each captured value closed. The result is `Nothing` when that cannot be done, when the body
reads a variable that is not captured, or when a captured value would read a name that a parameter or another
capture binds, since the emitter binds all of them around the body.
-}
closeCaptures : Scope -> Mono.ClosureInfo -> Mono.MonoExpr -> Maybe (List ( Name, Mono.MonoExpr, Bool ))
closeCaptures ((Scope s) as scope) info body =
    let
        captureNames : Set Name
        captureNames =
            Set.fromList (List.map (\( n, _, _ ) -> n) info.captures)

        known : Set Name
        known =
            List.foldl (\( n, _ ) acc -> Set.insert n acc) captureNames info.params

        fits : ( Name, Mono.MonoExpr, Bool ) -> Bool
        fits ( name, captured, _ ) =
            isVariable name captured || not (List.any (\n -> Set.member n known) (freeLocals captured))
    in
    if List.isEmpty (Closure.findFreeLocals known body) then
        List.foldr
            (\( name, captured, unboxed ) ->
                Maybe.map2 (\c rest -> ( name, c, unboxed ) :: rest) (closeBelow scope s.next captured)
            )
            (Just [])
            info.captures
            |> Maybe.andThen
                (\captures ->
                    if List.all fits captures then
                        Just captures

                    else
                        Nothing
                )

    else
        Nothing


{-| Does the work of `close` for an expression whose names were all bound with a number below `limit`.

What has to be bound is found first, so that an expression that cannot be closed costs no more than looking at each binding it
needs once.

-}
closeBelow : Scope -> Int -> Mono.MonoExpr -> Maybe Mono.MonoExpr
closeBelow scope limit expr =
    neededBelow scope limit (freeLocals expr) []
        |> Maybe.andThen
            (\needed -> bindAll (needed |> List.sortBy Tuple.first |> List.reverse |> List.map Tuple.second) expr)


{-| Returns `found` with every binding that `names` need added, after its number: those of the names themselves, those that the bound
expressions read, and so on. The names are read where only bindings with a number below `limit` are seen. The result
is `Nothing` when one of them stands for another variable by now, or cannot be looked through.
-}
neededBelow : Scope -> Int -> List Name -> List ( Int, Meaning ) -> Maybe (List ( Int, Meaning ))
neededBelow ((Scope s) as scope) limit names found =
    case names of
        [] ->
            Just found

        name :: rest ->
            case Dict.get name s.bindings of
                Just binding ->
                    if binding.number < s.start || Set.member name s.compiled then
                        neededBelow scope limit rest found

                    else if binding.number >= limit then
                        Nothing

                    else if List.any (\( number, _ ) -> number == binding.number) found then
                        neededBelow scope limit rest found

                    else
                        let
                            goOn : List Name -> Maybe (List ( Int, Meaning ))
                            goOn reads =
                                neededBelow scope binding.number reads (( binding.number, binding.meaning ) :: found)
                                    |> Maybe.andThen (neededBelow scope limit rest)
                        in
                        case binding.meaning of
                            LetBound _ bound ->
                                goOn (freeLocals bound)

                            Destructured (Mono.MonoDestructor _ path _) _ ->
                                goOn [ MonoTraverse.pathRoot path ]

                            Parameter ->
                                Nothing

                            Other ->
                                Nothing

                Nothing ->
                    neededBelow scope limit rest found


{-| Puts the bindings around `expr`, the first one innermost.
-}
bindAll : List Meaning -> Mono.MonoExpr -> Maybe Mono.MonoExpr
bindAll innermostFirst expr =
    case innermostFirst of
        [] ->
            Just expr

        (LetBound name bound) :: rest ->
            bindIn name bound expr |> Maybe.andThen (bindAll rest)

        (Destructured destructor _) :: rest ->
            destructIn destructor expr |> Maybe.andThen (bindAll rest)

        _ ->
            Nothing


{-| Returns `expr` with `name` standing for `bound`: the variable replaced by the expression where that is right and copies nothing, and a `let`
around `expr` otherwise. A chain of bindings that each read the one before twice would double with every copy.

A closure that reads the variable without capturing it is one that only the emitter's compiling in place gives a meaning, so
the `let` goes inside it, and there is no result if a parameter is in the way.

-}
bindIn : Name -> Mono.MonoExpr -> Mono.MonoExpr -> Maybe Mono.MonoExpr
bindIn name bound expr =
    let
        around : Mono.MonoExpr -> Mono.MonoExpr
        around e =
            Mono.MonoLet (Mono.MonoDef name bound) e (Mono.typeOf e)

        boundReads : List Name
        boundReads =
            freeLocals bound

        inner : Set Name
        inner =
            boundWithin expr
    in
    if
        Set.member name inner
            || List.any (\n -> n == name || Set.member n inner) boundReads
            || readsAsRoot name expr
            || capturedWithin name expr
            || not (isAtom bound || readsAtMostOnce name expr)
    then
        case expr of
            Mono.MonoClosure info body closureType ->
                if List.any (\( n, _, _ ) -> n == name) info.captures then
                    Just (around expr)

                else if List.any (\( p, _ ) -> List.member p boundReads) info.params then
                    Nothing

                else
                    Just (Mono.MonoClosure info (around body) closureType)

            _ ->
                Just (around expr)

    else
        MonoTraverse.mapExpr
            (\e ->
                if isVariable name e then
                    Just bound

                else
                    Nothing
            )
            expr
            |> Just


{-| Returns `expr` with the destructuring around it, or inside it for a closure that does not capture the name, as `bindIn` does.
-}
destructIn : Mono.MonoDestructor -> Mono.MonoExpr -> Maybe Mono.MonoExpr
destructIn ((Mono.MonoDestructor name path _) as destructor) expr =
    let
        around : Mono.MonoExpr -> Mono.MonoExpr
        around e =
            Mono.MonoDestruct destructor e (Mono.typeOf e)
    in
    case expr of
        Mono.MonoClosure info body closureType ->
            if List.any (\( n, _, _ ) -> n == name) info.captures then
                Just (around expr)

            else if List.any (\( p, _ ) -> p == MonoTraverse.pathRoot path) info.params then
                Nothing

            else
                Just (Mono.MonoClosure info (around body) closureType)

        _ ->
            Just (around expr)


freeLocals : Mono.MonoExpr -> List Name
freeLocals =
    Closure.findFreeLocals Set.empty


{-| Returns every name that something in `expr` binds.
-}
boundWithin : Mono.MonoExpr -> Set Name
boundWithin =
    MonoTraverse.foldExpr
        (\e acc ->
            case e of
                Mono.MonoDestruct (Mono.MonoDestructor n _ _) _ _ ->
                    Set.insert n acc

                Mono.MonoLet (Mono.MonoDef n _) _ _ ->
                    Set.insert n acc

                Mono.MonoLet (Mono.MonoTailDef n params _) _ _ ->
                    List.foldl (\( p, _ ) a -> Set.insert p a) (Set.insert n acc) params

                Mono.MonoClosure info _ _ ->
                    List.foldl (\( p, _ ) a -> Set.insert p a) acc info.params

                _ ->
                    acc
        )
        Set.empty


{-| Returns whether `expr` reads `name` where only a variable can stand: as what a `case` matches or the start of a path.
-}
readsAsRoot : Name -> Mono.MonoExpr -> Bool
readsAsRoot name =
    MonoTraverse.foldExpr
        (\e found ->
            found
                || (case e of
                        Mono.MonoCase _ root decider _ _ ->
                            root == name || testsRoot name decider

                        Mono.MonoDestruct (Mono.MonoDestructor _ path _) _ _ ->
                            MonoTraverse.pathRoot path == name

                        _ ->
                            False
                   )
        )
        False


{-| Returns whether a test of the decision tree reads a path that starts from `name`.
-}
testsRoot : Name -> Mono.Decider a -> Bool
testsRoot name decider =
    case decider of
        Mono.Leaf _ ->
            False

        Mono.Chain tests success failure ->
            List.any (\( path, _ ) -> startsFrom name path) (NE.toList tests) || testsRoot name success || testsRoot name failure

        Mono.FanOut path edges fallback ->
            startsFrom name path || List.any (\( _, d ) -> testsRoot name d) (NE.toList edges) || testsRoot name fallback


startsFrom : Name -> Mono.MonoDtPath -> Bool
startsFrom name path =
    case path of
        Mono.DtRoot root _ ->
            root == name

        Mono.DtIndex _ _ _ rest ->
            startsFrom name rest

        Mono.DtUnbox _ rest ->
            startsFrom name rest


isVariable : Name -> Mono.MonoExpr -> Bool
isVariable name expr =
    case expr of
        Mono.MonoVarLocal n _ ->
            n == name

        _ ->
            False


{-| Returns whether the expression is one variable, literal or global, which costs nothing to read again.
-}
isAtom : Mono.MonoExpr -> Bool
isAtom expr =
    case expr of
        Mono.MonoVarLocal _ _ ->
            True

        Mono.MonoLiteral _ _ ->
            True

        Mono.MonoVarGlobal _ _ _ ->
            True

        Mono.MonoVarKernel _ _ _ _ _ ->
            True

        Mono.MonoUnit ->
            True

        _ ->
            False


{-| Returns whether the variable `name` stands in `expr` once or not at all.
-}
readsAtMostOnce : Name -> Mono.MonoExpr -> Bool
readsAtMostOnce name expr =
    MonoTraverse.foldExpr
        (\e count ->
            if isVariable name e then
                count + 1

            else
                count
        )
        0
        expr
        <= 1


{-| Returns whether a closure in `expr` captures `name`.
-}
capturedWithin : Name -> Mono.MonoExpr -> Bool
capturedWithin name =
    MonoTraverse.foldExpr
        (\e found ->
            found
                || (case e of
                        Mono.MonoClosure info _ _ ->
                            List.any (\( n, _, _ ) -> n == name) info.captures

                        _ ->
                            False
                   )
        )
        False
