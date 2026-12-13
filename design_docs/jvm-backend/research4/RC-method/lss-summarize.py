#!/usr/bin/env python3
"""Summarise the LSS / AbiCloning / gencall reports in out/*.err and the
papExtend call kinds in out/*.gen.txt into lss-summary.tsv (one row per
program plus TOTAL)."""
import re, sys, glob, os, collections

W = '/tmp/jvm4/rc/lss'

def kv(s):
    d = {}
    for tok in s.split():
        if '=' not in tok:
            continue
        k, v = tok.rsplit('=', 1)
        try:
            d[k] = int(v)
        except ValueError:
            pass
    return d

def parse_err(path):
    r = {}
    for l in open(path, errors='replace'):
        l = l.rstrip('\n')
        if l.startswith('lss globalopt:'):
            m = re.search(r'devirtPost\(fn/ctor/noSpec/ambiguous\)=(\d+)/(\d+)/(\d+)/(\d+)', l)
            g = kv(l.replace('(', ' ').replace('[', ' ').replace(']', ' ').replace(')', ' '))
            g['devirtFn'], g['devirtCtor'], g['devirtNoSpec'], g['devirtAmb'] = map(int, m.groups())
            r['go'] = g
        elif l.startswith('lss census multiSetSites'):
            r['multi'] = {int(a): int(b) for a, b in re.findall(r'(\d+)->(\d+)', l.split(':', 1)[1])}
        elif l.startswith('lss census topSiteShapes'):
            r['top'] = kv(l.split(':', 1)[1])
        elif l.startswith('lss census varSiteShapes'):
            r['var'] = kv(l.split(':', 1)[1])
        elif l.startswith('lss census instQual noInstance GUARD TOTALS'):
            r['guard'] = kv(l.split('):', 1)[1])
        elif l.startswith('lss gencall:'):
            r['gencall'] = kv(l.split(':', 1)[1].replace(':', '_'))
        elif l.startswith('coverage:'):
            r['cov'] = kv(l)
        elif l.startswith('ledger:'):
            r['ledger'] = kv(l)
    return r

def parse_mlir(path):
    kinds = collections.Counter(); reasons = collections.Counter()
    if not os.path.exists(path):
        return kinds, reasons
    for l in open(path, errors='replace'):
        if '"eco.papExtend"' not in l:
            continue
        m = re.search(r'_call_kind = "([a-z_]+)"', l)
        kinds[m.group(1) if m else '(none)'] += 1
        m = re.search(r'_gencall_reason = (\d+)', l)
        if m:
            reasons[m.group(1)] += 1
    return kinds, reasons

INDIRECT_EXCL = ('kernel', 'global')  # callee shapes that are direct calls, not calls through a value

