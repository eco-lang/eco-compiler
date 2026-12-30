"""X13: a keyed fact database for the global phase, and early cutoff over edits.

    python3 run_x13.py [compiler_dir] [out_dir]

Builds the fact database for the compiler's own source, then replays ten edits. For each
edit it compares the rebuilt database with the baseline and reports what would re-run:
today, with keyed facts but counter-minted names, and with keyed facts plus stable names.
It then leaves one identity kind at a time on its counter (the rest stable) to show which
kinds need stable names, and counts names that moved outside the edited modules.
"""

import os
import shutil
import sys
import time

import globalphase as g
from factdb import EnrichAnnoToday, FactDB, MergeLawError, StratumError

COMPILER = sys.argv[1] if len(sys.argv) > 1 else "/work/compiler"
OUT = sys.argv[2] if len(sys.argv) > 2 else "/tmp/x13-factdb"
SRC_DIRS = ("src", "src-stage1", "src-version")

APPEND = object()

EDITS = [
    ("e1", "comment-only edit in Compiler.Core.Name (146 importers)",
     [("src/Compiler/Core/Name.elm", "{-| Returns the characters of a name, first to last.",
       "{-| Returns the characters of a name, in order.")]),
    ("e2", "string literal in Terminal.Main.outro (a single-caller CAF)",
     [("src/Terminal/Main.elm", "Folks are friendly", "People are friendly")]),
    ("e3", "new exposed fn Name.isQualified, called from Parse.Kernel.toPrefix",
     [("src/Compiler/Core/Name.elm", ", hasDot, splitDots, sepBy", ", hasDot, isQualified, splitDots, sepBy"),
      ("src/Compiler/Core/Name.elm", APPEND, "\n\nisQualified : Name -> Bool\nisQualified name =\n    hasDot name\n"),
      ("src/Compiler/Parse/Kernel.elm", "if Name.hasDot home then", "if Name.isQualified home then")]),
    ("e4", "Debug.log in GenerateMlir.Types.ecoValue (a gc-leaf with 155 callers)",
     [("src/Compiler/GenerateMlir/Types.elm", "ecoValue =\n    MonoAbi.ecoValue",
       "ecoValue =\n    Debug.log \"ecoValue\" MonoAbi.ecoValue")]),
    ("e5", "Doc.fromChars calls a new 2-deep non-allocating helper (budget 2 -> 3, 164 callers)",
     [("src/Compiler/Reporting/Doc.elm", "fromChars =\n    P.text", "fromChars =\n    P.text << normalize"),
      ("src/Compiler/Reporting/Doc.elm", APPEND, "\n\nnormalize : String -> String\nnormalize s =\n    keep s\n\n\nkeep : String -> String\nkeep s =\n    s\n")]),
    ("e6", "second caller for Name.splitDots (it stops being inline-once)",
     [("src/Compiler/Parse/Kernel.elm", "if Name.hasDot home then",
       "if List.length (Name.splitDots home) > 1 then")]),
    ("e7", "annotation only: Name.toChars : String -> List Char (Name = String)",
     [("src/Compiler/Core/Name.elm", "toChars : Name -> List Char", "toChars : String -> List Char")]),
    ("e8", "rename a parameter in Mono.typeOf (132 tokens, 104 callers)",
     [("src/Compiler/IR/Mono.elm", "typeOf expr =\n    case expr of", "typeOf e =\n    case e of")]),
    ("e9", "a lambda in Name.hasDot (one more lambda in the run)",
     [("src/Compiler/Core/Name.elm", "hasDot =\n    String.contains \".\"",
       "hasDot =\n    \\n -> String.contains \".\" n")]),
    ("e10", "Type.ErrorType calls Prelude.last (a new requester of a generic function)",
     [("src/Compiler/Type/ErrorType.elm", "isList h n && isSuper Comparable (Prelude.head args)",
       "isList h n && isSuper Comparable (Prelude.last args)")]),
    ("e11", "new type Verbosity in Terminal.Main, compared with == in main (an early first use)",
     [("src/Terminal/Main.elm", "main : IO.Program\nmain =\n    IO.runOrHandOver Test.forward",
       "main : IO.Program\nmain =\n    IO.runOrHandOver (if verbosity == Loud then Test.forward else Test.forward)"),
      ("src/Terminal/Main.elm", APPEND,
       "\n\ntype Verbosity\n    = Quiet\n    | Loud\n\n\nverbosity : Verbosity\nverbosity =\n    Quiet\n")]),
]

