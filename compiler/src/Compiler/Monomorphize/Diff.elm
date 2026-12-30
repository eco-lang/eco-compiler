module Compiler.Monomorphize.Diff exposing (runAssigned)

{-| The compiler has two monomorphizers, the substitution engine
(`Compiler.Monomorphize.Subst.Monomorphize`) and the solver engine
(`Compiler.Monomorphize.Solver.Monomorphize`), and this module checks that they
agree on a given program.

`runAssigned` runs both engines on the same id-assigned graph and compares the
two `MonoGraph`s. When they match, its result is the substitution engine's graph.
When they do not, it is an `Err`, and there is no graph to go on with.

The comparison is not structural `==`. Each graph is written out as a list of
strings, called lines here: a header for the graph as a whole and then one line per
slot of the node array. The two lists are compared. Writing the graph out lets the
comparison ignore what is allowed to differ. Types, for example, are written by
`Mono.toComparableMonoType`, whose docstring says which types it writes alike.

The written form is deliberately partial, so a match is weaker than equality
of the graphs. Of the graph's fields, it covers the main entry, the flags init, the
number of ports, the nodes and the registry's reverse mapping. Among what it leaves
out within those are:

  - the module of a global, of a constructor and of an enumeration value, and the
    name of the enumeration value;
  - source regions;
  - a call's `CallInfo`;
  - the captures of a closure, of which only the number is written, and its
    identity;
  - the decision tree and branch bodies of a `case`, of which only the number of jump
    targets is written;
  - the container kind of a destructuring step;
  - the type of a kernel whose home is `Debug`.

@docs runAssigned

-}

import Array exposing (Array)
import Compiler.Config as Config
import Compiler.Core.Name exposing (Name)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Compiler.Monomorphize.Solver.Monomorphize as MonoSolver
import Compiler.Monomorphize.Subst.Monomorphize as Monomorphize
import Compiler.PreMono.EntryPrep as EntryPrep


{-| Returns the substitution engine's graph for `assigned` when the solver engine
produces a graph with the same written form, and an `Err` otherwise. The program is
entered at the definition named `entryPointName`.

Both engines run with `Config.defaultLimits`. The solver engine runs with
lambda-set specialization off, because the substitution engine has none.

An `Err` from the substitution engine is returned as it is. An `Err` from the
solver engine is returned prefixed with `ECO_MONO_DIFF` and a space. When the graphs
differ, the `Err` starts with `ECO_MONO_DIFF MISMATCH` and gives the index of the
first differing line, the header being line 0, and that line from each graph, or
`<none>` from a graph that has fewer lines. When `dump` is `True`, both graphs are
appended in full.

With `stableNames`, the specializations of the returned graph get stable symbols.
Symbols are not compared, and the solver engine runs without them.

-}
runAssigned : Bool -> Bool -> Name -> TypeEnv.GlobalTypeEnv -> EntryPrep.Assigned -> Result String Mono.MonoGraph
runAssigned stableNames dump entryPointName globalTypeEnv assigned =
    case Monomorphize.monomorphizeWithLimitsAssigned stableNames Config.defaultLimits entryPointName globalTypeEnv assigned of
        Err e ->
            Err e

        Ok oldGraph ->
            let
                lssOff =
                    Config.defaultLss
            in
            case MonoSolver.monomorphizeWithReportAssigned False { lssOff | enabled = False } Config.defaultLimits entryPointName globalTypeEnv assigned of
                Err e ->
                    Err ("ECO_MONO_DIFF " ++ e)

                Ok ( newGraph, _ ) ->
                    let
                        oldLines =
                            serializeGraph oldGraph

                        newLines =
                            serializeGraph newGraph
                    in
                    if oldLines == newLines then
                        Ok oldGraph

                    else
                        Err (mismatchMessage dump oldLines newLines)


{-| Builds the `ECO_MONO_DIFF MISMATCH` message for two differing
serializations, appending both in full, lines joined by `@@` between spaces, when `dump` is
`True`.
-}
mismatchMessage : Bool -> List String -> List String -> String
mismatchMessage dump oldLines newLines =
    let
        firstDiff =
            firstDifferingLine 0 oldLines newLines

        base =
            "ECO_MONO_DIFF MISMATCH firstDiffLine="
                ++ String.fromInt firstDiff
                ++ " ||OLD|| "
                ++ nth firstDiff oldLines
                ++ " ||NEW|| "
                ++ nth firstDiff newLines
    in
    if dump then
        base
            ++ " ||FULLOLD|| "
            ++ String.join " @@ " oldLines
            ++ " ||FULLNEW|| "
            ++ String.join " @@ " newLines

    else
        base


{-| Returns the index of the first line at which `old` and `new` differ,
counting from `i`. When one list is a prefix of the other, this is `i` plus
the length of the shorter one.
-}
firstDifferingLine : Int -> List String -> List String -> Int
firstDifferingLine i old new =
    case ( old, new ) of
        ( o :: os, n :: ns ) ->
            if o == n then
                firstDifferingLine (i + 1) os ns

            else
                i

        _ ->
            i


