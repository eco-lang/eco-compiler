p='/tmp/fix/v/c-r19b/project/src/Compiler/IR/Typed/FreeLocals.elm'; s=open(p).read()
def r(a,b):
    global s
    assert s.count(a)==1,(s.count(a),a); s=s.replace(a,b)
r('''    Tuple.second (List.foldl (holderExpr prefix "") ( CoreDict.empty, acc ) exprs)''','''    Tuple.second (List.foldl (holderExpr prefix "" "") ( CoreDict.empty, acc ) exprs)


{-| Returns what the function of a call is called in the name of a lambda passed to
it: its module and name, or its own name for a local. Anything else gives `?`.
-}
calleeText : TOpt.Expr TypeIds.MVarId -> String
calleeText func =
    case func of
        TOpt.VarGlobal _ (TOpt.Global (ModuleName.Canonical _ moduleName) name) _ ->
            moduleName ++ "." ++ name

        TOpt.VarCycle _ (ModuleName.Canonical _ moduleName) name _ ->
            moduleName ++ "." ++ name

        TOpt.VarBox _ (TOpt.Global (ModuleName.Canonical _ moduleName) name) _ ->
            moduleName ++ "." ++ name

        TOpt.VarKernel _ _ home name _ ->
            home ++ "." ++ name

        TOpt.VarLocal name _ ->
            name

        TOpt.TrackedVarLocal _ name _ ->
            name

        _ ->
            "?"''')
r('''holderExpr : String -> String -> TOpt.Expr''','''holderExpr : String -> String -> String -> TOpt.Expr''')
r('''holderExpr prefix path expr ( counts, acc ) =
    let
        named lam =
            let
                raw =
                    Id.toComparable lam

                k =
                    Maybe.withDefault 0 (CoreDict.get path counts)
            in
            ( CoreDict.insert path (k + 1) counts
            , if CoreDict.member raw acc then
                acc

              else
                CoreDict.insert raw (prefix ++ path ++ ":" ++ String.fromInt k) acc
            )
''','''holderExpr prefix path role expr ( counts, acc ) =
    let
        slot =
            path ++ ":" ++ role

        k =
            Maybe.withDefault 0 (CoreDict.get slot counts)

        named lam =
            let
                raw =
                    Id.toComparable lam
            in
            ( CoreDict.insert slot (k + 1) counts
            , if CoreDict.member raw acc then
                acc

              else
                CoreDict.insert raw (prefix ++ slot ++ String.fromInt k) acc
            )

        -- What is inside a lambda that is an argument counts apart from what is beside it.
        within =
            if String.isEmpty role then
                path

            else
                path ++ "/" ++ role ++ String.fromInt k
''')
r('''                            holderExpr prefix (inner n) bound next''','''                            holderExpr prefix (inner n) "" bound next''')
r('''                            holderExpr prefix (inner n) loopBody next''','''                            holderExpr prefix (inner n) "" loopBody next''')
r('''            holderExpr prefix path body afterDef

        _ ->
            List.foldl (holderExpr prefix path) next (children expr)''','''            holderExpr prefix path "" body afterDef

        TOpt.Function (Just _) _ body _ ->
            holderExpr prefix within "" body next

        TOpt.TrackedFunction (Just _) _ body _ ->
            holderExpr prefix within "" body next

        TOpt.Call _ func args _ ->
            let
                callee =
                    calleeText func
            in
            List.foldl
                (\\( i, arg ) st -> holderExpr prefix path (callee ++ "@" ++ String.fromInt i ++ "~") arg st)
                (holderExpr prefix path "" func next)
                (List.indexedMap Tuple.pair args)

        _ ->
            List.foldl (holderExpr prefix path "") next (children expr)''')
r('''`k` is the lambda's position, from 0, among the holder's lambdas with an id and
the same path,''','''A lambda that is an argument of a call has the call's function and the argument's
index before its `k`, and the lambdas inside it have both in their path.

`k` is the lambda's position, from 0, among the holder's lambdas with an id and
the same path and place,''')
open(p,'w').write(s)
