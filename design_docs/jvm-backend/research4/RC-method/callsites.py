#!/usr/bin/env python3
"""Closure-creation and closure-call census over eco-dialect text MLIR (ecoc --emit=mlir output).

Usage: callsites.py OUTDIR LABEL FILE...   (FILE = text MLIR as printed by `ecoc --emit=mlir`)

Writes OUTDIR/LABEL-*.tsv and prints a summary. Every op of interest is on one line in that format
(generic form with <{props}> for papCreate/papExtend/list templates, `eco.call` with <{callee}>).
Kinds: J = Int (i64), D = Float (f64), C = Char (i32), L = boxed (!eco.value), B = i1 (never legal in a
closure slot), A = an aggregate type (!eco.tuple2<..> etc.), ? = anything else.
Read-only; no dependencies beyond the Python 3 standard library.
"""
import collections
import os
import re
import sys

KIND = {"i64": "J", "f64": "D", "i32": "C", "!eco.value": "L", "i1": "B"}


def kind_of(t):
    t = t.strip()
    if t in KIND:
        return KIND[t]
    if t.startswith("!eco.tuple") or t.startswith("!eco.closure_env") or t.startswith("!eco."):
        return "A"
    return "?"


def split_top(s):
    """Split on commas at nesting depth 0 (<>, (), [], {})."""
    out, depth, cur = [], 0, []
    for ch in s:
        if ch in "<([{":
            depth += 1
        elif ch in ">)]}":
            depth -= 1
        if ch == "," and depth == 0:
            out.append("".join(cur).strip())
            cur = []
        else:
            cur.append(ch)
    if "".join(cur).strip():
        out.append("".join(cur).strip())
    return out


FUNC_RE = re.compile(r"^  func\.func (?:private |public )?@([^\s(]+)\((.*?)\)(?: -> (.*?))?(?: attributes \{(.*)\})? \{?\s*$")
OP_RE = re.compile(r'^\s*(%[\w$.#-]+(?::\d+)?) = "([\w.]+)"\((.*?)\)')
VAR_RE = re.compile(r"%[\w$.#-]+")
SYM_RE = re.compile(r"@([\w$.#-]+)")


def parse_sig_types(line):
    """Return (operand types, result types) from the trailing ': (..) -> ..' of a generic op line."""
    idx = line.rfind(" : (")
    if idx < 0:
        return [], []
    sig = line[idx + 3:].strip()
    # sig = "(t1, t2) -> r"  or "(t1) -> (r1, r2)"
    depth = 0
    for i, ch in enumerate(sig):
        if ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
            if depth == 0:
                ins = split_top(sig[1:i])
                rest = sig[i + 1:].strip()
                if rest.startswith("->"):
                    r = rest[2:].strip()
                    if r.startswith("("):
                        outs = split_top(r[1:-1])
                    else:
                        outs = [r]
                else:
                    outs = []
                return ins, outs
    return [], []


def attr(text, name):
    m = re.search(r"(?<![\w])" + re.escape(name) + r" = ([^,}>]+(?:<[^>]*>)?)", text)
    return m.group(1).strip() if m else None


def arr(text, name):
    m = re.search(re.escape(name) + r" = array<i\d+(?:: ([^>]*))?>", text)
    if not m:
        return None
    return [int(x) for x in m.group(1).split(",")] if m.group(1) else []


def kinds_from_slot(lst):
    return "".join("LJDC"[k] if 0 <= k <= 3 else "?" for k in lst)


def res_kind_letter(k):
    return "LJDC"[k] if k is not None and 0 <= k <= 3 else "?"


class Func:
    __slots__ = ("name", "params", "results", "is_kernel")

    def __init__(self, name, params, results, is_kernel):
        self.name, self.params, self.results, self.is_kernel = name, params, results, is_kernel


