#!/usr/bin/env python3
"""Collects the replays' TSV rows and adds an estimate of what the same would cost in Elm compiled by Eco.
usage: table.py [precise]"""
import glob,sys,re,os
L='/tmp/ic/scale/logs/'+('precise/' if 'precise' in sys.argv else '')
C='a b input retr new dead d2 d3 d4 tsolve e true opened dirty tkeys tcode mb lookups unitspecs ring rewrite wmb ms missed ringA specB needAll pages unew ugone stale'.split()
rows=[]
for f in sorted(glob.glob(L+'replay-*-fwd.log')+glob.glob(L+'replay-*-back.log')):
    for l in open(f):
        if l.startswith('TSV'):
            v=l.rstrip('\n').split('\t')[1:]; r={k:(x if k in 'ab' else float(x)) for k,x in zip(C,v)}
            c=f.replace('.log','-cold.log'); m=re.search(r'TOTAL ([0-9.]+)',open(c).read()) if os.path.exists(c) else None
            r['cold']=float(m.group(1)) if m else 0
            r['id']=(r['b'] if r['a']=='base' else r['a'])+('' if r['a']=='base' else ' undone'); rows.append(r)
# Rates. ms. Elm: logs/quiet*.log (medians). Compiler: base/nl-e1.log and dumps/base (phases over the number of specs).
RES=136         # graph pread+decode 55, name index 18, two marks 15, call cycles 48 (logs/quiet2.log, medians of 5)
PAGE=.043        # one index page read and decoded
SHARD=10         # one MB of unit shard decoded
WR=10            # one MB of shard encoded (taken as equal to decoding: ESTIMATE)
NODE=2500/58387  # one node out of the store: state file load / specs
PASS=(2100+816+2600+650)/46429  # representation, inline, global optimization, prune: per spec with a node
DIG=14400/57332  # digests of one rebuilt spec as StageDump makes them (plan part 05, "For the later pass")
SLICE=1900/46429; GEN=(1500+430+90+6300)/46429   # slices; node generation, lambdas, sorting, encoding (clean build)
def est(r):
    book=RES+r['pages']*PAGE+(r['mb']-2.72-r['pages']*.004096)*SHARD+r['wmb']*WR+r['e']*DIG
    work=r['needAll']*(NODE+PASS)+(r['e']+r['specB'])*SLICE+r['specB']*GEN
    return book,work
print('%-15s %5s %5s %5s | %5s %5s %5s | %5s %5s %5s %5s %5s | %6s %6s %6s | %5s %5s | %6s %6s | %6s %6s %3s %3s'%('edit','input','new','dead','dirty','ringA','true','open','dirty','keys','code','over','MB','facts','pages','msWrm','msCld','need','wrMB','book_s','work_s','mis','stl'))
rows.sort(key=lambda r:(' undone' in r['id'],r['needAll']))
for r in rows:
    b,w=est(r)
    print('%-15s %5d %5d %5d | %5d %5d %5d | %5d %5d %5d %5d %5d | %6.2f %6d %6d | %5.0f %5.0f | %6d %6.2f | %6.2f %6.2f %3d %3d %s'%(r['id'],r['input'],r['new'],r['dead'],r['e'],r['ringA'],r['true'],r['opened'],r['dirty'],r['tkeys'],r['tcode'],r['dirty']-r['tkeys'],r['mb'],r['lookups'],r['pages'],r['ms'],r['cold'],r['needAll'],r['wmb'],b/1000,w/1000,r['missed'],r['stale'],'growth' if r['dead']==0 and r['ugone']==0 else 'removes'))
for g in ('growth','removes'):
    x=[r for r in rows if (r['dead']==0 and r['ugone']==0)==(g=='growth')]
    if not x: continue
    q=lambda k:sorted(r[k] for r in x); s=lambda k:'%s %g/%g/%g'%(k,q(k)[len(x)//2],q(k)[min(len(x)-1,int(.9*len(x)))],q(k)[-1])
    print(g,len(x),'(median/p90/max):',', '.join(s(k) for k in ('e','opened','dirty','tkeys','mb','lookups','needAll')))
