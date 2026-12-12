#!/usr/bin/env python3
"""RA-shapes, section 4: layout statistics over text MLIR (ecoc --emit=mlir dumps).

Usage:
  python3 -I shape_stats.py OUT_PREFIX FILE.mlir [FILE.mlir ...]
  python3 -I shape_stats.py OUT_PREFIX --list LISTFILE      (one path per line)

Each input is the text dump of one program's bytecode (`ecoc --emit=mlir x.mlir 2> x.txt`;
the corpus already has them as <Test>.ecoc.mlir). eco-jvmc runs no pass before lowering
(EcoJvmDriver.cpp parses and verifies only), so the dump is exactly what the JVM lowering sees.

Slot-kind letters follow JVM descriptors: L boxed (kind 0), J Int (1), D Float (2), I Char (3).

Outputs:
  OUT_PREFIX-programs.tsv   one row per program
  OUT_PREFIX-layouts.tsv    one row per (family, signature): programs using it, construct sites
  OUT_PREFIX-summary.txt    totals, distinct counts, shares, projection-recovery table
"""
import json
import os
import re
import sys
from collections import Counter, defaultdict
from multiprocessing import Pool

KIND_OF_TYPE = {"i64": "J", "f64": "D", "i32": "I"}
KIND_OF_NUM = {"0": "L", "1": "J", "2": "D", "3": "I"}
KIND_OF_LOGICAL = {"i": "J", "f": "D", "c": "I", "v": "L"}

RE_FUNC = re.compile(r"^\s*func\.func\s+(?:private\s+|public\s+)?@([^\s(]+)\((.*?)\)\s*(?:->\s*(.*?))?\s*(?:attributes\s*\{(.*)\})?\s*\{?\s*$")
RE_LPT = re.compile(r'eco\.logical_param_types\s*=\s*\[([^\]]*)\]')
RE_LRT = re.compile(r'eco\.logical_result_types\s*=\s*\[([^\]]*)\]')
RE_OP = re.compile(r'^\s*(?:(%[\w$.\-]+)(?::(\d+))?\s*=\s*)?"?(eco\.[\w.]+|func\.call|scf\.\w+|arith\.\w+)"?')
RE_SIG = re.compile(r":\s*\(?([^()]*?)\)?\s*->\s*\(?([^()]*?)\)?\s*$")
RE_OPERANDS_CUSTOM = re.compile(r"eco\.[\w.]+\s*\(?((?:%[\w$.\-#]+(?:\s*,\s*)?)*)")
RE_SLOT_KINDS = re.compile(r"slot_kinds\s*=\s*(?:array<i8(?::\s*([0-9,\s]*))?>|\[([0-9,\s]*)\])")
RE_TAG = re.compile(r"\btag\s*=\s*(\d+)")
RE_CTOR = re.compile(r'constructor\s*=\s*"([^"]*)"')
RE_INDEX = re.compile(r"%[\w$.\-]+\[(\d+)\]")
RE_FUNCTION = re.compile(r"\bfunction\s*=\s*@([^\s,}>]+)")
RE_CALLEE = re.compile(r"\bcallee\s*=\s*@([^\s,}>]+)")
RE_FUNCTIONS = re.compile(r"\bfunctions\s*=\s*\[([^\]]*)\]")
RE_GROUP_KINDS = re.compile(r"slot_kinds\s*=\s*\[((?:array<i8(?::[0-9,\s]*)?>\s*,?\s*)*)\]")
RE_ARRAY_I8 = re.compile(r"array<i8(?::\s*([0-9,\s]*))?>")
RE_IN_KINDS = re.compile(r"in_kinds\s*=\s*array<i64(?::\s*([0-9,\s]*))?>")
RE_RESULT_KIND = re.compile(r"\bresult_kind\s*=\s*(\d+)")
RE_KIND = re.compile(r"<kind\s*=\s*(\d+)>|\bkind\s*=\s*(\d+)\s*:\s*i64")
RE_CASE_KIND = re.compile(r'case_kind\s*=\s*"(\w+)"')
RE_FIELD_COUNT = re.compile(r"field_count\s*=\s*(\d+)")
RE_SIZE = re.compile(r"\bsize\s*=\s*(\d+)")
RE_IS_UNBOXED = re.compile(r"is_unboxed\s*=\s*true")
RE_ARGTYPEIDS = re.compile(r"arg_type_ids")