def row(name, r, kinds, reasons):
    go = r.get('go', {})
    guard = r.get('guard', {})
    multi = r.get('multi', {})
    top = r.get('top', {}); var = r.get('var', {})
    stamped = go.get('dispatchUpgraded', 0) + go.get('stampedPapPrefix', 0) + go.get('stampedPapGlobal', 0) + go.get('stampedStaged', 0)
    devirt = go.get('devirtFn', 0) + go.get('devirtCtor', 0)
    g2global = guard.get('g2global', 0)
    noinst_ind = go.get('declinedNoInstance', 0) - g2global
    declined_ind = go.get('declinedBlocked', 0) + noinst_ind + go.get('declinedShape', 0) + go.get('declinedAbiMismatch', 0) + go.get('declinedBodyMismatch', 0)
    k1 = stamped + devirt + declined_ind
    k2 = multi.get(2, 0)
    k3_4 = sum(v for k, v in multi.items() if 3 <= k <= 4)
    k5_8 = sum(v for k, v in multi.items() if 5 <= k <= 8)
    kgt8 = sum(v for k, v in multi.items() if k > 8)
    kempty = multi.get(0, 0)
    topI = sum(v for k, v in top.items() if k not in INDIRECT_EXCL)
    varI = sum(v for k, v in var.items() if k not in INDIRECT_EXCL)
    total = k1 + k2 + k3_4 + k5_8 + kgt8 + kempty + topI + varI
    gc = r.get('gencall', {})
    def gsum(prefix):
        return sum(v for k, v in gc.items() if k.startswith(prefix + '_'))
    pct = lambda x: ('%.1f' % (100.0 * x / total)) if total else '-'
    return collections.OrderedDict([
        ('program', name), ('sites_indirect', total),
        ('k1', k1), ('k1%', pct(k1)), ('k2', k2), ('k2%', pct(k2)), ('k3_4', k3_4), ('k5_8', k5_8), ('k_gt8', kgt8),
        ('k0', kempty), ('top', topI), ('top%', pct(topI)), ('var', varI), ('var%', pct(varI)),
        ('stamped', stamped), ('stamped%ofK1', ('%.1f' % (100.0 * (stamped + devirt) / k1)) if k1 else '-'),
        ('dispatchUpgraded', go.get('dispatchUpgraded', 0)), ('stampedPapPrefix', go.get('stampedPapPrefix', 0)),
        ('stampedPapGlobal', go.get('stampedPapGlobal', 0)), ('stampedStaged', go.get('stampedStaged', 0)),
        ('devirtFnCtor', devirt), ('declBlocked', go.get('declinedBlocked', 0)), ('declNoInstance_indirect', noinst_ind),
        ('declShape', go.get('declinedShape', 0)), ('declAbi', go.get('declinedAbiMismatch', 0)), ('declBody', go.get('declinedBodyMismatch', 0)),
        ('g2global_direct', g2global), ('top_kernel+global', sum(top.get(k, 0) for k in INDIRECT_EXCL)),
        ('var_kernel+global', sum(var.get(k, 0) for k in INDIRECT_EXCL)),
        ('gencall_segunk', gsum('segunk')), ('gencall_generic', gsum('generic')),
        ('gc_lssExact', gsum('lssExact')), ('gc_lssOver', gsum('lssOver')), ('gc_lssUnder', gsum('lssUnder')),
        ('gc_lssTop', gsum('lssTop')), ('gc_lssVar', gsum('lssVar')), ('gc_lssPartial', gsum('lssPartial')),
        ('gc_lssUnresolved', gsum('lssUnresolved')), ('gc_lssDisagree', gsum('lssDisagree')), ('gc_lssEmpty', gsum('lssEmpty')),
        ('pe_total', sum(kinds.values())), ('pe_singleton_fast', kinds.get('singleton_fast', 0)),
        ('pe_direct_known_seg', kinds.get('direct_known_segmentation', 0)), ('pe_seg_unknown', kinds.get('segmentation_unknown', 0)),
        ('pe_generic_apply', kinds.get('generic_apply', 0)), ('pe_no_kind', kinds.get('(none)', 0)),
        ('pe_reasons', ' '.join('%s:%d' % kv_ for kv_ in sorted(reasons.items()))),
        ('cov_positions', r.get('cov', {}).get('positions', 0)), ('cov_k1', r.get('cov', {}).get('k1', 0)),
        ('cov_kN', r.get('cov', {}).get('kN', 0)), ('cov_var', r.get('cov', {}).get('var', 0)), ('cov_top', r.get('cov', {}).get('top', 0)),
        ('cov_part', r.get('cov', {}).get('part', 0)),
    ])

rows = []
for err in sorted(glob.glob(W + '/out/*.err')):
    if err.endswith('.gen.err'):
        continue
    name = os.path.basename(err)[:-4]
    r = parse_err(err)
    if 'go' not in r:
        continue
    kinds, reasons = parse_mlir(W + '/out/' + name + '.gen.txt')
    rows.append(row(name, r, kinds, reasons))

tot = collections.OrderedDict()
for k in rows[0]:
    if k == 'program':
        tot[k] = 'TOTAL'
    elif k.endswith('%') or k.endswith('%ofK1') or k == 'pe_reasons':
        tot[k] = ''
    else:
        tot[k] = sum(r[k] for r in rows)
t = tot['sites_indirect']
for k, base in (('k1%', 'k1'), ('k2%', 'k2'), ('top%', 'top'), ('var%', 'var')):
    tot[k] = '%.1f' % (100.0 * tot[base] / t)
tot['stamped%ofK1'] = '%.1f' % (100.0 * (tot['stamped'] + tot['devirtFnCtor']) / tot['k1'])
rc = collections.Counter()
for r in rows:
    for tok in r['pe_reasons'].split():
        a, b = tok.split(':'); rc[a] += int(b)
tot['pe_reasons'] = ' '.join('%s:%d' % x for x in sorted(rc.items()))
rows.append(tot)
with open(W + '/lss-summary.tsv', 'w') as f:
    f.write('\t'.join(rows[0].keys()) + '\n')
    for r in rows:
        f.write('\t'.join(str(v) for v in r.values()) + '\n')
print(open(W + '/lss-summary.tsv').read())
