module Compiler.Canonicalize.ImportUse exposing (asked)

{-| Works out which names a parsed module asks each of its imports for, before
anything is looked up.

Canonicalization reads the interface of an import only to look up names that the
module writes. So what a module depends on is its own source and, for each
import, the answers for those names. "No such name" is an answer too, since
another import may have it. A module is compiled against exactly the part of an
interface that is asked for (`Compiler.IR.Canonical.Interface.askedPart`), and
is reused by a later build when that part is the same (CANON\_007).

A name is asked of an import when one of these holds:

  - it is written with the import's prefix, which is its alias, or its module
    name when there is no alias;
  - the import's `exposing` list names it;
  - it is written without a prefix and the import is `exposing (..)`.

The last rule asks every such import for every bare name, and the first asks
every import that shares a prefix. That is what keeps a clash between two
imports visible. The module's own names and local variables are not left out, so
a name can be asked for in vain, but none is missed.

Every `case` on the syntax lists all constructors, so that new syntax does not
compile here until someone decides what it asks for.

@docs asked

-}

import Compiler.Core.Annotation as A
import Compiler.Core.Name exposing (Name)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical.Interface as I
import Compiler.IR.Source as Src
import Dict exposing (Dict)
import Set exposing (Set)


{-| Returns what `modul` asks each module it imports for. There is an entry for
every import, the default ones included, with empty lists when nothing is asked.
Two imports of one module give one entry with the names of both.
-}
asked : Src.Module -> Dict ModuleName.Raw I.Asked
asked ((Src.Module srcData) as modul) =
    let
        uses : Uses
        uses =
            moduleUses modul
    in
    List.foldl (addImport uses) Dict.empty srcData.imports
        |> Dict.map (\_ -> toAsked)



-- ====== USES ======


{-| The names a module writes outside its import lines. `values`, `types` and
`ctors` hold the names written with each prefix, and under `bare` those written
without one. `ops` holds operators, which never have a prefix.
-}
type alias Uses =
    { values : Dict Name (Set Name)
    , types : Dict Name (Set Name)
    , ctors : Dict Name (Set Name)
    , ops : Set Name
    }


{-| The key in `Uses` of the names written without a prefix. No module name or
alias is empty.
-}
bare : Name
bare =
    ""


{-| Adds `name` to the names written with `prefix`.
-}
add : Name -> Name -> Dict Name (Set Name) -> Dict Name (Set Name)
add prefix name names =
    case Dict.get prefix names of
        Just known ->
            if Set.member name known then
                names

            else
                Dict.insert prefix (Set.insert name known) names

        Nothing ->
            Dict.insert prefix (Set.singleton name) names


{-| Adds a variable, which is a value or a constructor by its `VarType`.
-}
addVar : Src.VarType -> Name -> Name -> Uses -> Uses
addVar varType prefix name uses =
    case varType of
        Src.LowVar ->
            { uses | values = add prefix name uses.values }

        Src.CapVar ->
            addCtor prefix name uses


{-| Adds a constructor.
-}
addCtor : Name -> Name -> Uses -> Uses
addCtor prefix name uses =
    { uses | ctors = add prefix name uses.ctors }


{-| Adds a type.
-}
addType : Name -> Name -> Uses -> Uses
addType prefix name uses =
    { uses | types = add prefix name uses.types }


{-| Adds an operator.
-}
addOp : Name -> Uses -> Uses
addOp op uses =
    { uses | ops = Set.insert op uses.ops }



-- ====== IMPORTS ======


{-| The names asked of one imported module, as sets while they are collected.
The fields are those of `Interface.Asked`.
-}
type alias AskedSets =
    { values : Set Name
    , types : Set Name
    , ctors : Set Name
    , openTypes : Set Name
    , ops : Set Name
    }


{-| Adds what one import line asks its module for to `acc`.
-}
addImport : Uses -> Src.Import -> Dict ModuleName.Raw AskedSets -> Dict ModuleName.Raw AskedSets
addImport uses (Src.Import ( _, A.At _ name ) maybeAlias ( _, exposing_ )) acc =
    let
        prefix : Name
        prefix =
            Maybe.withDefault name (Maybe.map Src.c2Value maybeAlias)

        before : AskedSets
        before =
            Dict.get name acc
                |> Maybe.withDefault (AskedSets Set.empty Set.empty Set.empty Set.empty Set.empty)

        withPrefixed : AskedSets
        withPrefixed =
            addWritten prefix uses before
    in
    Dict.insert name
        (case exposing_ of
            Src.Open _ _ ->
                addWritten bare uses { withPrefixed | ops = Set.union uses.ops withPrefixed.ops }

            Src.Explicit (A.At _ exposedList) ->
                List.foldl (Src.c2Value >> addExposed) withPrefixed exposedList
        )
        acc


