module Compiler.Monomorphize.FixedPrefixTest exposing (suite)

{-| `FixedPrefix.isFixed` decides from a declared type alone whether a call of a partial application
can be made direct. If it said yes for a type that leaves a supplied argument open, a new use of the
function in an unrelated module could change the code of the call. The tests establish:

  - `Int -> Int -> Int` is fixed after one and after two arguments.
  - A type variable of a supplied argument must also be in the rest of the type, in another argument,
    in the result, in a record field or as the variable of an open record.
  - A supplied argument with an arrow is never fixed, also when the arrow is inside a record or behind
    an alias. An arrow in the rest of the type does no harm.
  - An alias is looked through, with its arguments in place of its parameters, also where the alias
    is the function type itself.
  - With more arguments than the type has arrows, nothing is fixed.
  - `parts` gives the arrows and type variables of each argument and of the final result, also through an
    alias for a function type.

-}

import Compiler.Core.Id as Id
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.Monomorphize.FixedPrefix as FixedPrefix
import Dict
import Expect
import Set
import Test exposing (Test, describe, test)


a : TypeIds.MVarId
a =
    TypeIds.firstMVarId


b : TypeIds.MVarId
b =
    Id.succ a


{-| The parameter of the aliases below.
-}
p : TypeIds.MVarId
p =
    Id.succ b


type alias Type =
    Can.Type TypeIds.MVarId


int : Type
int =
    Can.TType ModuleName.basics "Int" []


list : Type -> Type
list t =
    Can.TType ModuleName.list "List" [ t ]


var : TypeIds.MVarId -> Type
var =
    Can.TVar


{-| Returns the type of a function of the given arguments.
-}
fn : List Type -> Type -> Type
fn args result =
    List.foldr (Can.TLambda Can.noArrow) result args


record : Maybe TypeIds.MVarId -> Type -> Type
record ext t =
    Can.TRecord (Dict.fromList [ ( "field", Can.FieldType 0 t ) ]) ext


{-| Returns the type `Alias arg` for `type alias Alias p = body`.
-}
alias_ : Type -> Type -> Type
alias_ body arg =
    Can.TAlias ModuleName.basics "Alias" [ ( p, arg ) ] (Can.Holey body)


suite : Test
suite =
    describe "Compiler.Monomorphize.FixedPrefix"
        [ is True "Int -> Int -> Int, 1" 1 (fn [ int, int ] int)
        , is True "Int -> Int -> Int, 2" 2 (fn [ int, int ] int)
        , is False "Int -> Int, 2" 2 (fn [ int ] int)
        , is False "a -> Int -> Int, 1" 1 (fn [ var a, int ] int)
        , is True "a -> List a -> Int, 1" 1 (fn [ var a, list (var a) ] int)
        , is True "a -> Int -> List a, 1" 1 (fn [ var a, int ] (list (var a)))
        , is False "a -> b -> Int -> a, 2" 2 (fn [ var a, var b, int ] (var a))
        , is True "a -> { field : a } -> Int, 1" 1 (fn [ var a, record Nothing (var a) ] int)
        , is True "{ a | field : Int } -> a, 1" 1 (fn [ record (Just a) int ] (var a))
        , is False "{ a | field : Int } -> Int, 1" 1 (fn [ record (Just a) int ] int)
        , is False "(Int -> Int) -> Int -> Int, 1" 1 (fn [ fn [ int ] int, int ] int)
        , is False "{ field : Int -> Int } -> Int -> Int, 1" 1 (fn [ record Nothing (fn [ int ] int), int ] int)
        , is True "Int -> (Int -> Int) -> Int, 1" 1 (fn [ int, fn [ int ] int ] int)
        , is False "Alias a -> Int, 1, for Alias p = List p" 1 (fn [ alias_ (list (var p)) (var a) ] int)
        , is True "Alias a -> a, 1, for Alias p = List p" 1 (fn [ alias_ (list (var p)) (var a) ] (var a))
        , is True "Alias a -> Int, 1, for Alias p = Int" 1 (fn [ alias_ int (var a) ] int)
        , is False "Alias (Int -> Int) -> Int, 1, for Alias p = List p" 1 (fn [ alias_ (list (var p)) (fn [ int ] int) ] int)
        , is True "Alias a, 1, for Alias p = p -> List p" 1 (alias_ (fn [ var p ] (list (var p))) (var a))
        , is False "Alias a, 1, for Alias p = p -> Int" 1 (alias_ (fn [ var p ] int) (var a))
        , is True "Alias a, 1, for Alias = Int -> Int" 1 (Can.TAlias ModuleName.basics "Alias" [] (Can.Filled (fn [ int ] int)))
        , test "the parts of (a -> b) -> List a -> List b" <|
            \_ ->
                FixedPrefix.parts (fn [ fn [ var a ] (var b), list (var a) ] (list (var b)))
                    |> Expect.equal [ part True [ a, b ], part False [ a ], part False [ b ] ]
        , test "the parts of Int -> Alias b, for Alias p = p -> List p" <|
            \_ ->
                FixedPrefix.parts (fn [ int ] (alias_ (fn [ var p ] (list (var p))) (var b)))
                    |> Expect.equal [ part False [], part False [ b ], part False [ b ] ]
        ]


part : Bool -> List TypeIds.MVarId -> FixedPrefix.Parts
part arrow vars =
    { arrow = arrow, vars = Set.fromList (List.map Id.toComparable vars) }


is : Bool -> String -> Int -> Type -> Test
is expected name count tipe =
    test name (\_ -> FixedPrefix.isFixed count tipe |> Expect.equal expected)
