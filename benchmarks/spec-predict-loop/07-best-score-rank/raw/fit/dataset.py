#!/usr/bin/env python3
"""dataset.py: offer-level rows of 05b's speculation graphs replayed on a run's first-call timeline.

Library: rows(G, events_csv) -> list of dicts, one per (anchor, offered unit) the first time the unit is offered,
with features known at offer time and labels (called later; seconds until its first call).

05b's graphs (EcoUnitPlan.cpp buildSpeculationRefs): depth 1 from a published unit: every edge kind, wrapper-only
units transparent, plus the wrapper-only units it refers to itself when at most 32 of them (near wrappers); deeper:
Call edges only, wrapper-only transparent. Offers are replayed statically as if every offered unit were held
(reach 3): depth 1 from each first-called unit, depth 2-3 through the deep graph.
"""
import csv, math, re
from collections import defaultdict

NEAR_LIMIT = 32
REACH = 3
GEN = '__closure_wrapper_'
SAT = '__closure_sat_'
CTOR = re.compile(r'(?:^|_)([A-Z][A-Za-z0-9]*)_\$_\d+$')


def unit_kinds(G):
    names, members = G['names'], G['members']
    U = len(members)
    wonly = [0] * U
    gen = [0] * U
    cat = [''] * U
    for u in range(U):
        ms = [names[m] for m in members[u]]
        if ms and all(n.startswith(GEN) or n.startswith(SAT) for n in ms):
            wonly[u] = 1
            gen[u] = int(any(n.startswith(GEN) for n in ms))
            cat[u] = 'wgen' if gen[u] else 'wsat'
            continue
        # the head is the first member
        h = ms[0] if ms else ''
        hi = members[u][0] if ms else None
        if hi is not None and G['caf'][hi]:
            cat[u] = 'caf'
        elif h.startswith('CafHoist_'):
            cat[u] = 'cafhoist'
        elif CTOR.search(h) and not h.startswith('_'):
            cat[u] = 'ctor'
        elif '_lambda_' in h:
            cat[u] = 'lambda'
        elif h.startswith('_tail_') or h.startswith('__eco_'):
            cat[u] = 'helper'
        elif h.startswith(GEN) or h.startswith(SAT):
            cat[u] = 'wmixed'
        else:
            cat[u] = 'func'
    return wonly, gen, cat


def graphs(G):
    """-> g1[u] = {v: how} (how: 'call', 'addr', 'wrap' (through a wrapper-only unit), 'near'), deep[u] = set."""
    refs, kinds = G['refs'], G['kinds']
    U = len(refs)
    wonly, _, _ = G['_wk']
    g1, deep = [], []
    for u in range(U):
        near = [r for r in refs[u] if wonly[r] and r != u]
        keep = len(near) <= NEAR_LIMIT
        out = {}
        if keep:
            for r in near:
                out[r] = 'near'
        seen = {u}
        work = []
        for r in refs[u]:
            if r in seen:
                continue
            seen.add(r)
            if not wonly[r]:
                m = kinds[u].get(r, 0)
                out.setdefault(r, 'call' if m & 1 else 'addr')
            else:
                work.append(r)
        while work:
            r = work.pop()
            for t in refs[r]:
                if t in seen:
                    continue
                seen.add(t)
                if wonly[t]:
                    work.append(t)
                else:
                    out.setdefault(t, 'wrap')
        g1.append(out)
        # deep: Call edges only, transparent
        d = set()
        seen = {u}
        work = [r for r, m in kinds[u].items() if m & 1]
        for r in work:
            seen.add(r)
        while work:
            r = work.pop()
            if not wonly[r]:
                d.add(r)
                continue
            for t, m in kinds[r].items():
                if m & 1 and t not in seen:
                    seen.add(t)
                    work.append(t)
        deep.append(d)
    return g1, deep


def prepare(G):
    G['_wk'] = unit_kinds(G)
    G['_g1'], G['_deep'] = graphs(G)
    U = len(G['refs'])
    fanin = [0] * U
    for u in range(U):
        for v in G['refs'][u]:
            fanin[v] += 1
    G['_fanin'] = fanin
    # strongest incoming reference over the whole graph: 2 a direct call from a unit that is not
    # wrapper-only, 1 any reference from a wrapper-only unit (a closure target), 0 otherwise (address only)
    wonly = G['_wk'][0]
    inkind = [0] * U
    for u in range(U):
        for v, m in G['kinds'][u].items():
            if not wonly[u] and m & 1:
                inkind[v] = 2
            elif wonly[u]:
                inkind[v] = max(inkind[v], 1)
    G['_inkind'] = inkind
    return G


def first_calls(events_csv):
    """-> list of (time, unit, kind) in request order: start units at 0 (anchor 0), then first calls."""
    out = []
    lines = [l for l in open(events_csv) if not l.startswith('#')]
    main_t = None
    for r in csv.DictReader(lines):
        t = r['trigger']
        if t == 'start':
            out.append((0.0, int(r['unit']), 'start'))
        elif t == 'main':
            main_t = float(r['request_s'])
        elif t.startswith('call:'):
            out.append((float(r['request_s']), int(r['unit']), 'call'))
    out.sort(key=lambda x: (x[0], x[2] != 'start'))
    return out, main_t


def rows(G, events_csv, run):
    g1, deep = G['_g1'], G['_deep']
    wonly, gen, cat = G['_wk']
    ops, fanin = G['ops'], G['_fanin']
    calls, main_t = first_calls(events_csv)
    called_at = {}
    for t, u, _ in calls:
        called_at.setdefault(u, t)
    published = set()
    pubfan = defaultdict(int)   # published units referring to v (full refs)
    offered = set()
    out = []
    anchor = 0
    for t, u, k in calls:
        if u in published:
            continue
        published.add(u)
        for v in G['refs'][u]:
            pubfan[v] += 1
        a = anchor if k == 'start' else anchor + 1
        if k != 'start':
            anchor += 1
        # BFS of this anchor's offers
        level = [(v, how, u) for v, how in g1[u].items()]
        depth = 1
        local = set()
        while level and depth <= REACH:
            nxt = []
            for v, how, p in level:
                if v in local or v in published or v in offered:
                    continue
                if called_at.get(v, 1e18) <= t:
                    continue
                local.add(v)
                ct = called_at.get(v)
                out.append(dict(run=run, anchor=a, t=t, depth=depth, src=p, unit=v, how=how, cat=cat[v],
                                ops=ops[v], fanin=fanin[v], pubfan=pubfan[v], fanout=len(G['refs'][v]), inkind=G['_inkind'][v],
                                label=int(ct is not None and ct > t), dt=(ct - t) if ct is not None else None))
                for w in deep[v]:
                    nxt.append((w, 'call', v))
            level = nxt
            depth += 1
        offered |= local
    return out
