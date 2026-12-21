"""The global phase as stratified rules over keyed fact tables, plus per-module slices.

Stratum 0  base relations from elmfacts (module, def, ref, ext)         -- per-module, cacheable
Stratum 1  reach, allocates, budget       monotone fixpoints, cyclic ok -- the 'thin link' solves
Stratum 2  gc_leaf (neg of allocates), callers (count)                  -- need stratum 1 settled
Stratum 3  inline_once (callers == 1 is a test on a settled aggregate)
Stratum 4  names (every minted identity), slice (per-module codegen input), slice_hash

Stratum 4 mints five kinds of identity, each either from a whole-run counter (today's
scheme) or from a stable key (doc 03), chosen per kind by ctx["naming"]:
  spec    function instances. Generic definitions get one instance per requesting module
          (requester ownership, doc 02; a nested request inherits its root requester).
          counter: `M_f_$_<SpecId>`, SpecId from a LIFO worklist from main (Registry.nextId)
          stable:  `M_f` or, for a generic instance, `M_f@Requester`
  lambda  lambdas of each instance. counter: `_lambda_<uid>`, mono's lambdaCounter in worklist
          order; stable: (instance, ordinal)
  copy    closures in an inlined copy of a callee. counter: the same counter, continued by
          InlineSimplify; stable: (instance, CopyOf callee, ordinal)
  tail    let-bound self-recursive functions. counter: `_tail_<name>_<opId>`, opId from a
          codegen op counter over emission order; stable: (instance, name, ordinal)
  typeid  type ids. counter: first use in emission order (GenerateMlir.Context); stable: the
          type's (module, name). They appear in the type table and in the rows of definitions
          that use Debug.* (eco.dbg) or == / /= (eco.value.eq's type_id)
Emission order is SpecId order when specs are counter-named, and sorted stable names otherwise.

The facts model GlobalOpt/back-end facts at definition granularity:
  reach        Prune / back-end reachability from main
  allocates    the inverse of gc-leaf: a body allocates, or calls something that does
  budget       cap-hoisting's `Budget n | Top`: call depth to a leaf, capped; recursion -> Top
  inline_once  the single-caller inlining decision
"""

import collections
import json
import glob
import os
import random

import elmfacts
from factdb import BoolOr, FactDB, TOP, const, max_cap, propagate

ROOT = "Terminal.Main.main"
BUDGET = max_cap(12)
INLINE_MAX = 60


def load_sources(root):
    mods = {}
    for d in ("src", "src-stage1", "src-version"):
        for p in sorted(glob.glob(os.path.join(root, d, "**", "*.elm"), recursive=True)):
            with open(p) as fh:
                f = elmfacts.ModuleFacts(p, fh.read())
            mods[f.name] = f
    return mods


def schema(db):
    db.base_table("module", ["name TEXT PRIMARY KEY", "src_hash", "interface"])
    db.base_table("imports", ["mod", "imported"], key=["mod", "imported"])
    db.base_table("def", ["key TEXT PRIMARY KEY", "module", "name", "kind", "body_hash", "sig_hash",
                          "size", "alloc_seed", "exposed", "ord", "lambdas", "tails", "generic", "types", "uses_eq"])
    db.base_table("ref", ["caller", "callee", "ord"], key=["caller", "callee"])
    db.base_table("ext", ["key TEXT PRIMARY KEY", "alloc"])

    db.cell_table("reach", BoolOr, 1)
    db.cell_table("allocates", BoolOr, 1)
    db.cell_table("budget", BUDGET, 1)
    db.cell_table("gc_leaf", BoolOr, 2)
    db.cell_table("callers", const("Count"), 2)
    db.cell_table("inline_once", BoolOr, 3)
    db.cell_table("sym", const("Symbol"), 4)


