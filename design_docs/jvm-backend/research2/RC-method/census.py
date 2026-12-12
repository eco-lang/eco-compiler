import json,re,collections,os
W='/work'
R=json.load(open('/tmp/jvm2/rc/results.json'))
SUP=set('''arith.addi arith.andi arith.cmpf arith.cmpi arith.constant arith.extsi arith.extui arith.maxsi arith.minsi arith.muli arith.ori arith.select arith.subi arith.trunci arith.xori
eco.bool.and eco.bool.not eco.bool.or eco.bool.xor eco.box eco.unbox eco.call eco.case eco.yield eco.return eco.crash eco.expect eco.dbg eco.constant eco.constant.null_cons eco.string_literal
eco.construct.custom eco.construct.list eco.construct.record eco.construct.tuple2 eco.construct.tuple3 eco.make.custom eco.make.tuple2 eco.make.tuple3 eco.to_heap eco.from_heap eco.get_tag eco.value.eq
eco.project.custom eco.project.record eco.project.tuple2 eco.project.tuple3 eco.project.list_head eco.project.list_tail eco.project.closure
eco.papCreate eco.papCreateGroup eco.papExtend eco.span.length eco.string.append eco.string.from_int eco.string.from_float eco.string.cmp_order eco.string.cmp3 eco.string.eq eco.list.append
eco.list.map eco.list.filter eco.list.indexed_map eco.list.any eco.list.all eco.list.sort_with eco.list.foldl eco.list.foldr eco.list.map2 eco.list.map3 eco.list.map4 eco.list.map5 eco.list.length eco.list.reverse eco.list.concat eco.list.take eco.list.drop eco.list.filter_map eco.list.unwrap_yield
scf.while scf.if scf.yield scf.condition scf.execute_region func.func eco.global eco.type_table'''.split())
for n in ['int.'+x for x in 'add sub mul and or xor div modby remainderby pow abs max min cmp_order negate complement toFloat shl shr shru popcount32 eq ne lt le gt ge'.split()]+['float.'+x for x in 'add sub mul div pow sqrt log sin cos tan asin acos atan atan2 abs min max round floor ceiling truncate isNaN isInfinite cmp_order negate eq ne lt le gt ge'.split()]+['char.'+x for x in 'fromInt toInt cmp_order eq ne lt le gt ge'.split()]:
    SUP.add('eco.'+n)
opre=re.compile(r'^\s*(?:%[^=]*=\s*)?"?((?:eco|arith|scf|func|cf|llvm|math|builtin)\.[A-Za-z0-9_.]+|return)\b')
rows=[]
for r in R:
    txt=open(W+'/'+r['file'],encoding='utf-8',errors='replace').read()
    ops=collections.Counter(); 
    lines=[l for l in txt.splitlines() if not l.strip().startswith('//')]
    for l in lines:
        m=opre.match(l)
        if m:
            o=m.group(1)
            if o=='return': o='func.return'
            ops[o]+=1
    body='\n'.join(lines)
    feats=set()
    if any(o.startswith('llvm.') for o in ops): feats.add('llvm-dialect')
    for l in lines:
        if re.match(r'^\s*"?eco\.dbg',l) and 'arg_type_ids' not in l: feats.add('untyped-dbg')
    m=re.search(r'func\.func\s+@main\s*\(([^)]*)\)\s*(->\s*([^{]+))?\{',body)
    if m:
        res=(m.group(3) or '').strip()
        if m.group(1).strip() or res!='!eco.value': feats.add('main-shape')
    elif r['kind']=='A': feats.add('no-main')
    if ops['func.return']: feats.add('func.return')
    if ops['func.call']: feats.add('func.call')
    for l in lines:
        mm=re.match(r'^\s*eco\.global\s+@(\S+)',l)
        if mm and not mm.group(1).startswith('__eco_caf$'): feats.add('eco.global')
    if ops['eco.load_global'] or ops['eco.store_global']: feats.add('eco.global')
    if ops['eco.joinpoint'] or ops['eco.jump']: feats.add('joinpoint')
    if re.search(r'!eco\.span|eco\.span\.(?!length)|eco\.string\.utf8|eco\.bytes\.',body): feats.add('span/bytes')
    if re.search(r'func\.func\s+private\s+@(?!Elm_Kernel_)\w+\([^)]*\)[^{\n]*$',body,re.M): feats.add('extern-decl')
    if re.search(r'func\.func\s+private\s+@Elm_Kernel_',body): feats.add('elm-kernel-decl')
    if re.search(r'!eco\.(agg|ptr|struct|tuple|word)',body) or any(o.startswith('eco.value.') and o!='eco.value.eq' for o in ops): feats.add('ssa-aggregate')
    if re.search(r'func\.func[^{]*->\s*\(',body): feats.add('multi-result')
    other=sorted(o for o in ops if o not in SUP and o not in ('func.return','func.call','eco.joinpoint','eco.jump','eco.load_global','eco.store_global') and not o.startswith('llvm.') and not o.startswith('eco.span.') and not o.startswith('eco.bytes.') and not o.startswith('eco.string.utf8'))
    for o in other: feats.add('op:'+o)
    r['ops']=dict(ops); r['feats']=sorted(feats)
    rows.append(r)
json.dump(rows,open('/tmp/jvm2/rc/census.json','w'),indent=1)
A=[r for r in rows if r['kind']=='A']
c=collections.Counter(f for r in A for f in r['feats'])
for k,v in c.most_common(): print(v,k)
print('A with no feats',sum(1 for r in A if not r['feats']))
