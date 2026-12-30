p='/tmp/fix/v/c-r76/project/src/Compiler/Monomorphize/Solver/Translate.elm'; s=open(p).read()
def r(a,b,n=1):
    global s
    assert s.count(a)==n,(s.count(a),a); s=s.replace(a,b)
r('''    if not s0.env.lss.enabled then
        ( monoType, s0 )

    else
        let
            -- Deferred: widening and normalizing the type cost a walk, and only the head arrow
            -- of a plain global reads the key.
            groundKey =
                Just (\\() -> Engine.specWidenedKeyOf (Mono.widenSets monoType))
        in
        stampSpineGo g groundKey (LssInfer.declaredArityOf g s0) 0 monoType s0
''','''    stampSpine False g monoType s0


{-| Does what `stampSelfSpine` does, for the type a reference to `g` demands. A set
on `g`'s own spine that has `g`'s member keeps only that member. The others are
there because `g` stands beside other functions, as in `[ f, g ]`: they say what
the list holds, not what `g` is, and would make `g`'s key depend on them.
-}
stampDemandSpine : TOpt.Global -> Mono.MonoType -> Step Mono.MonoType
stampDemandSpine g monoType s0 =
    stampSpine True g monoType s0


{-| Does the work of `stampSelfSpine`, and of `stampDemandSpine` when `narrow` is set.
-}
stampSpine : Bool -> TOpt.Global -> Mono.MonoType -> Step Mono.MonoType
stampSpine narrow g monoType s0 =
    if not s0.env.lss.enabled then
        ( monoType, s0 )

    else
        let
            -- Deferred: widening and normalizing the type cost a walk, and only the head arrow
            -- of a plain global reads the key.
            groundKey =
                Just (\\() -> Engine.specWidenedKeyOf (Mono.widenSets monoType))
        in
        stampSpineGo narrow g groundKey (LssInfer.declaredArityOf g s0) 0 monoType s0
''')
r('''stampSpineGo : TOpt.Global ->''','''stampSpineGo : Bool -> TOpt.Global ->''')
r('''stampSpineGo g groundKey arity d monoType s0 =''','''stampSpineGo narrow g groundKey arity d monoType s0 =''')
r('''case stampSpineGo g groundKey arity (d + 1)''','''case stampSpineGo narrow g groundKey arity (d + 1)''')
r('''                                    Mono.LSet _ ->
                                        ( anno, Engine.bumpArgFlowCensus "regid|alreadySet" s1 )

                                    _ ->
                                        ( Mono.LSet [ mid ], Engine''','''                                    Mono.LSet ms ->
                                        if narrow && List.member mid ms then
                                            ( Mono.LSet [ mid ], Engine.bumpArgFlowCensus "regid|narrowed" s1 )

                                        else
                                            ( anno, Engine.bumpArgFlowCensus "regid|alreadySet" s1 )

                                    _ ->
                                        ( Mono.LSet [ mid ], Engine''')
r('''    case stampSelfSpine global monoType s0 of
        ( stamped, s1 ) ->''','''    case stampDemandSpine global monoType s0 of
        ( stamped, s1 ) ->''')
r('''(stampSelfSpine global funcMonoType s2a)''','''(stampDemandSpine global funcMonoType s2a)''')
open(p,'w').write(s)