def scan_funcs(path):
    funcs = {}
    with open(path, errors="replace") as f:
        for line in f:
            if line.startswith("  func.func"):
                m = FUNC_RE.match(line)
                if not m:
                    continue
                name, args, res, attrs = m.group(1), m.group(2), m.group(3), m.group(4) or ""
                ptypes = []
                for a in split_top(args):
                    if ":" in a:
                        ptypes.append(a.split(":", 1)[1].strip())
                    else:
                        ptypes.append(a.strip())
                rtypes = []
                if res:
                    res = res.strip()
                    rtypes = split_top(res[1:-1]) if res.startswith("(") else [res]
                funcs[name] = Func(name, [kind_of(t) for t in ptypes], [kind_of(t) for t in rtypes],
                                   "is_kernel = true" in attrs)
    return funcs


def target_class(sym, funcs):
    f = funcs.get(sym)
    if sym.startswith("Elm_Kernel_") or sym.startswith("Eco_Kernel_") or (f and f.is_kernel):
        return "kernel"
    if sym.endswith("$cap"):
        return "cap"
    if "_lambda_" in sym:
        return "lambda0"  # capture-less nested lambda
    return "global"  # a specialization (top-level function) used as a value


TEMPLATE_PREFIXES = ("eco.list.", "eco.string.", "eco.array.", "eco.parser.")