{-| Adds the names that the module writes with `prefix`.
-}
addWritten : Name -> Uses -> AskedSets -> AskedSets
addWritten prefix uses sets =
    let
        under : Dict Name (Set Name) -> Set Name
        under names =
            Maybe.withDefault Set.empty (Dict.get prefix names)
    in
    { sets
        | values = Set.union (under uses.values) sets.values
        , types = Set.union (under uses.types) sets.types
        , ctors = Set.union (under uses.ctors) sets.ctors
    }


{-| Adds one item of an import's `exposing` list. It is asked for even when the
module never writes it, since an import of something that is not there is an
error.
-}
addExposed : Src.Exposed -> AskedSets -> AskedSets
addExposed exposed sets =
    case exposed of
        Src.Lower (A.At _ name) ->
            { sets | values = Set.insert name sets.values }

        Src.Upper (A.At _ name) ( _, privacy ) ->
            case privacy of
                Src.Private ->
                    { sets | types = Set.insert name sets.types }

                Src.Public _ ->
                    { sets | openTypes = Set.insert name sets.openTypes }

        Src.Operator _ op ->
            { sets | ops = Set.insert op sets.ops }


{-| Returns the sets as sorted lists.
-}
toAsked : AskedSets -> I.Asked
toAsked sets =
    { values = Set.toList sets.values
    , types = Set.toList sets.types
    , ctors = Set.toList sets.ctors
    , openTypes = Set.toList sets.openTypes
    , ops = Set.toList sets.ops
    }



-- ====== MODULE ======


{-| Returns the names written in the module's values, unions, aliases and ports.

The other parts look nothing up in an import. An infix declaration names a
function of the module, and an effect manager types of the module.

-}
moduleUses : Src.Module -> Uses
moduleUses (Src.Module srcData) =
    Uses Dict.empty Dict.empty Dict.empty Set.empty
        |> each (A.toValue >> valueUses) srcData.values
        |> each (A.toValue >> unionUses) srcData.unions
        |> each (A.toValue >> aliasUses) srcData.aliases
        |> effectsUses srcData.effects


{-| Adds the names of every item of a list, as `f` finds them.
-}
each : (a -> Uses -> Uses) -> List a -> Uses -> Uses
each f items uses =
    List.foldl f uses items


{-| Adds the names of a value that may be missing, as `f` finds them.
-}
optional : (a -> Uses -> Uses) -> Maybe a -> Uses -> Uses
optional f maybeItem uses =
    case maybeItem of
        Just item ->
            f item uses

        Nothing ->
            uses


{-| Adds the names of a top-level value.
-}
valueUses : Src.Value -> Uses -> Uses
valueUses (Src.Value data) uses =
    uses
        |> each (Src.c1Value >> patternUses) data.args
        |> exprUses (Src.c1Value data.body)
        |> optional annotationUses data.tipe


{-| Adds the names of a type annotation.
-}
annotationUses : Src.C1 (Src.C2 Src.Type) -> Uses -> Uses
annotationUses annotation =
    typeUses (Src.c2Value (Src.c1Value annotation))


{-| Adds the names of a custom type declaration.
-}
unionUses : Src.Union -> Uses -> Uses
unionUses (Src.Union _ _ first rest) uses =
    let
        ctorUses : Src.C2Eol ( A.Located Name, List (Src.C1 Src.Type) ) -> Uses -> Uses
        ctorUses ( _, ( _, args ) ) =
            each (Src.c1Value >> typeUses) args
    in
    each ctorUses (first :: rest) uses


{-| Adds the names of a type alias declaration.
-}
aliasUses : Src.Alias -> Uses -> Uses
aliasUses (Src.Alias data) =
    typeUses (Src.c1Value data.tipe)


{-| Adds the names of the module's port types. An effect manager's types are the
module's own.
-}
effectsUses : Src.Effects -> Uses -> Uses
effectsUses effects uses =
    case effects of
        Src.NoEffects ->
            uses

        Src.Ports ports ->
            each (\(Src.Port _ _ tipe) -> typeUses tipe) ports uses

        Src.Manager _ _ ->
            uses



-- ====== EXPRESSIONS ======


