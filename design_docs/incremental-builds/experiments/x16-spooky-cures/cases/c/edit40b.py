p='/tmp/fix/v/c-r40b/project/src/Compiler/Monomorphize/Solver/Monomorphize.elm'; s=open(p).read()
def r(a,b):
    global s
    assert s.count(a)==1,(s.count(a),a); s=s.replace(a,b)
r('''    [ ( "settle: set variables in constructor rows", SettleVarCtorRows )
    , ( "settle: constructor rows", SettleCtorRows )
''','''    [ ( "settle: constructor rows", WidenCtorRows )
''')
r('''type SettlePass
    = SettleVarCtorRows
    | SettleCtorRows
''','''type SettlePass
    = WidenCtorRows
''')
r('''        SettleVarCtorRows ->
            settleVarCtorRows s

        SettleCtorRows ->
            settleCtorRows holders s
''','''        WidenCtorRows ->
            widenCtorRows s
''')
r('''`SettleVarCtorRows` is `settleVarCtorRows`, which fills set variables in constructor
rows.

`SettleCtorRows` is `settleCtorRows`, which fills ⊤ annotations in constructor rows.
''','''`WidenCtorRows` is `widenCtorRows`, which gives every constructor row its type without
lambda sets.
''')
r('''{-| Returns the state with every constructor row of the registry that carries a
⊤ enriched''','''{-| Returns the state with every constructor row of the registry at its type with all
lambda sets ⊤.

A constructor's code stores its arguments and does not call them, so it is the same
whatever functions they are. The specs of one constructor that differ only in lambda
sets then have equal types and are merged, and the symbol of the one that is left says
nothing about who stores what.
-}
widenCtorRows : S -> S
widenCtorRows s =
    if not s.env.lss.enabled then
        s

    else
        { s
            | registry =
                Registry.foldlLive
                    (\\idx key monoType reg ->
                        case SettleInputs.ctorRowGlobal s key of
                            Just _ ->
                                Registry.updateRegistryType idx (Mono.widenSets monoType) reg

                            Nothing ->
                                reg
                    )
                    s.registry
                    s.registry
        }


{-| Returns the state with every constructor row of the registry that carries a
⊤ enriched''')
open(p,'w').write(s)