def main():
    outdir, label, files = sys.argv[1], sys.argv[2], sys.argv[3:]
    os.makedirs(outdir, exist_ok=True)
    C = collections.Counter  # noqa
    st = collections.defaultdict(collections.Counter)
    target_sigs = {}  # target symbol -> (arity, remaining kinds sig) (first seen)
    distinct_targets = set()
    target_arity = {}
    sig_targets = collections.defaultdict(set)  # (n_remaining, sig) -> targets
    sig_sites = collections.Counter()  # (n_remaining, sig) -> papCreate sites
    ext_sig_sites = collections.Counter()  # (n_args, sig, form) -> papExtend sites
    kernel_cb = collections.Counter()  # (kernel, argpos) -> count of closure operands produced by papCreate
    kernel_cb_any = collections.Counter()
    nfiles = 0
    for path in files:
        nfiles += 1
        funcs = scan_funcs(path)
        cur = None
        defs = {}  # def id -> (opname, info)
        uses = collections.defaultdict(list)  # def id -> [(opname, pos, info)]
        scopes = [[-1, {}]]  # MLIR reuses SSA names across sibling regions: [indent, {name: def id}]
        idc = [0]

        def enter(line):
            ind = len(line) - len(line.lstrip(" "))
            while len(scopes) > 1 and scopes[-1][0] > ind:
                scopes.pop()
            if line.lstrip().startswith("}"):
                return ind
            if ind > scopes[-1][0]:
                scopes.append([ind, {}])
            return ind

        def define(name, val):
            idc[0] += 1
            scopes[-1][1][name] = idc[0]
            defs[idc[0]] = val
            return idc[0]

        def resolve(name):
            for sc in reversed(scopes):
                if name in sc[1]:
                    return sc[1][name]
            return None

        def use(name, rec):
            d = resolve(name)
            if d is not None:
                uses[d].append(rec)
        creates = []  # (var, info)
        extends = []  # (var, info)

        def flush():
            # per-function analysis of uses
            for var, info in creates:
                ul = uses.get(var, [])
                cls = set()
                for (opn, pos, extra) in ul:
                    if opn == "eco.papExtend":
                        if pos == 0:
                            cls.add("extend-callee")
                        else:
                            cls.add("extend-arg")
                    elif opn == "eco.call":
                        callee = extra
                        if callee and (callee.startswith("Elm_Kernel_") or callee.startswith("Eco_Kernel_")
                                       or (funcs.get(callee) and funcs[callee].is_kernel)):
                            cls.add("kernel-arg")
                            kernel_cb[(callee, pos)] += 1
                        else:
                            cls.add("call-arg")
                    elif opn.startswith(TEMPLATE_PREFIXES):
                        cls.add("template-callback" if pos == 0 else "template-other")
                    elif opn in ("eco.return", "eco.yield", "scf.yield", "eco.jump", "cf.br", "cf.cond_br"):
                        cls.add("return/flow")
                    elif opn.startswith("eco.construct") or opn.startswith("eco.make") or opn == "eco.store_global":
                        cls.add("stored")
                    elif opn == "eco.papCreate" or opn == "eco.papCreateGroup":
                        cls.add("captured")
                    else:
                        cls.add("other:" + opn)
                key = "+".join(sorted(cls)) if cls else "unused"
                st["create_uses"][key] += 1
                # created and immediately saturated in the same function
                for (opn, pos, extra) in ul:
                    if opn == "eco.papExtend" and pos == 0:
                        einfo = extra
                        rem = info["arity"] - info["ncap"]
                        if einfo["nargs"] == rem:
                            st["create_sat_same_func"][einfo["form"]] += 1
                        elif einfo["nargs"] > rem:
                            st["create_over_same_func"][einfo["form"]] += 1
                        else:
                            st["create_partial_same_func"][einfo["form"]] += 1
            # extend closure origins + kind agreement with traced creation
            for var, info in extends:
                cv = info["closure"]
                did = info["closure_def"]
                d = defs.get(did) if did is not None else None
                if d is None and cv.startswith("%arg"):
                    origin = "func-param/block-arg"
                elif d is None:
                    origin = "block-arg/other"
                else:
                    origin = d[0]
                st["extend_origin"][(info["form"], origin)] += 1
                if d and d[0] == "eco.papCreate":
                    cinfo = d[1]
                    t = funcs.get(cinfo["fn"])
                    if t is not None:
                        rem_kinds = "".join(t.params[cinfo["ncap"]:])
                        got = info["argsig"]
                        n = min(len(got), len(rem_kinds))
                        agree = got[:n] == rem_kinds[:n]
                        st["traced_kind_agreement"][(info["form"], "agree" if agree else "DISAGREE")] += 1
                        if not agree:
                            st["traced_kind_disagree_examples"][(cinfo["fn"], rem_kinds, got)] += 1
                if d and d[0] == "eco.papExtend":
                    st["extend_on_extend"][(d[1]["form"], info["form"])] += 1
                for aid in info["arg_defs"]:
                    ad = defs.get(aid) if aid is not None else None
                    if ad and ad[0].startswith("eco.box:") and ad[0] != "eco.box:i1":
                        st["extend_arg_primitive_box"][(info["form"], ad[0])] += 1
                for (opn, pos, extra) in uses.get(var, []):
                    if opn.startswith("eco.unbox:") and opn != "eco.unbox:i1":
                        st["extend_result_primitive_unbox"][(info["form"], opn)] += 1
            # where do primitive boxes go
            for did, d in defs.items():
                if d[0].startswith("eco.box:") and d[0] != "eco.box:i1":
                    for (opn, pos, extra) in uses.get(did, []):
                        tgt = opn
                        if opn == "eco.call" and extra:
                            tgt = "call:" + (extra if ("_Kernel_" in extra) else "compiled")
                        elif opn == "eco.papExtend":
                            tgt = "papExtend:" + extra["form"] + (":callee" if pos == 0 else ":arg")
                        st["primitive_box_consumers"][(d[0], tgt)] += 1

        with open(path, errors="replace") as f:
            for line in f:
                if line.startswith("  func.func"):
                    if cur is not None:
                        flush()
                    m = FUNC_RE.match(line)
                    cur = m.group(1) if m else "?"
                    defs, uses, creates, extends = {}, collections.defaultdict(list), [], []
                    scopes[:] = [[-1, {}]]
                    continue
                enter(line)
                if '"' not in line:
                    # custom-format op: record uses only (operands)
                    s = line.strip()
                    if not s or s.startswith("//"):
                        continue
                    if " = " in s:
                        lhs, rhs = s.split(" = ", 1)
                    else:
                        lhs, rhs = "", s
                    opn = rhs.split(" ", 1)[0]
                    if opn in ("eco.box", "eco.unbox"):
                        mm = re.search(r": (\S+) -> (\S+)", rhs)
                        if mm:
                            opn = opn + ":" + (mm.group(1) if opn == "eco.box" else mm.group(2))
                    for i, v in enumerate(VAR_RE.findall(rhs)):
                        use(v, (opn, i, None))
                    if lhs:
                        for v in VAR_RE.findall(lhs):
                            define(v, (opn, None))
                    continue
                m = OP_RE.match(line)
                if not m:
                    s = line.strip()
                    if " = " in s and s.startswith("%"):
                        lhs, rhs = s.split(" = ", 1)
                        opn = rhs.split(" ", 1)[0].strip('"')
                        for i, v in enumerate(VAR_RE.findall(rhs.split(" : ")[0])):
                            use(v, (opn, i, None))
                        for v in VAR_RE.findall(lhs):
                            define(v, (opn, None))
                    elif s.startswith('"') or s.startswith("eco.") or s.startswith("scf.") or s.startswith("cf."):
                        opn = s.split("(", 1)[0].split(" ", 1)[0].strip('"')
                        for i, v in enumerate(VAR_RE.findall(s.split(" : ")[0])):
                            use(v, (opn, i, None))
                    continue
                res, opn, operands = m.group(1), m.group(2), m.group(3)
                ops = [o.strip() for o in operands.split(",")] if operands.strip() else []
                rest = line[m.end():]
                if opn == "eco.papCreate":
                    fn = SYM_RE.search(rest).group(1)
                    arity = int(attr(rest, "arity").split(":")[0])
                    ncap = int(attr(rest, "num_captured").split(":")[0])
                    sk = arr(rest, "slot_kinds") or []
                    rk = attr(rest, "_result_kind")
                    rk = int(rk.split(":")[0]) if rk else 0
                    selfcap = "self_capture_indices" in rest
                    tcls = target_class(fn, funcs)
                    t = funcs.get(fn)
                    if t is not None:
                        rem_kinds = "".join(t.params[ncap:])
                        cap_kinds = "".join(t.params[:ncap])
                        rkind = t.results[0] if len(t.results) == 1 else ("M%d" % len(t.results))
                    else:
                        rem_kinds, cap_kinds, rkind = "?" * (arity - ncap), "?" * ncap, "?"
                    sig = rem_kinds + "_" + rkind
                    nrem = arity - ncap
                    st["create_total"]["all"] += 1
                    st["create_by_target"][tcls] += 1
                    st["create_by_ncap"][min(ncap, 9)] += 1
                    st["create_by_arity"][min(arity, 9)] += 1
                    st["create_by_nrem"][min(nrem, 9)] += 1
                    st["create_capkinds"][kinds_from_slot(sk)] += 1
                    st["create_resultkind_attr_vs_sig"][(res_kind_letter(rk), rkind)] += 1
                    if selfcap:
                        st["create_selfcap"]["self_capture_indices"] += 1
                    if "_fast_evaluator" in rest:
                        st["create_fast"]["has _fast_evaluator"] += 1
                    if kinds_from_slot(sk) != cap_kinds:
                        st["create_capkind_vs_sig"]["DIFF"] += 1
                    else:
                        st["create_capkind_vs_sig"]["same"] += 1
                    if t is not None and len(t.params) != arity:
                        st["create_arity_vs_sig"]["DIFF"] += 1
                    distinct_targets.add(fn)
                    target_arity[fn] = (arity, nrem, tcls)
                    sig_targets[(nrem, sig)].add(fn)
                    sig_sites[(nrem, sig)] += 1
                    st["create_target_arity_hist"][arity] += 1
                    info = {"fn": fn, "arity": arity, "ncap": ncap, "tcls": tcls, "sig": sig}
                    for i, v in enumerate(ops):
                        use(v, (opn, i, None))
                    creates.append((define(res, (opn, info)), info))
                    ops = []
                    for i, v in enumerate(ops):
                        use(v, (opn, i, None))
                elif opn == "eco.papCreateGroup":
                    st["create_group"]["ops"] += 1
                    fm = re.search(r"(?<!fast_evaluators)\bfunctions = \[([^\]]*)\]", rest)
                    fns = SYM_RE.findall(fm.group(1)) if fm else []
                    st["create_group"]["siblings"] += len(fns)
                    st["create_group_sizes"][len(fns)] += 1
                    for i, v in enumerate(ops):
                        use(v, (opn, i, None))
                    for v in VAR_RE.findall(res):
                        define(v, (opn, None))
                elif opn == "eco.papExtend":
                    intypes, outtypes = parse_sig_types(line)
                    argtypes = intypes[1:]
                    argsig = "".join(kind_of(t) for t in argtypes)
                    rtype = kind_of(outtypes[0]) if outtypes else "?"
                    ra = attr(rest, "remaining_arity")
                    ra = int(ra.split(":")[0]) if ra else None
                    ck = attr(rest, "_call_kind")
                    ck = ck.strip('"') if ck else None
                    hint = attr(rest, "_stage_hint")
                    hint = int(hint.split(":")[0]) if hint else None
                    rk = attr(rest, "_result_kind")
                    rk = int(rk.split(":")[0]) if rk else 0
                    fast = "_fast_evaluator" in rest
                    pp = attr(rest, "_pap_prefix")
                    nargs = len(ops) - 1
                    if ra is not None:
                        if fast:
                            form = "stamped-sat" if nargs == ra else "stamped-PARTIAL?"
                        elif nargs == ra:
                            form = "typed-sat"
                        elif ck is None:
                            form = "typed-partial-flat"  # generateFlattenedPartialApplication (global/kernel PAP)
                        else:
                            form = "typed-partial"
                    else:
                        form = "generic-" + (ck or "none")
                    st["extend_form"][form] += 1
                    st["extend_form_callkind"][(form, ck or "-")] += 1
                    if pp:
                        st["extend_pap_prefix"][form] += 1
                    if hint is not None:
                        rel = "n==h" if nargs == hint else ("n<h" if nargs < hint else "n>h")
                        st["extend_hint"][(form, rel)] += 1
                    else:
                        if form.startswith("generic"):
                            st["extend_hint"][(form, "no-hint")] += 1
                    st["extend_nargs"][(form, min(nargs, 9))] += 1
                    prim_arg = any(k in "JDC" for k in argsig)
                    prim_res = rtype in "JDC"
                    st["extend_prim"][(form, ("arg" if prim_arg else "-") + "/" + ("res" if prim_res else "-"))] += 1
                    st["extend_result_vs_rk"][(form, rtype, res_kind_letter(rk))] += 1
                    ext_sig_sites[(nargs, argsig + "_" + rtype, form)] += 1
                    info = {"form": form, "nargs": nargs, "argsig": argsig, "closure": ops[0], "rtype": rtype,
                            "closure_def": resolve(ops[0]), "arg_defs": [resolve(v) for v in ops[1:]]}
                    for i, v in enumerate(ops):
                        use(v, (opn, i, info))
                    extends.append((define(res, (opn, info)), info))
                    ops = []
                    for i, v in enumerate(ops):
                        use(v, (opn, i, info))
                elif opn == "eco.call":
                    cm = re.search(r"callee = @([\w$.#-]+)", rest)
                    callee = cm.group(1) if cm else None
                    for i, v in enumerate(ops):
                        use(v, (opn, i, callee))
                    for v in VAR_RE.findall(res):
                        define(v, (opn, callee))
                elif opn.startswith(TEMPLATE_PREFIXES):
                    cm = re.search(r"callee = @([\w$.#-]+)", rest)
                    if "in_kinds" in rest or "elem_kind" in rest or opn.startswith(("eco.string.", "eco.parser.")):
                        st["template"][(opn, "callee" if cm else "no-callee")] += 1
                    for i, v in enumerate(ops):
                        use(v, (opn, i, None))
                    for v in VAR_RE.findall(res):
                        define(v, (opn, None))
                elif opn == "eco.project.closure":
                    st["project_closure"]["ops"] += 1
                    for i, v in enumerate(ops):
                        use(v, (opn, i, None))
                    define(res, (opn, None))
                else:
                    for i, v in enumerate(ops):
                        use(v, (opn, i, None))
                    for v in VAR_RE.findall(res):
                        define(v, (opn, None))
            if cur is not None:
                flush()

    # ---- outputs
    def w(name, header, rows):
        with open(os.path.join(outdir, "%s-%s.tsv" % (label, name)), "w") as f:
            f.write("\t".join(header) + "\n")
            for r in rows:
                f.write("\t".join(str(x) for x in r) + "\n")

    for k, cnt in st.items():
        rows = []
        for key, v in sorted(cnt.items(), key=lambda kv: -kv[1]):
            key = key if isinstance(key, tuple) else (key,)
            rows.append(list(key) + [v])
        w("stat-" + k, ["key..."] + ["count"], rows)

    # distinct closure signatures by remaining arity
    by_ar = collections.defaultdict(lambda: [set(), 0, set()])
    for (n, sig), ts in sig_targets.items():
        b = by_ar[min(n, 9)]
        b[0].add(sig)
        b[1] += sig_sites[(n, sig)]
        b[2] |= ts
    total_sites = sum(sig_sites.values())
    rows, cum = [], 0
    for n in sorted(by_ar):
        sigs, sites, ts = by_ar[n]
        cum += sites
        rows.append([("%d" % n) if n < 9 else "9+", len(sigs), len(ts), sites, "%.1f%%" % (100.0 * cum / max(total_sites, 1))])
    w("create-sigs-by-arity", ["remaining_arity", "distinct_kind_sigs", "distinct_targets", "papCreate_sites", "cumulative_share"], rows)
    rows = sorted(((n, s, len(ts), sig_sites[(n, s)]) for (n, s), ts in sig_targets.items()), key=lambda r: -r[3])
    w("create-sigs", ["remaining_arity", "sig(params_result)", "distinct_targets", "papCreate_sites"], rows)
    rows = sorted(((n, s, f, c) for (n, s, f), c in ext_sig_sites.items()), key=lambda r: -r[3])
    w("extend-sigs", ["nargs", "sig(args_result)", "form", "sites"], rows)
    rows = sorted(((k, p, c) for (k, p), c in kernel_cb.items()), key=lambda r: -r[2])
    w("kernel-callback-args", ["kernel", "operand_pos", "papCreate_results_passed"], rows)

    buckets = collections.Counter()
    for fn, (a, nr, tc) in target_arity.items():
        for name, ok in (("full<=4", a <= 4), ("full<=8", a <= 8), ("full>20", a > 20), ("full>255", a > 255),
                         ("rem<=4", nr <= 4), ("rem<=8", nr <= 8), ("rem>20", nr > 20), ("rem>255", nr > 255)):
            if ok:
                buckets[name] += 1
        buckets["targets:" + tc] += 1
    buckets["targets"] = len(target_arity)
    w("target-arity-buckets", ["bucket", "distinct_targets"], sorted(buckets.items()))
    # summary
    print("== %s: %d files" % (label, nfiles))
    print("papCreate:", st["create_total"]["all"], "distinct targets:", len(distinct_targets),
          "distinct (nrem,sig):", len(sig_targets))
    for k in ("create_by_target", "create_by_ncap", "create_by_nrem", "create_group", "create_selfcap",
              "extend_form", "template"):
        print(k, dict(st[k].most_common(30)))
    # distinct extend sigs
    ex_by_n = collections.defaultdict(set)
    ex_sites_n = collections.Counter()
    for (n, s, f), c in ext_sig_sites.items():
        ex_by_n[min(n, 9)].add(s)
        ex_sites_n[min(n, 9)] += c
    print("extend distinct (args_result) sigs by nargs:", {n: (len(ex_by_n[n]), ex_sites_n[n]) for n in sorted(ex_by_n)})
    print("by-arity table:")
    for r in by_ar and sorted(by_ar):
        sigs, sites, ts = by_ar[r]
        print("  nrem", r, "sigs", len(sigs), "targets", len(ts), "sites", sites)


if __name__ == "__main__":
    main()