{-| Returns the line at index `i`, or `<none>` when there is none.
-}
nth : Int -> List String -> String
nth i lines =
    case List.drop i lines of
        x :: _ ->
            x

        [] ->
            "<none>"



-- ====== CANONICAL SERIALIZATION ======


{-| Returns the lines a graph is compared by: a header line with the main entry,
the flags init's spec id and the number of ports, then one line per slot of
the node array, holding the slot's node and its registry entry.
-}
serializeGraph : Mono.MonoGraph -> List String
serializeGraph (Mono.MonoGraph g) =
    let
        header =
            "H main="
                ++ mainStr g.main
                ++ " flags="
                ++ maybeIntStr g.flagsDecoder
                -- The lambda counter is left out, as the ids of the closures are.
                ++ " ports="
                ++ String.fromInt (List.length g.ports)

        nodeLines =
            List.indexedMap
                (\i maybeNode ->
                    "N"
                        ++ String.fromInt i
                        ++ " "
                        ++ maybe serNode maybeNode
                        ++ " | reg="
                        ++ maybe serRegEntry (arrayGet i g.registry.reverseMapping)
                )
                (Array.toList g.nodes)
    in
    header :: nodeLines


{-| Writes the main entry as its spec id.
-}
mainStr : Mono.MainInfo -> String
mainStr (Mono.StaticMain specId) =
    "static:" ++ String.fromInt specId


{-| Writes an optional number, or `-` when absent.
-}
maybeIntStr : Maybe Int -> String
maybeIntStr m =
    case m of
        Just i ->
            String.fromInt i

        Nothing ->
            "-"


{-| Returns the value at index `i`, or `Nothing` when the index is out of range or
the slot is empty.
-}
arrayGet : Int -> Array (Maybe a) -> Maybe a
arrayGet i arr =
    Array.get i arr |> Maybe.andThen identity


{-| Writes an optional value with `f`, or `-` when absent.
-}
maybe : (a -> String) -> Maybe a -> String
maybe f m =
    case m of
        Just x ->
            f x

        Nothing ->
            "-"


{-| Writes a registry entry: its global and its type key.
-}
serRegEntry : ( Mono.Global, Mono.MonoType ) -> String
serRegEntry ( global, monoType ) =
    serGlobal global ++ ":" ++ Mono.toComparableMonoType monoType


{-| Writes a global by name alone, leaving out its module.
-}
serGlobal : Mono.Global -> String
serGlobal global =
    case global of
        Mono.Global _ name ->
            "G." ++ name

        Mono.Accessor name ->
            "A." ++ name


{-| Writes a node with its type. The module of a constructor, and the module and
name of an enumeration value, are left out.
-}
serNode : Mono.MonoNode -> String
serNode node =
    case node of
        Mono.MonoDefine expr t ->
            "Def(" ++ serExpr expr ++ "):" ++ ty t

        Mono.MonoTailFunc params expr t ->
            "TailFunc([" ++ serParams params ++ "]," ++ serExpr expr ++ "):" ++ ty t

        Mono.MonoCtor _ shape t ->
            "Ctor(" ++ shape.name ++ "#" ++ String.fromInt shape.tag ++ "[" ++ String.join "," (List.map ty shape.fieldTypes) ++ "]):" ++ ty t

        Mono.MonoEnum _ _ tag t ->
            "Enum(" ++ String.fromInt tag ++ "):" ++ ty t

        Mono.MonoExtern t ->
            "Extern:" ++ ty t

        Mono.MonoManagerLeaf (ModuleName.Canonical _ home) t ->
            "Manager(" ++ home ++ "):" ++ ty t

        Mono.MonoPortIncoming expr t ->
            "PortIn(" ++ serExpr expr ++ "):" ++ ty t

        Mono.MonoPortOutgoing expr t ->
            "PortOut(" ++ serExpr expr ++ "):" ++ ty t


