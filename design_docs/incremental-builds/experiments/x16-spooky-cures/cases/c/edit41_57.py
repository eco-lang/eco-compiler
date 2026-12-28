# R41
b='/tmp/fix/v/c-r41/project/src/Compiler/Monomorphize/Solver/'
p=b+'SettleInputs.elm'; s=open(p).read()
old='''                Just ( _, name ) ->
                    ctorCellsOf (Dict.member idx s.lssStats.flexCtorSpecs) name monoType acc
'''
assert s.count(old)==1
s=s.replace(old,'''                Just ( home, name ) ->
                    ctorCellsOf (Dict.member idx s.lssStats.flexCtorSpecs) (ctorCellKey home name) monoType acc
''')
old='''{-| Returns the cells of all constructor rows. A key is the constructor's name, a
`|` and the position path. The module is not in it, so constructors of the same
name share cells.
-}'''
assert s.count(old)==1
s=s.replace(old,'''{-| The name a constructor's cells are kept under: its package, module and name.
-}
ctorCellKey : ModuleName.Canonical -> Name -> String
ctorCellKey home name =
    Mono.toComparableGlobal (Mono.Global home name)


{-| Returns the cells of all constructor rows. A key is the constructor's
`ctorCellKey`, a `|` and the position path.
-}''')
s=s.replace(", ctorRowGlobal, ctorRows,",", ctorCellKey, ctorRowGlobal, ctorRows,")
open(p,'w').write(s)
p=b+'Monomorphize.elm'; s=open(p).read()
old="Just ( ModuleName.Canonical _ moduleName, name ) ->"
assert s.count(old)==1
s=s.replace(old,"Just ( (ModuleName.Canonical _ moduleName) as home, name ) ->")
old='''                                        rewriteWalk name
'''
assert s.count(old)==1
s=s.replace(old,'''                                        rewriteWalk (SettleInputs.ctorCellKey home name)
''')
old='''Cells are keyed by the constructor's name and the path, without the module, so
constructors of the same name in different modules share cells.
'''
assert s.count(old)==1
s=s.replace(old,'''Cells are keyed by the constructor's package, module and name, and the path.
''')
open(p,'w').write(s)
# R57
p='/tmp/fix/v/c-r57/project/src/Compiler/PreMono/TypedDebugValues.elm'; s=open(p).read()
old="Dict.mapAccumL (\\_ _ node c -> rewriteNode c node)"
assert s.count(old)==1
s=s.replace(old,"Dict.mapAccumL (\\_ _ node c -> rewriteNode { c | fresh = 0 } node)")
s=s.replace("The number in a `_dbgN` name counts up through the whole graph.","The number in a `_dbgN` name counts up from 0 in each node of the graph.")
open(p,'w').write(s)