CONFIGS = [("counter", "discovery"), ("stable", "canonical")] + [
    ("only-" + k, {kk: ("counter" if kk == k else "stable") for kk in g.KINDS}) for k in g.KINDS] + [
    ("fix-" + k, {kk: ("stable" if kk == k else "counter") for kk in g.KINDS}) for k in g.KINDS]

FACT_TABLES = ["reach", "allocates", "budget", "gc_leaf", "callers", "inline_once"]


def make_tree(name, changes):
    root = os.path.join(OUT, "trees", name)
    if os.path.exists(root):
        shutil.rmtree(root)
    for d in SRC_DIRS:
        if os.path.isdir(os.path.join(COMPILER, d)):
            shutil.copytree(os.path.join(COMPILER, d), os.path.join(root, d))
    for rel, old, new in changes:
        p = os.path.join(root, rel)
        text = open(p).read()
        if old is APPEND:
            text = text.rstrip("\n") + "\n" + new
        else:
            assert text.count(old) == 1, f"{name}: {old!r} occurs {text.count(old)} times in {rel}"
            text = text.replace(old, new)
        open(p, "w").write(text)
    return root


def compare(new_path, base_path):
    db = FactDB(new_path)
    q = lambda s, *a: db.db.execute(s, a).fetchall()
    db.db.execute(f"ATTACH '{base_path}' AS b")
    src = [m for (m,) in q("""SELECT m.name FROM module m LEFT JOIN b.module o USING(name)
                              WHERE o.src_hash IS NOT m.src_hash""")]
    iface = [m for (m,) in q("""SELECT m.name FROM module m LEFT JOIN b.module o USING(name)
                                WHERE o.interface IS NOT m.interface""")]
    front = set(src) | {m for (m,) in q(
        f"SELECT mod FROM imports WHERE imported IN ({','.join('?' * len(iface))})", *iface)}
    facts = {}
    for t in FACT_TABLES:
        facts[t] = q(f"""SELECT COUNT(DISTINCT key) FROM (
                           SELECT * FROM (SELECT key, val FROM {t} EXCEPT SELECT key, val FROM b.{t})
                           UNION ALL
                           SELECT * FROM (SELECT key, val FROM b.{t} EXCEPT SELECT key, val FROM {t}))""")[0][0]
    dirty = [m for (m,) in q("""SELECT module FROM slice_hash n LEFT JOIN b.slice_hash o USING(module)
                                WHERE o.hash IS NOT n.hash
                                UNION SELECT module FROM b.slice_hash o
                                WHERE module NOT IN (SELECT module FROM slice_hash)
                                ORDER BY 1""")]
    total = q("SELECT COUNT(*) FROM slice_hash")[0][0]
    # locality: names of entities present in both builds that changed although their owner's
    # source did not
    moved = dict(q(f"""SELECT n.kind, COUNT(*) FROM names n JOIN b.names o USING(kind, entity)
                       WHERE n.name != o.name AND n.owner NOT IN ({','.join('?' * len(src))})
                       GROUP BY n.kind""", *src))
    why = {}
    for m in dirty:
        added = q("SELECT row FROM slice WHERE module = ? EXCEPT SELECT row FROM b.slice WHERE module = ?", m, m)
        gone = q("SELECT row FROM b.slice WHERE module = ? EXCEPT SELECT row FROM slice WHERE module = ?", m, m)
        why[m] = (len(added), len(gone), [r[0] for r in gone[:1]], [r[0] for r in added[:1]])
    db.db.close()
    return {"src": src, "iface": iface, "front": front, "facts": facts, "dirty": dirty, "total": total,
            "why": why, "moved": moved}