{-| Adds the names of an expression.
-}
exprUses : Src.Expr -> Uses -> Uses
exprUses (A.At _ expression) uses =
    case expression of
        Src.Chr _ ->
            uses

        Src.Str _ _ ->
            uses

        Src.Int _ _ ->
            uses

        Src.Float _ _ ->
            uses

        Src.Var varType name ->
            addVar varType bare name uses

        Src.VarQual varType prefix name ->
            addVar varType prefix name uses

        Src.List entries _ ->
            each (Src.c2EolValue >> exprUses) entries uses

        Src.Op op ->
            addOp op uses

        Src.Negate expr ->
            exprUses expr uses

        Src.Binops first rest last ->
            let
                operandUses : ( Src.Expr, Src.C2 (A.Located Name) ) -> Uses -> Uses
                operandUses ( expr, ( _, A.At _ op ) ) acc =
                    exprUses expr (addOp op acc)
            in
            each operandUses (first :: rest) uses |> exprUses last

        Src.Lambda ( _, args ) ( _, body ) ->
            each (Src.c1Value >> patternUses) args uses |> exprUses body

        Src.Call func ( _, arg ) args ->
            exprUses func uses |> exprUses arg |> each (Src.c1Value >> exprUses) args

        Src.If first rest ( _, final ) ->
            let
                branchUses : Src.C1 ( Src.C2 Src.Expr, Src.C2 Src.Expr ) -> Uses -> Uses
                branchUses ( _, ( ( _, condition ), ( _, branch ) ) ) acc =
                    exprUses condition acc |> exprUses branch
            in
            each branchUses (first :: rest) uses |> exprUses final

        Src.Let defs _ body ->
            each (Src.c2Value >> A.toValue >> defUses) defs uses |> exprUses body

        Src.Case ( _, subject ) branches ->
            let
                branchUses : ( Src.C2 Src.Pattern, Src.C1 Src.Expr ) -> Uses -> Uses
                branchUses ( ( _, pattern ), ( _, branch ) ) acc =
                    patternUses pattern acc |> exprUses branch
            in
            exprUses subject uses |> each branchUses branches

        Src.Accessor _ ->
            uses

        Src.Access record _ ->
            exprUses record uses

        Src.Update ( _, record ) ( _, ( first, rest ) ) ->
            exprUses record uses |> each fieldUses (first :: rest)

        Src.Record ( _, fields ) ->
            each fieldUses fields uses

        Src.Unit ->
            uses

        Src.Tuple ( _, a ) ( _, b ) others ->
            exprUses a uses |> exprUses b |> each (Src.c2Value >> exprUses) others

        Src.Shader _ _ ->
            uses

        Src.Parens ( _, expr ) ->
            exprUses expr uses


{-| Adds the names of a field's value in a record literal or a record update.
-}
fieldUses : Src.C2Eol ( Src.C1 (A.Located Name), Src.C1 Src.Expr ) -> Uses -> Uses
fieldUses ( _, ( _, ( _, value ) ) ) =
    exprUses value


{-| Adds the names of a definition in a `let`.
-}
defUses : Src.Def -> Uses -> Uses
defUses def uses =
    case def of
        Src.Define _ args ( _, body ) maybeType ->
            each (Src.c1Value >> patternUses) args uses
                |> exprUses body
                |> optional annotationUses maybeType

        Src.Destruct pattern ( _, body ) ->
            patternUses pattern uses |> exprUses body



-- ====== PATTERNS ======


{-| Adds the constructors of a pattern. The `::` of a list pattern is built in,
and is not looked up as an operator.
-}
patternUses : Src.Pattern -> Uses -> Uses
patternUses (A.At _ pattern) uses =
    case pattern of
        Src.PAnything _ ->
            uses

        Src.PVar _ ->
            uses

        Src.PRecord _ ->
            uses

        Src.PAlias ( _, aliased ) _ ->
            patternUses aliased uses

        Src.PUnit _ ->
            uses

        Src.PTuple ( _, a ) ( _, b ) others ->
            patternUses a uses |> patternUses b |> each (Src.c2Value >> patternUses) others

        Src.PCtor _ name args ->
            addCtor bare name uses |> each (Src.c1Value >> patternUses) args

        Src.PCtorQual _ prefix name args ->
            addCtor prefix name uses |> each (Src.c1Value >> patternUses) args

        Src.PList ( _, entries ) ->
            each (Src.c2Value >> patternUses) entries uses

        Src.PCons ( _, head ) ( _, tail ) ->
            patternUses head uses |> patternUses tail

        Src.PChr _ ->
            uses

        Src.PStr _ _ ->
            uses

        Src.PInt _ _ ->
            uses

        Src.PParens ( _, inner ) ->
            patternUses inner uses



-- ====== TYPES ======


{-| Adds the names of a type.
-}
typeUses : Src.Type -> Uses -> Uses
typeUses (A.At _ tipe) uses =
    case tipe of
        Src.TLambda ( _, arg ) ( _, result ) ->
            typeUses arg uses |> typeUses result

        Src.TVar _ ->
            uses

        Src.TType _ name args ->
            addType bare name uses |> each (Src.c1Value >> typeUses) args

        Src.TTypeQual _ prefix name args ->
            addType prefix name uses |> each (Src.c1Value >> typeUses) args

        Src.TRecord fields _ ->
            each fieldTypeUses fields uses

        Src.TRecordExt _ first rest _ ->
            each fieldTypeUses (first :: rest) uses

        Src.TUnit ->
            uses

        Src.TTuple ( _, a ) ( _, b ) others ->
            typeUses a uses |> typeUses b |> each (Src.c2EolValue >> typeUses) others

        Src.TParens ( _, inner ) ->
            typeUses inner uses


{-| Adds the names of a field's type in a record type.
-}
fieldTypeUses : Src.C2 ( Src.C1 (A.Located Name), Src.C1 Src.Type ) -> Uses -> Uses
fieldTypeUses ( _, ( _, ( _, tipe ) ) ) =
    typeUses tipe