def kinds_of_types(tys):
    return "".join(KIND_OF_TYPE.get(t.strip(), "L") for t in tys if t.strip())


def split_types(s):
    s = s.strip()
    if not s:
        return []
    return [t.strip() for t in s.split(",")]


def parse_logical(s):
    """'record:3:i:v:v' -> ('record', 'JLL'); returns None for value/primitive."""
    s = s.strip().strip('"')
    parts = s.split(":")
    try:
        if parts[0] == "record":
            return ("record", "".join(KIND_OF_LOGICAL[k] for k in parts[2:]))
        if parts[0] == "tuple2":
            return ("tuple2", "".join(KIND_OF_LOGICAL[k] for k in parts[1:3]))
        if parts[0] == "tuple3":
            return ("tuple3", "".join(KIND_OF_LOGICAL[k] for k in parts[1:4]))
        if parts[0] == "custom":
            return ("custom", parts[1] + ":" + "".join(KIND_OF_LOGICAL[k] for k in parts[3:]))
        if parts[0] == "cons":
            return ("cons", KIND_OF_LOGICAL[parts[1]])
    except (KeyError, IndexError):
        return None
    return None


def parse_str_list(s):
    return [x.strip().strip('"') for x in s.split(",")] if s.strip() else []


def first_pass(path):
    """Function name -> (param logical list, result logical list)."""
    out = {}
    with open(path, encoding="utf-8", errors="replace") as fh:
        for line in fh:
            if "func.func" not in line:
                continue
            m = re.search(r"func\.func\s+(?:private\s+|public\s+)?@([^\s(]+)", line)
            if not m:
                continue
            lp = RE_LPT.search(line)
            lr = RE_LRT.search(line)
            out[m.group(1)] = (parse_str_list(lp.group(1)) if lp else None,
                               parse_str_list(lr.group(1)) if lr else None)
    return out


def type_table_records(line):
    """Distinct record layouts in the type table: by kinds and by (name, kind)."""
    res = {"by_kinds": set(), "by_names": set(), "n_record_types": 0}

    def grab(name):
        m = re.search(name + r"\s*=\s*(\[.*?\]\])", line)
        return json.loads(m.group(1)) if m else []

    try:
        types = grab("types")
        fields = grab("fields")
        ms = re.search(r'strings\s*=\s*(\[.*?\])\s*,\s*type_meta', line)
        strings = json.loads(ms.group(1)) if ms else []
    except Exception:
        return res
    prim = {}
    for t in types:
        if len(t) >= 3 and t[1] == 0:
            prim[t[0]] = {0: "J", 1: "D", 2: "I"}.get(t[2], "L")
    for t in types:
        if len(t) >= 4 and t[1] == 3:
            res["n_record_types"] += 1
            first, cnt = t[2], t[3]
            fs = fields[first:first + cnt]
            ks = "".join(prim.get(f[1], "L") for f in fs)
            names = tuple((strings[f[0]] if 0 <= f[0] < len(strings) else "?", prim.get(f[1], "L")) for f in fs)
            res["by_kinds"].add(ks)
            res["by_names"].add(names)
    return res


