p='/tmp/fix/v/c-r41/project/src/Compiler/Monomorphize/Solver/LoopCheck.elm'; s=open(p).read()
old=':: rowFacts name sid t'; assert s.count(old)==1
s=s.replace(old,':: rowFacts (SettleInputs.ctorCellKey home name) sid t'); open(p,'w').write(s)
p='/tmp/fix/v/c-r57/project/src/Compiler/PreMono/TypedDebugValues.elm'; s=open(p).read()
for a,b in [("mapList ctx values (\\c ( n, e ) -> Tuple.mapFirst (Tuple.pair n) (rewriteExpr c e))\n\n                ( newFuncs","mapList ctx values (\\c ( n, e ) -> Tuple.mapFirst (Tuple.pair n) (rewriteExpr { c | fresh = 0 } e))\n\n                ( newFuncs"),
  ("mapList ctxV funcDefs rewriteDef\n","mapList ctxV funcDefs (\\c def -> rewriteDef { c | fresh = 0 } def)\n"),
  ("counts up from 0 in each node of the graph.","counts up from 0 in each top-level definition.")]:
    assert s.count(a)==1,a; s=s.replace(a,b)
open(p,'w').write(s)