{-| Writes an expression and its type. `MonoUnit` has no type to write, and a kernel
whose home is `Debug` gets `<debug-abi>` in place of its type.

Source regions, a call's `CallInfo`, and the decision tree and branches of a `case`
are left out.

-}
serExpr : Mono.MonoExpr -> String
serExpr expr =
    case expr of
        Mono.MonoLiteral lit t ->
            "Lit(" ++ serLit lit ++ "):" ++ ty t

        Mono.MonoVarLocal name t ->
            "VL(" ++ name ++ "):" ++ ty t

        Mono.MonoVarGlobal _ specId t ->
            "VG(" ++ String.fromInt specId ++ "):" ++ ty t

        Mono.MonoVarKernel _ prefix home name t ->
            -- Each engine derives the type of a Debug kernel in its own way, so it is not compared.
            "VK("
                ++ prefix
                ++ "."
                ++ home
                ++ "."
                ++ name
                ++ "):"
                ++ (if home == "Debug" then
                        "<debug-abi>"

                    else
                        ty t
                   )

        Mono.MonoList _ exprs t ->
            "List[" ++ serExprs exprs ++ "]:" ++ ty t

        Mono.MonoClosure info body t ->
            "Clo(" ++ serClosure info ++ "," ++ serExpr body ++ "):" ++ ty t

        Mono.MonoCall _ func args t _ ->
            "Call(" ++ serExpr func ++ ",[" ++ serExprs args ++ "]):" ++ ty t

        Mono.MonoTailCall name args t ->
            "TC(" ++ name ++ ",[" ++ String.join "," (List.map (\( n, e ) -> n ++ "=" ++ serExpr e) args) ++ "]):" ++ ty t

        Mono.MonoIf branches final t ->
            "If([" ++ String.join ";" (List.map (\( c, b ) -> serExpr c ++ "->" ++ serExpr b) branches) ++ "]," ++ serExpr final ++ "):" ++ ty t

        Mono.MonoLet def body t ->
            "Let(" ++ serDef def ++ "," ++ serExpr body ++ "):" ++ ty t

        Mono.MonoDestruct dtor body t ->
            "Destr(" ++ serDtor dtor ++ "," ++ serExpr body ++ "):" ++ ty t

        Mono.MonoCase n1 n2 _ jumps t ->
            "Case(" ++ n1 ++ "," ++ n2 ++ ",jumps=" ++ String.fromInt (List.length jumps) ++ "):" ++ ty t

        Mono.MonoRecordCreate fields t ->
            "Rec[" ++ serFields fields ++ "]:" ++ ty t

        Mono.MonoRecordAccess record name t ->
            "Acc(" ++ serExpr record ++ "." ++ name ++ "):" ++ ty t

        Mono.MonoRecordUpdate record fields t ->
            "Upd(" ++ serExpr record ++ ",[" ++ serFields fields ++ "]):" ++ ty t

        Mono.MonoTupleCreate _ exprs t ->
            "Tup[" ++ serExprs (Mono.tupleToList exprs) ++ "]:" ++ ty t

        Mono.MonoUnit ->
            "Unit"

        Mono.MonoAccessorValue _ name t ->
            "AccV(" ++ name ++ "):" ++ ty t


{-| Writes a list of expressions, separated by commas.
-}
serExprs : List Mono.MonoExpr -> String
serExprs exprs =
    String.join "," (List.map serExpr exprs)


{-| Writes record fields as `name=expression`, separated by commas.
-}
serFields : List ( Name, Mono.MonoExpr ) -> String
serFields fields =
    String.join "," (List.map (\( n, e ) -> n ++ "=" ++ serExpr e) fields)


{-| Writes a literal, tagged by its kind.
-}
serLit : Mono.Literal -> String
serLit lit =
    case lit of
        Mono.LBool b ->
            "B" ++ boolStr b

        Mono.LInt i ->
            "I" ++ String.fromInt i

        Mono.LFloat f ->
            "F" ++ String.fromFloat f

        Mono.LChar c ->
            "C" ++ c

        Mono.LStr s ->
            "S" ++ s


{-| Writes a `let` definition.
-}
serDef : Mono.MonoDef -> String
serDef def =
    case def of
        Mono.MonoDef name body ->
            name ++ "=" ++ serExpr body

        Mono.MonoTailDef name params body ->
            name ++ "([" ++ serParams params ++ "])=" ++ serExpr body


{-| Writes a destructor: the bound name, its path and its type.
-}
serDtor : Mono.MonoDestructor -> String
serDtor (Mono.MonoDestructor name path t) =
    name ++ "<-" ++ serPath path ++ ":" ++ ty t


{-| Writes a destructuring path from its last step back to the variable it starts
from, leaving out container kinds.
-}
serPath : Mono.MonoPath -> String
serPath path =
    case path of
        Mono.MonoIndex i _ t sub ->
            "Idx" ++ String.fromInt i ++ ":" ++ ty t ++ "." ++ serPath sub

        Mono.MonoField name t sub ->
            "Fld" ++ name ++ ":" ++ ty t ++ "." ++ serPath sub

        Mono.MonoUnbox t sub ->
            "Unbox:" ++ ty t ++ "." ++ serPath sub

        Mono.MonoRoot name t ->
            "Root" ++ name ++ ":" ++ ty t


{-| Writes parameters as `name:type`, separated by commas.
-}
serParams : List ( Name, Mono.MonoType ) -> String
serParams params =
    String.join "," (List.map (\( n, t ) -> n ++ ":" ++ ty t) params)


{-| Writes a closure's parameters and the number of its captures.
-}
serClosure : Mono.ClosureInfo -> String
serClosure info =
    "params=[" ++ serParams info.params ++ "] captures=" ++ String.fromInt (List.length info.captures)


{-| Writes a type, as `Mono.toComparableMonoType` does.
-}
ty : Mono.MonoType -> String
ty =
    Mono.toComparableMonoType


{-| Writes a `Bool` as `T` or `F`.
-}
boolStr : Bool -> String
boolStr b =
    if b then
        "T"

    else
        "F"