def analyse(args):
    path, funcs_global = args
    funcs = first_pass(path) if funcs_global is None else funcs_global
    st = {
        "path": path,
        "layouts": defaultdict(Counter),  # family -> signature -> construct sites
        "proj": Counter(),                # (family, how) -> n
        "proj_result": Counter(),         # (family, resultkind) -> n
        "counts": Counter(),
        "closure_targets": {},            # target -> capture sig
        "closure_sigs": Counter(),
        "max_record": 0, "max_custom": 0,
        "tt": None,
        "ctor_ident": Counter(),          # (ctor, tag, kinds) -> sites
    }
    L = st["layouts"]
    C = st["counts"]
    # SSA names are unique per function only up to sibling regions: the printer reuses a
    # name in sibling regions of one eco.case, so definitions are kept in a stack of scopes,
    # one per open region, and looked up innermost first.
    scopes = [{}]
    cur_lp = None

    class Defs:
        def get(self, k):
            for sc in reversed(scopes):
                if k in sc:
                    return sc[k]
            return None

        def __setitem__(self, k, v):
            scopes[-1][k] = v

    defs = Defs()
    pending_push = False
    with open(path, encoding="utf-8", errors="replace") as fh:
        for line in fh:
            if pending_push:
                scopes.append({})
            s = line.strip()
            # an op line that opens a region: its result belongs to the outer scope, the
            # region's values to a new one, pushed before the next line
            pending_push = s.endswith("{") and not s.startswith("}") and not s.startswith("func.func")
            if s.startswith("}"):
                if len(scopes) > 1:
                    scopes.pop()
                if s.endswith("{"):
                    scopes.append({})
                continue
            if s.startswith("func.func"):
                m = re.search(r"func\.func\s+(?:private\s+|public\s+)?@([^\s(]+)", s)
                scopes[:] = [{}]
                cur_lp = None
                if m:
                    lp = funcs.get(m.group(1), (None, None))[0]
                    cur_lp = lp
                    if lp:
                        for i, lt in enumerate(lp):
                            p = parse_logical(lt)
                            if p:
                                defs["%arg" + str(i)] = ("arg",) + p
                continue
            if s.startswith("eco.type_table") and st["tt"] is None:
                st["tt"] = type_table_records(s)
                continue
            m = RE_OP.match(line)
            if not m:
                continue
            res, nres, op = m.group(1), m.group(2), m.group(3)
            if not op.startswith("eco."):
                continue
            sig = RE_SIG.search(s)
            in_tys = split_types(sig.group(1)) if sig else []
            out_tys = split_types(sig.group(2)) if sig else []
            if op == "eco.construct.record":
                mk = RE_SLOT_KINDS.search(s)
                ks = "".join(KIND_OF_NUM[k.strip()] for k in (mk.group(1) or mk.group(2) or "").split(",") if k.strip()) if mk else kinds_of_types(in_tys)
                L["record"][ks] += 1
                st["max_record"] = max(st["max_record"], len(ks))
                C["construct.record"] += 1
                C["prim_into_heap"] += sum(1 for k in ks if k != "L")
                if res:
                    defs[res] = ("construct", "record", ks)
            elif op == "eco.construct.custom" or op == "eco.make.custom":
                mk = RE_SLOT_KINDS.search(s)
                ks = "".join(KIND_OF_NUM[k.strip()] for k in (mk.group(1) or mk.group(2) or "").split(",") if k.strip()) if mk else kinds_of_types(in_tys)
                tag = RE_TAG.search(s)
                tag = tag.group(1) if tag else "?"
                ctor = RE_CTOR.search(s)
                ctor = ctor.group(1) if ctor else "?"
                L["custom"][ks] += 1
                L["custom_tagged"][tag + ":" + ks] += 1
                st["ctor_ident"][(ctor, tag, ks)] += 1
                st["max_custom"] = max(st["max_custom"], len(ks))
                C["construct.custom"] += 1
                C["prim_into_heap"] += sum(1 for k in ks if k != "L")
                if res:
                    defs[res] = ("construct", "custom", tag + ":" + ks)
            elif op in ("eco.construct.tuple2", "eco.construct.tuple3"):
                fam = op.split(".")[-1]
                ks = kinds_of_types(in_tys)
                L[fam][ks] += 1
                C["construct." + fam] += 1
                C["prim_into_heap"] += sum(1 for k in ks if k != "L")
                if res:
                    defs[res] = ("construct", fam, ks)
            elif op == "eco.construct.list":
                ks = kinds_of_types(in_tys[:1])
                L["cons"][ks] += 1
                C["construct.list"] += 1
                C["prim_into_heap"] += sum(1 for k in ks if k != "L")
                if res:
                    defs[res] = ("construct", "cons", ks)
            elif op.startswith("eco.project.") and op != "eco.project.closure":
                fam = {"eco.project.record": "record", "eco.project.custom": "custom",
                       "eco.project.tuple2": "tuple2", "eco.project.tuple3": "tuple3",
                       "eco.project.list_head": "cons", "eco.project.list_tail": "cons_tail"}[op]
                C[op] += 1
                rk = KIND_OF_TYPE.get(out_tys[0], "L") if out_tys else "L"
                st["proj_result"][(fam, rk)] += 1
                if rk != "L":
                    C["prim_out_of_heap"] += 1
                if fam in ("cons", "cons_tail"):
                    how = "self" if fam == "cons" else "base-field"
                else:
                    mo = re.search(r"eco\.project\.\w+\s+(%[\w$.\-]+)", s)
                    operand = mo.group(1) if mo else None
                    d = defs.get(operand)
                    if d is None:
                        how = "unknown"
                    elif d[0] == "construct":
                        how = "local-construct" if d[1] == fam else "mismatch"
                    elif d[0] == "arg":
                        how = "param-logical-type" if d[1] == fam else "mismatch"
                    elif d[0] == "call":
                        how = "call-logical-type" if d[1] == fam else "mismatch"
                    else:
                        how = "unknown"
                st["proj"][(fam, how)] += 1
            elif op == "eco.call":
                C["call"] += 1
                mc = RE_CALLEE.search(s)
                if mc and res:
                    lr = funcs.get(mc.group(1), (None, None))[1]
                    if lr:
                        p = parse_logical(lr[0])
                        if p:
                            defs[res] = ("call",) + p
                if mc and mc.group(1).startswith("Elm_Kernel_JsArray_"):
                    C["jsarray_kernel_call"] += 1
                    if re.search(r"_(Int|Float|Char)(_|$)", mc.group(1)):
                        C["jsarray_kernel_call_typed_variant"] += 1
                if mc and (mc.group(1).startswith("Elm_Kernel_") or mc.group(1).startswith("Eco_Kernel_")):
                    C["kernel_call"] += 1
                    C["kernel_call_prim_args"] += sum(1 for t in in_tys if t in KIND_OF_TYPE)
            elif op == "eco.box":
                t = in_tys[0] if in_tys else "?"
                C["box." + t] += 1
            elif op == "eco.unbox":
                t = out_tys[0] if out_tys else "?"
                C["unbox." + t] += 1
            elif op == "eco.get_tag":
                C["get_tag"] += 1
            elif op == "eco.case":
                ck = RE_CASE_KIND.search(s)
                C["case." + (ck.group(1) if ck else "?")] += 1
            elif op == "eco.papCreate":
                C["papCreate"] += 1
                mk = RE_SLOT_KINDS.search(s)
                ks = "".join(KIND_OF_NUM[k.strip()] for k in ((mk.group(1) or mk.group(2) or "") if mk else "").split(",") if k.strip())
                fn = RE_FUNCTION.search(s)
                fn = fn.group(1) if fn else "?"
                if ks:
                    C["papCreate.with_captures"] += 1
                    st["closure_targets"][fn] = ks
                    st["closure_sigs"][ks] += 1
                    C["prim_into_closure"] += sum(1 for k in ks if k != "L")
            elif op == "eco.papCreateGroup":
                C["papCreateGroup"] += 1
                mf = RE_FUNCTIONS.search(s)
                fns = [x.strip().lstrip("@") for x in mf.group(1).split(",")] if mf else []
                mg = RE_GROUP_KINDS.search(s)
                arrs = RE_ARRAY_I8.findall(mg.group(1)) if mg else []
                for fn, a in zip(fns, arrs):
                    ks = "".join(KIND_OF_NUM[k.strip()] for k in a.split(",") if k.strip())
                    st["closure_targets"][fn] = ks
                    st["closure_sigs"][ks] += 1
                    C["prim_into_closure"] += sum(1 for k in ks if k != "L")
            elif op == "eco.papExtend":
                C["papExtend"] += 1
                C["papExtend.prim_args"] += sum(1 for t in in_tys[1:] if t in KIND_OF_TYPE)
                if out_tys and out_tys[0] in KIND_OF_TYPE:
                    C["papExtend.prim_result"] += 1
            elif op == "eco.project.closure":
                C["project.closure"] += 1
                if out_tys and out_tys[0] in KIND_OF_TYPE:
                    C["project.closure.prim"] += 1
            elif op.startswith("eco.list."):
                C[op] += 1
                mi = RE_IN_KINDS.search(s)
                if mi and mi.group(1):
                    for k in mi.group(1).split(","):
                        if k.strip() and k.strip() != "0":
                            C["list_template.prim_in"] += 1
                mr = RE_RESULT_KIND.search(s)
                if mr and mr.group(1) != "0":
                    C["list_template.prim_result"] += 1
                mk = RE_KIND.search(s)
                if mk:
                    k = mk.group(1) or mk.group(2)
                    C["list_copy.kind" + k] += 1
            elif op == "eco.constant":
                C["constant"] += 1
            elif op == "eco.constant.null_cons":
                C["null_cons"] += 1
            elif op == "eco.dbg":
                C["dbg"] += 1
                if RE_ARGTYPEIDS.search(s):
                    C["dbg.typed"] += 1
    # JSON-able
    st["layouts"] = {k: dict(v) for k, v in L.items()}
    st["proj"] = {"%s|%s" % k: v for k, v in st["proj"].items()}
    st["proj_result"] = {"%s|%s" % k: v for k, v in st["proj_result"].items()}
    st["counts"] = dict(C)
    st["closure_sigs"] = dict(st["closure_sigs"])
    st["ctor_ident"] = {"%s|%s|%s" % k: v for k, v in st["ctor_ident"].items()}
    if st["tt"]:
        st["tt"] = {"by_kinds": sorted(st["tt"]["by_kinds"]),
                    "by_names": [list(map(list, x)) for x in st["tt"]["by_names"]],
                    "n_record_types": st["tt"]["n_record_types"]}
    return st


