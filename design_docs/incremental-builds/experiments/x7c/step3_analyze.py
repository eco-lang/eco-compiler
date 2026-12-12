#!/usr/bin/env python3
"""X7c step 3: churn of settled rows under edits (option (a), link-time settle with early cutoff).

Usage: step3_analyze.py <step3 dir> base e1 e2 ...   (base2 used as a noise control if present)

Reads <dir>/<e>.small.jsonl (sxr/sxg lines) and the per-function comparisons
<dir>/cmp/<e>.global.json and <dir>/cmp/<e>.off.json (mlir_funcs.py --json, base vs edit).
"""
import sys, json, collections, os

def load(path):
    rows = collections.defaultdict(collections.Counter)   # (tag, global, in) -> Counter(out)
    rowOwners = collections.defaultdict(set)
    groups = {}                                            # (tag, group) -> (union, {owner: partial})
    for line in open(path):
        if line.startswith('["sxr"'):
            _, tag, g, owners, inn, out = json.loads(line)
            rows[(tag, g, inn)][out] += 1
            rowOwners[(tag, g, inn)] |= set(owners)
        elif line.startswith('["sxg"'):
            _, tag, grp, union, parts = json.loads(line)
            groups[(tag, grp)] = (union, {o: p for o, p in parts})
    return rows, rowOwners, groups

def written(rows):
    return {k for k, c in rows.items() if any(o != k[2] for o in c)}

def cmp_edit(b, e):
    brows, bown, bgr = b
    erows, eown, egr = e
    res = {}
    keys = set(brows) | set(erows)
    same_in = [k for k in keys if k in brows and k in erows]
    res['rows_added'] = sum(1 for k in keys if k not in brows)
    res['rows_removed'] = sum(1 for k in keys if k not in erows)
    changed = [k for k in same_in if brows[k] != erows[k]]
    res['rows_result_changed'] = len(changed)
    res['rows_result_changed_by_tag'] = dict(collections.Counter(k[0] for k in changed))
    # written rows (either side) whose result changed or that appeared/disappeared
    wb, we = written(brows), written(erows)
    res['written_rows_base'] = len(wb)
    res['written_rows_edit'] = len(we)
    res['written_rows_churned'] = len({k for k in (wb | we) if brows.get(k) != erows.get(k)})
    res['changed_examples'] = [(k[0], k[1]) for k in changed[:8]]
    gk = set(bgr) | set(egr)
    uchanged = [g for g in gk if g in bgr and g in egr and bgr[g][0] != egr[g][0]]
    res['groups'] = len(gk)
    res['groups_added'] = sum(1 for g in gk if g not in bgr)
    res['groups_removed'] = sum(1 for g in gk if g not in egr)
    res['groups_union_changed'] = len(uchanged)
    res['groups_union_changed_list'] = sorted(uchanged)[:20]
    # owners whose partial changed (in groups present on both sides)
    pch = collections.Counter()
    pch_groups = 0
    pch_but_union_same = 0
    owner_set = set()
    for g in gk:
        if g in bgr and g in egr:
            pb, pe = bgr[g][1], egr[g][1]
            os_ = {o for o in set(pb) | set(pe) if pb.get(o) != pe.get(o)}
            if os_:
                pch_groups += 1
                owner_set |= os_
                if bgr[g][0] == egr[g][0]:
                    pch_but_union_same += 1
                for o in os_:
                    pch[g[0]] += 1
    res['groups_partial_changed'] = pch_groups
    res['groups_partial_changed_union_same'] = pch_but_union_same
    res['owner_partials_changed'] = sum(pch.values())
    res['owners_with_changed_partial'] = sorted(owner_set)[:20]
    res['n_owners_with_changed_partial'] = len(owner_set)
    return res

def mlir(d, e, mode):
    p = os.path.join(d, 'cmp', f'{e}.{mode}.json')
    if not os.path.exists(p):
        return None
    return json.load(open(p))

def main():
    d = sys.argv[1]
    names = sys.argv[2:]
    data = {n: load(os.path.join(d, n + '.small.jsonl')) for n in names}
    base = data[names[0]]
    out = {}
    for n in names[1:]:
        r = cmp_edit(base, data[n])
        g, o = mlir(d, n, 'global'), mlir(d, n, 'off')
        if g and o:
            gg, og = set(g['L1']['groupList']), set(o['L1']['groupList'])
            r['mlir_dirty_groups_global'] = len(gg)
            r['mlir_dirty_funcs_global'] = g['L1']['changedA'] + g['L1']['changedB']
            r['mlir_dirty_groups_off'] = len(og)
            r['mlir_dirty_modules_global'] = g['L1']['modules']
            r['settle_induced_groups'] = sorted(gg - og)
            r['off_only_groups'] = sorted(og - gg)
            g2, o2 = set(g['L2']['groupList']), set(o['L2']['groupList'])
            r['L2_dirty_groups_global'] = len(g2)
            r['L2_settle_induced_groups'] = sorted(g2 - o2)
        out[n] = r
    json.dump(out, open(os.path.join(d, 'step3-result.json'), 'w'), indent=1)
    hdr = ['edit', 'rows+', 'rows-', 'resChg', 'wrChurn', 'grpU', 'grpP', 'grpP=U', 'ownP', 'dirtyG', 'dirtyFn', 'dirtyOff', 'settleInd', 'L2dirty', 'L2settleInd']
    print('\t'.join(hdr))
    for n, r in out.items():
        print('\t'.join(str(x) for x in [n, r['rows_added'], r['rows_removed'], r['rows_result_changed'], r['written_rows_churned'],
                                          r['groups_union_changed'], r['groups_partial_changed'], r['groups_partial_changed_union_same'],
                                          r['n_owners_with_changed_partial'],
                                          r.get('mlir_dirty_groups_global'), r.get('mlir_dirty_funcs_global'), r.get('mlir_dirty_groups_off'),
                                          len(r.get('settle_induced_groups', [])), r.get('L2_dirty_groups_global'), len(r.get('L2_settle_induced_groups', []))]))

main()