def load_base(db, mods):
    res = elmfacts.resolve(mods)
    ext = {}
    for m, r in sorted(res.items()):
        db.db.execute("INSERT INTO module VALUES (?,?,?)", (m, mods[m].src_hash, r["interface"]))
        db.db.executemany("INSERT INTO imports VALUES (?,?)", [(m, i) for i in r["imports"]])
        db.db.executemany("INSERT INTO def VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                          [(m + "." + d[0], m) + d for d in r["defs"]])
        db.db.executemany("INSERT INTO ref VALUES (?,?,?)", r["refs"])
        for _, callee, _ in r["refs"]:
            if callee.startswith("ext:"):
                mod = callee[4:].rsplit(".", 1)[0]
                ext[callee] = int(mod not in elmfacts.NONALLOC_EXT_MODULES)
    db.db.executemany("INSERT INTO ext VALUES (?,?)", sorted(ext.items()))


# ---- stratum 1: monotone fixpoints ------------------------------------------------------------

def _edges(db, forward):
    e = collections.defaultdict(list)
    for caller, callee in db.db.execute("SELECT caller, callee FROM ref ORDER BY caller, callee"):
        if forward:
            e[caller].append(callee)
        else:
            e[callee].append(caller)
    return e


def r_reach(db, ctx):
    propagate(db, "reach", BoolOr, {ROOT: 1}, _edges(db, True), lambda v: v, ctx.get("order_seed"))


def r_allocates(db, ctx):
    seeds = dict(db.db.execute("SELECT key, alloc_seed FROM def WHERE alloc_seed = 1"))
    seeds.update(db.db.execute("SELECT key, alloc FROM ext WHERE alloc = 1"))
    propagate(db, "allocates", BoolOr, seeds, _edges(db, False), lambda v: v, ctx.get("order_seed"))


def r_budget(db, ctx):
    # own frame = 1 for every value definition; a caller's budget is >= callee's + 1
    seeds = {k: 1 for (k,) in db.db.execute("SELECT key FROM def WHERE kind = 'value'")}
    propagate(db, "budget", BUDGET, seeds, _edges(db, False),
              lambda v: TOP if v == TOP else v + 1, ctx.get("order_seed"))


# ---- strata 2 and 3: negation and aggregates, plain SQL over settled tables ------------------

def r_gc_leaf(db, ctx):
    rows = db.db.execute("""
        SELECT d.key, 1 FROM def d JOIN reach r ON r.key = d.key AND r.val = 1
        WHERE d.kind = 'value' AND NOT EXISTS (SELECT 1 FROM allocates a WHERE a.key = d.key AND a.val = 1)
        ORDER BY d.key""").fetchall()
    db.write_cells("gc_leaf", rows)


def r_callers(db, ctx):
    rows = db.db.execute("""
        SELECT f.callee, COUNT(*) FROM ref f JOIN reach r ON r.key = f.caller AND r.val = 1
        WHERE f.callee NOT LIKE 'ext:%' GROUP BY f.callee ORDER BY f.callee""").fetchall()
    db.write_cells("callers", rows)


def r_inline_once(db, ctx):
    rows = db.db.execute(f"""
        SELECT d.key, 1 FROM def d
        JOIN callers c ON c.key = d.key AND c.val = 1
        JOIN budget b ON b.key = d.key AND b.val != {TOP}
        WHERE d.kind = 'value' AND d.size <= {INLINE_MAX} AND d.key != ?
        ORDER BY d.key""", (ROOT,)).fetchall()
    db.write_cells("inline_once", rows)


# ---- stratum 4: identity and output ------------------------------------------------------------

KINDS = ["spec", "lambda", "copy", "tail", "typeid"]
TYPE_TABLE = "<type-table>"


def naming_of(naming):
    """'canonical' / 'discovery' (all stable / all counter) or a {kind: 'stable'|'counter'} dict."""
    if naming == "canonical":
        return {k: "stable" for k in KINDS}
    if naming == "discovery":
        return {k: "counter" for k in KINDS}
    return naming


def r_output(db, ctx):
    naming = naming_of(ctx["naming"])
    rng = random.Random(ctx["order_seed"]) if ctx.get("order_seed") is not None else None
    D = {r[0]: r for r in db.db.execute(
        "SELECT key, module, kind, body_hash, size, lambdas, tails, generic, types, ord FROM def")}
    reach = db.cell("reach")
    gc, budget, inl = db.cell("gc_leaf"), db.cell("budget"), db.cell("inline_once")
    succ = collections.defaultdict(list)
    exts = collections.defaultdict(list)
    for caller, callee in db.db.execute("SELECT caller, callee FROM ref ORDER BY caller, ord"):
        if callee.startswith("ext:"):
            exts[caller].append(callee)
        elif callee in D and D[callee][2] == "value":
            succ[caller].append(callee)
    is_generic = lambda k: D[k][7] == 1
    # type ids reach eco.dbg (Debug.*) and eco.value.eq's type_id (== and /= on boxed values);
    # the model takes the types a definition names as the types it compares or prints
    uses_type_ids = {k for k, e in exts.items() if any(x.startswith("ext:Debug.") for x in e)}
    uses_type_ids |= {k for (k,) in db.db.execute("SELECT key FROM def WHERE uses_eq = 1")}

    # -- instances (a set: independent of order) and SpecIds (a counter: dependent on it)
    def callee_inst(g, inst):
        return (g, inst[1]) if is_generic(g) else (g, D[g][1])

    root = (ROOT, D[ROOT][1])
    spec_id, stack = {}, [root]
    while stack:
        inst = stack.pop(rng.randrange(len(stack))) if rng else stack.pop()
        if inst in spec_id:
            continue
        spec_id[inst] = len(spec_id)
        stack.extend(reversed([callee_inst(g, inst) for g in succ[inst[0]]]))

    def stable_spec(inst):
        base = inst[0].replace(".", "_")
        return base + "@" + inst[1] if is_generic(inst[0]) else base

    sym = {i: (stable_spec(i) if naming["spec"] == "stable"
               else inst_counter_name(i, spec_id[i])) for i in spec_id}
    emission = sorted(spec_id, key=(lambda i: spec_id[i]) if naming["spec"] == "counter" else stable_spec)

    names = []      # (kind, entity, owner, name)

    # -- emission-order counters. LambdaIds are minted per instance in worklist order (mono's
    #    lambdaCounter); InlineSimplify re-mints the closures of each inlined copy from the same
    #    counter afterwards. Tail names use codegen's nextOpId; type ids their first use.
    lam, copies, tails, typeid = {}, {}, {}, {}
    supply = 0
    for inst in emission:
        for n in range(D[inst[0]][5]):
            lam[(inst, n)] = f"_lambda_{supply}" if naming["lambda"] == "counter" else f"{sym[inst]}#{n}"
            supply += 1
    op = 0
    for inst in emission:
        k = inst[0]
        for g in succ[k]:
            if inl.get(g) == 1:
                for n in range(D[g][5]):
                    copies[(inst, g, n)] = (f"_lambda_{supply}" if naming["copy"] == "counter"
                                            else f"{sym_stable_or(sym, inst)}#copyof:{g}#{n}")
                    supply += 1
        for n, t in enumerate(D[k][6].split()):
            tails[(inst, n)] = (f"_tail_{t}_{op + n}" if naming["tail"] == "counter"
                                else f"{sym[inst]}_tail_{t}_{n}")
        op += D[k][4]
        for t in D[k][8].split():
            if t not in typeid:
                typeid[t] = len(typeid) if naming["typeid"] == "counter" else t

    # -- slices: canonical rows per owner module
    db.db.execute("DROP TABLE IF EXISTS slice")
    db.db.execute("CREATE TABLE slice (module, row)")
    db.db.execute("DROP TABLE IF EXISTS names")
    db.db.execute("CREATE TABLE names (kind, entity, owner, name, PRIMARY KEY (kind, entity))")
    rows = []
    for inst in emission:
        k, owner = inst
        s = sym[inst]
        names.append(("spec", f"{k}@{owner}", owner, s))
        lams = [lam[(inst, n)] for n in range(D[k][5])]
        for n, l in enumerate(lams):
            names.append(("lambda", f"{k}@{owner}#{n}", owner, l))
        tl = [tails[(inst, n)] for n in range(len(D[k][6].split()))]
        for n, t in enumerate(tl):
            names.append(("tail", f"{k}@{owner}#{n}", owner, t))
        dbg = sorted(str(typeid[t]) for t in D[k][8].split()) if (
            k in uses_type_ids) else []
        rows.append((owner, ["def", s, D[k][3], gc.get(k, 0), budget.get(k, 0), inl.get(k, 0), lams, tl, dbg]))
        for g in succ[k]:
            ci = callee_inst(g, inst)
            inlined = inl.get(g) == 1
            cps = [copies[(inst, g, n)] for n in range(D[g][5])] if inlined else []
            for n, c in enumerate(cps):
                names.append(("copy", f"{k}@{owner}<{g}#{n}", owner, c))
            rows.append((owner, ["call", s, sym[ci], gc.get(g, 0), budget.get(g, 0) != TOP,
                                 D[g][3] if inlined else "", cps]))
        for e in exts[k]:
            rows.append((owner, ["ext", s, e]))
    for k, r in D.items():
        if r[2] != "value" and reach.get(k) == 1:
            rows.append((r[1], ["type", k, r[3]]))
    for t, i in typeid.items():
        rows.append((TYPE_TABLE, ["typeid", t, i]))
        names.append(("typeid", t, TYPE_TABLE, str(i)))
    db.db.executemany("INSERT INTO slice VALUES (?, json(?))", [(m, json.dumps(r)) for m, r in rows])
    db.db.executemany("INSERT INTO names VALUES (?,?,?,?)", names)
    db.write_cells("sym", [(f"{i[0]}@{i[1]}", sym[i]) for i in sorted(sym)])
    db.db.execute("CREATE INDEX slice_mod ON slice(module, row)")
    db.db.execute("CREATE TABLE slice_hash (module TEXT PRIMARY KEY, hash, rows)")
    for (m,) in db.db.execute("SELECT DISTINCT module FROM slice ORDER BY module").fetchall():
        hsh = db.table_hash(f"SELECT row FROM slice WHERE module = '{m}' ORDER BY row")
        n = db.db.execute("SELECT COUNT(*) FROM slice WHERE module = ?", (m,)).fetchone()[0]
        db.db.execute("INSERT INTO slice_hash VALUES (?,?,?)", (m, hsh, n))


def inst_counter_name(inst, sid):
    return inst[0].replace(".", "_") + "_$_" + str(sid)


def sym_stable_or(sym, inst):
    return sym[inst]


def register_rules(db):
    db.rule(1, "reach", [("ref", "pos"), ("reach", "pos")], ["reach"], r_reach)
    db.rule(1, "allocates", [("def", "pos"), ("ext", "pos"), ("ref", "pos"), ("allocates", "pos")],
            ["allocates"], r_allocates)
    db.rule(1, "budget", [("def", "pos"), ("ref", "pos"), ("budget", "pos")], ["budget"], r_budget)
    db.rule(2, "gc_leaf", [("def", "pos"), ("reach", "pos"), ("allocates", "neg")], ["gc_leaf"], r_gc_leaf)
    db.rule(2, "callers", [("ref", "pos"), ("reach", "agg")], ["callers"], r_callers)
    db.rule(3, "inline_once", [("def", "pos"), ("callers", "agg"), ("budget", "neg")],
            ["inline_once"], r_inline_once)
    db.rule(4, "output", [("def", "pos"), ("ref", "pos"), ("reach", "pos"), ("gc_leaf", "pos"),
                          ("budget", "pos"), ("inline_once", "pos")], ["sym"], r_output)


def build(src_root, db_path, naming="canonical", order_seed=None, mods=None):
    if os.path.exists(db_path):
        os.remove(db_path)
    db = FactDB(db_path)
    schema(db)
    register_rules(db)
    load_base(db, mods if mods is not None else load_sources(src_root))
    db.run({"naming": naming, "order_seed": order_seed})
    return db