def contract_demo():
    print("\n== Contract checks (rules R1 and R2) ==")
    db = FactDB(":memory:")
    g.schema(db)
    try:
        db.cell_table("ctor_anno", EnrichAnnoToday, 1)
    except MergeLawError as e:
        print("R1 rejected a merge:", str(e).splitlines()[0])
        print("   ", str(e).splitlines()[1])
    try:
        db.rule(1, "gc_leaf_early", [("allocates", "neg")], ["reach"], None)
    except StratumError as e:
        print("R2 rejected a rule: ", e)


def determinism_demo():
    print("\n== Determinism (rule R3): same facts, shuffled derivation order ==")
    mods = g.load_sources(COMPILER)
    sql = {t: f"SELECT key, val FROM {t} ORDER BY key" for t in FACT_TABLES}
    for k in g.KINDS:
        sql["names:" + k] = f"SELECT entity, name FROM names WHERE kind = '{k}' ORDER BY entity"
    sql["slice_hash"] = "SELECT module, hash FROM slice_hash ORDER BY module"
    fix_spec = {k: ("stable" if k == "spec" else "counter") for k in g.KINDS}
    for label, naming in (("canonical", "canonical"), ("discovery", "discovery"), ("fix-spec", fix_spec)):
        hashes = []
        for seed in (None, 1, 2):
            db = g.build(None, os.path.join(OUT, f"det-{label}-{seed}.sqlite"), naming, seed, mods)
            hashes.append({t: db.table_hash(s) for t, s in sql.items()})
            db.db.close()
            os.remove(os.path.join(OUT, f"det-{label}-{seed}.sqlite"))
        same = [t for t in sql if len({hh[t] for hh in hashes}) == 1]
        diff = [t for t in sql if t not in same]
        print(f"  {label:9}: identical across 3 orders: {', '.join(same)}")
        if diff:
            print(f"  {'':9}  DIFFERENT: {', '.join(diff)}")