def has_prim(sig):
    return any(c in "JDI" for c in sig.split(":")[-1])


def main():
    prefix = sys.argv[1]
    if sys.argv[2] == "--list":
        files = [l.strip() for l in open(sys.argv[3]) if l.strip()]
    else:
        files = sys.argv[2:]
    jobs = int(os.environ.get("JOBS", "6"))
    with Pool(jobs) as pool:
        results = pool.map(analyse, [(f, None) for f in files], chunksize=4)
    write(prefix, results)


FAMS = ["record", "custom", "custom_tagged", "tuple2", "tuple3", "cons"]


def classes_scheme_a(st, only_prim):
    n = 0
    for fam in ("record", "custom", "tuple2", "tuple3", "cons"):
        for sig in st["layouts"].get(fam, {}):
            if not only_prim or has_prim(sig):
                n += 1
    return n


def write(prefix, results):
    glob = {f: Counter() for f in FAMS}
    progs = {f: Counter() for f in FAMS}
    proj = Counter()
    projr = Counter()
    counts = Counter()
    csigs = Counter()
    targets_total = 0
    targets_prim = 0
    ctor_ident = Counter()
    tt_kinds, tt_names = set(), set()
    n_tt_records = 0
    max_record = max_custom = 0
    rows = []
    for st in results:
        for fam in FAMS:
            for sig, n in st["layouts"].get(fam, {}).items():
                glob[fam][sig] += n
                progs[fam][sig] += 1
        for k, v in st["proj"].items():
            proj[k] += v
        for k, v in st["proj_result"].items():
            projr[k] += v
        counts.update(st["counts"])
        csigs.update(st["closure_sigs"])
        targets_total += len(st["closure_targets"])
        targets_prim += sum(1 for v in st["closure_targets"].values() if has_prim(v))
        ctor_ident.update(st["ctor_ident"])
        if st["tt"]:
            tt_kinds.update(st["tt"]["by_kinds"])
            tt_names.update(tuple(map(tuple, x)) for x in st["tt"]["by_names"])
            n_tt_records += st["tt"]["n_record_types"]
        max_record = max(max_record, st["max_record"])
        max_custom = max(max_custom, st["max_custom"])
        lay = st["layouts"]
        ctor_b = len(st["ctor_ident"])
        rows.append((st["path"],
                     len(lay.get("record", {})), sum(1 for s in lay.get("record", {}) if has_prim(s)),
                     len(lay.get("custom", {})), sum(1 for s in lay.get("custom", {}) if has_prim(s)),
                     len(lay.get("tuple2", {})), len(lay.get("tuple3", {})), len(lay.get("cons", {})),
                     len(st["closure_targets"]), sum(1 for v in st["closure_targets"].values() if has_prim(v)),
                     classes_scheme_a(st, False), classes_scheme_a(st, True), ctor_b,
                     st["counts"].get("prim_into_heap", 0), st["counts"].get("prim_out_of_heap", 0),
                     st["max_record"], st["max_custom"]))
    with open(prefix + "-programs.tsv", "w") as fh:
        fh.write("program\trecord_layouts\trecord_layouts_prim\tcustom_layouts\tcustom_layouts_prim\ttuple2_combos\ttuple3_combos\tcons_kinds\tclosure_targets_with_captures\tclosure_targets_prim\tschemeA_classes_all\tschemeA_classes_prim_only\tschemeB_ctor_classes\tprim_store_sites\tprim_project_sites\tmax_record_fields\tmax_ctor_fields\n")
        for r in sorted(rows, key=lambda r: -r[10]):
            fh.write("\t".join(str(x) for x in r) + "\n")
    with open(prefix + "-layouts.tsv", "w") as fh:
        fh.write("family\tsignature\thas_unboxed\tprograms\tconstruct_sites\n")
        for fam in FAMS:
            for sig, n in sorted(glob[fam].items(), key=lambda x: (-x[1], x[0])):
                fh.write("%s\t%s\t%d\t%d\t%d\n" % (fam, sig, 1 if has_prim(sig) else 0, progs[fam][sig], n))
    with open(prefix + "-summary.txt", "w") as fh:
        def w(*a):
            fh.write(" ".join(str(x) for x in a) + "\n")
        w("programs", len(results))
        for fam in FAMS:
            d = glob[fam]
            sites = sum(d.values())
            sites_prim = sum(v for k, v in d.items() if has_prim(k))
            w("distinct %-14s %6d  with-unboxed %6d (%.1f%%)  construct-sites %8d  sites-with-unboxed %8d (%.1f%%)" % (
                fam, len(d), sum(1 for k in d if has_prim(k)), 100.0 * sum(1 for k in d if has_prim(k)) / max(1, len(d)),
                sites, sites_prim, 100.0 * sites_prim / max(1, sites)))
        w("distinct closure capture signatures", len(csigs), "with-unboxed", sum(1 for k in csigs if has_prim(k)))
        w("closure targets with captures (sum over programs)", targets_total, "with an unboxed capture", targets_prim)
        w("distinct (ctor name, tag, kinds)", len(ctor_ident), "with-unboxed", sum(1 for k in ctor_ident if has_prim(k.split("|")[2])))
        w("type-table record types (sum over programs)", n_tt_records, "distinct by kinds", len(tt_kinds), "distinct by (name,kind)", len(tt_names))
        w("max record fields", max_record, "max ctor fields", max_custom)
        w("")
        w("projection sites: how the full layout of the projected object is recoverable from today's MLIR")
        for k, v in sorted(proj.items()):
            w("  %-40s %8d" % (k, v))
        w("projection sites by result kind")
        for k, v in sorted(projr.items()):
            w("  %-40s %8d" % (k, v))
        w("")
        w("op counts")
        for k, v in sorted(counts.items()):
            w("  %-40s %8d" % (k, v))
        w("")
        w("top closure capture signatures")
        for k, v in csigs.most_common(15):
            w("  %-20s %8d" % (k, v))
        w("largest record layouts")
        for k in sorted(glob["record"], key=len, reverse=True)[:5]:
            w("  %d fields: %s" % (len(k), k))
        w("largest ctor layouts")
        for k in sorted(glob["custom"], key=len, reverse=True)[:5]:
            w("  %d fields: %s" % (len(k), k))


if __name__ == "__main__":
    main()