def main():
    os.makedirs(OUT, exist_ok=True)
    t0 = time.time()
    mods = g.load_sources(COMPILER)
    t1 = time.time()
    base = {}
    for cname, naming in CONFIGS:
        p = os.path.join(OUT, f"base-{cname}.sqlite")
        g.build(None, p, naming, None, mods).db.close()
        base[cname] = p
    t2 = time.time()
    db = FactDB(base["stable"])
    one = lambda sql: db.db.execute(sql).fetchone()[0]
    stats = dict(
        modules=one("SELECT COUNT(*) FROM module"), defs=one("SELECT COUNT(*) FROM def"),
        refs=one("SELECT COUNT(*) FROM ref"), reached=one("SELECT COUNT(*) FROM reach"),
        gc_leaf=one("SELECT COUNT(*) FROM gc_leaf"),
        top=one("SELECT COUNT(*) FROM budget JOIN reach USING(key) WHERE budget.val = 99"),
        inline=one("SELECT COUNT(*) FROM inline_once"), rows=one("SELECT SUM(rows) FROM slice_hash"),
        units=one("SELECT COUNT(*) FROM slice_hash"),
        names=", ".join(f"{n} {k}" for k, n in db.db.execute(
            "SELECT kind, COUNT(*) FROM names GROUP BY kind ORDER BY kind")),
    )
    db.db.close()
    print("== Baseline: the compiler's own source ==")
    print("  {modules} modules, {defs} definitions, {refs} reference edges; {reached} reached from main".format(**stats))
    print("  {gc_leaf} gc-leaf, {top} with budget Top, {inline} inline-once".format(**stats))
    print("  identities: {names}".format(**stats))
    print("  {units} units (owner modules + the type table), {rows} slice rows".format(**stats))
    print(f"  parse+resolve {t1 - t0:.1f}s; strata 1-4 + slices {(t2 - t1) / len(CONFIGS):.1f}s per build")

    results = {}
    for name, desc, changes in EDITS:
        tree = make_tree(name, changes)
        emods = g.load_sources(tree)
        for cname, naming in CONFIGS:
            p = os.path.join(OUT, f"{name}-{cname}.sqlite")
            g.build(None, p, naming, None, emods).db.close()
            results[(name, cname)] = compare(p, base[cname])
            if cname not in ("counter", "stable"):
                os.remove(p)
        shutil.rmtree(tree)

    print("\n== Edits: who re-runs after type checking ==")
    print("  front   = modules Elm's front end recompiles (source changed, or an import's interface did)")
    print("  today   = units whose post-typecheck work re-runs today (all of them: whole-program)")
    print("  facts   = keyed fact rows that changed (reach/allocates/budget/gc_leaf/callers/inline_once)")
    print("  counter = units whose slice changed, every identity minted from a whole-run counter")
    print("  stable  = units whose slice changed, every identity named by a stable key\n")
    print(f"  {'edit':4} {'front':>5} {'today':>5} {'facts':>5} {'counter':>7} {'stable':>6}  description")
    for name, desc, _ in EDITS:
        c, d = results[(name, "stable")], results[(name, "counter")]
        nf = sum(c["facts"].values())
        print(f"  {name:4} {len(c['front']):5} {c['total']:5} {nf:5} {len(d['dirty']):7} {len(c['dirty']):6}  {desc}")

    print("\n== Which identities need stable names: one kind left on its counter, the rest stable ==")
    print("  dirty units (and, in brackets, names of that kind that moved outside the edited modules)\n")
    print(f"  {'edit':4} " + " ".join(f"{k:>13}" for k in g.KINDS))
    tot = {k: [0, 0] for k in g.KINDS}
    for name, _, _ in EDITS:
        cells = []
        for k in g.KINDS:
            r = results[(name, "only-" + k)]
            mv = r["moved"].get(k, 0)
            tot[k][0] += len(r["dirty"])
            tot[k][1] += mv
            cells.append(f"{len(r['dirty']):5} ({mv:5})")
        print(f"  {name:4} " + " ".join(f"{c:>13}" for c in cells))
    print(f"  {'sum':4} " + " ".join(f"{f'{a:5} ({b:5})':>13}" for a, b in tot.values()))
    print(f"  {'all stable':10} sum of dirty units: {sum(len(results[(n, 'stable')]['dirty']) for n, _, _ in EDITS)}")

    print("\n== The converse: one kind made stable, the rest left on counters (dirty units) ==\n")
    print(f"  {'edit':4} {'none':>6} " + " ".join(f"{k:>7}" for k in g.KINDS) + f" {'all':>6}")
    sums = [0] * (len(g.KINDS) + 2)
    for name, _, _ in EDITS:
        row = [len(results[(name, "counter")]["dirty"])] + [
            len(results[(name, "fix-" + k)]["dirty"]) for k in g.KINDS] + [len(results[(name, "stable")]["dirty"])]
        sums = [a + b for a, b in zip(sums, row)]
        print(f"  {name:4} {row[0]:6} " + " ".join(f"{v:7}" for v in row[1:-1]) + f" {row[-1]:6}")
    print(f"  {'sum':4} {sums[0]:6} " + " ".join(f"{v:7}" for v in sums[1:-1]) + f" {sums[-1]:6}")

    print("\n== Why each slice changed, all names stable (rows removed -> added; first example) ==")
    for name, _, _ in EDITS:
        c = results[(name, "stable")]
        nz = {t: n for t, n in c["facts"].items() if n}
        print(f"  {name}: facts changed {nz or '{}'}")
        for m in c["dirty"][:4]:
            a, r, old, new = c["why"][m]
            print(f"     {m}: -{r} +{a}")
            if old:
                print(f"        - {old[0][:120]}")
            if new:
                print(f"        + {new[0][:120]}")
        if len(c["dirty"]) > 4:
            print(f"     ... and {len(c['dirty']) - 4} more")

    contract_demo()
    determinism_demo()
    print("  fix-spec emits in sorted order, so its counters pass this check, yet the converse table")
    print("  shows them renumbering across edits: determinism is necessary, locality is the real test.")


if __name__ == "__main__":
    main()
