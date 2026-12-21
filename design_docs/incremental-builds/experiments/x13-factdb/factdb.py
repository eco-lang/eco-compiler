"""A small fact database with Cinch-style discipline, stored in SQLite.

Three rules, each checked rather than assumed:

  R1  Keyed cells only grow.  Every derived table is a map key -> value whose values live
      in a declared lattice.  Writes go through the lattice's merge; the engine asserts
      that each write moves the cell up (merge(new, old) == new).  Merge laws
      (associative, commutative, idempotent) are checked exhaustively over each lattice's
      sample domain when the lattice is declared.

  R2  Aggregates and negation wait.  Every rule declares what it reads and how ('pos',
      'neg' or 'agg').  A 'neg'/'agg' read must be of a table whose writers all sit in a
      strictly earlier stratum; 'pos' reads may be of the same stratum (recursion is fine).
      Violations are rejected when the rule is registered.

  R3  Output is canonical.  Tables are read back with ORDER BY key, and hashes are taken
      over the sorted rows, so a result depends on the *set* of facts, never on the order
      they were derived in.  `determinism_check` re-runs a stratum with shuffled
      seeds/worklist and compares hashes.
"""

import hashlib
import itertools
import json
import random
import sqlite3


class MergeLawError(Exception):
    pass


class StratumError(Exception):
    pass


class Lattice:
    def __init__(self, name, bottom, merge, sample, show=str):
        self.name, self.bottom, self.merge, self.sample, self.show = name, bottom, merge, sample, show

    def check_laws(self):
        """Exhaustive check of the join laws over the sample domain. Returns violations."""
        bad = []
        m = self.merge
        for a, b in itertools.product(self.sample, repeat=2):
            if m(a, b) != m(b, a):
                bad.append(f"not commutative: merge({a!r},{b!r})={m(a, b)!r} but merge({b!r},{a!r})={m(b, a)!r}")
        for a in self.sample:
            if m(a, a) != a:
                bad.append(f"not idempotent: merge({a!r},{a!r})={m(a, a)!r}")
            if m(self.bottom, a) != a:
                bad.append(f"bottom is not a unit: merge(bottom,{a!r})={m(self.bottom, a)!r}")
        for a, b, c in itertools.product(self.sample, repeat=3):
            if m(m(a, b), c) != m(a, m(b, c)):
                bad.append(f"not associative at ({a!r},{b!r},{c!r})")
        return bad


# ---- the lattices used by the global phase -------------------------------------------------

BoolOr = Lattice("BoolOr", 0, lambda a, b: a | b, [0, 1])

TOP = 99


def max_cap(k):
    """Integers 0..k-1, with everything >= k collapsed to TOP: cap-hoisting's `Budget n | Top`."""
    def merge(a, b):
        v = max(a, b)
        return TOP if v >= k else v
    return Lattice(f"MaxCap{k}", 0, merge, list(range(k)) + [TOP],
                   show=lambda v: "Top" if v == TOP else str(v))


def const(name):
    """Each key is written once; a second, different write is a conflict, not a choice."""
    CONFLICT = "<conflict>"

    def merge(a, b):
        if a is None:
            return b
        if b is None or a == b:
            return a
        return CONFLICT
    return Lattice(name, None, merge, [None, "x", "y", CONFLICT])


# A model of today's `enrichAnno` (10 §3.3): (LTop, LPartial) -> Top but (LPartial, LTop) ->
# LPartial.  It is declared only to show that the law check rejects it.
def _enrich_anno(a, b):
    if a == "bot":
        return b
    if b == "bot":
        return a
    if a == "Top":
        return "Top"
    if a == "Partial" and b == "Top":
        return "Partial"
    return a if a == b else "Top"


EnrichAnnoToday = Lattice("enrichAnno(today)", "bot", _enrich_anno, ["bot", "Top", "Partial", "Set"])


# ---- the database ----------------------------------------------------------------------------

class FactDB:
    def __init__(self, path):
        self.db = sqlite3.connect(path)
        self.db.execute("PRAGMA journal_mode=OFF")
        self.db.execute("PRAGMA synchronous=OFF")
        self.cells = {}        # name -> (lattice, stratum)
        self.writers = {}      # table -> set of strata of rules that write it
        self.rules = []        # (stratum, name, fn, reads, writes)
        self.base = set()

    # -- schema --
    def base_table(self, name, cols, key=None):
        """An input relation (stratum 0): a set of rows."""
        pk = f", PRIMARY KEY ({', '.join(key)})" if key else ""
        self.db.execute(f"CREATE TABLE {name} ({', '.join(cols)}{pk})")
        self.base.add(name)
        self.writers[name] = {0}

    def cell_table(self, name, lattice, stratum):
        bad = lattice.check_laws()
        if bad:
            raise MergeLawError(f"{name}: lattice {lattice.name} is not a join-semilattice:\n  " + "\n  ".join(bad[:4]))
        self.db.execute(f"CREATE TABLE {name} (key TEXT PRIMARY KEY, val) WITHOUT ROWID")
        self.cells[name] = (lattice, stratum)

    def rule(self, stratum, name, reads, writes, fn):
        """Register a rule. reads: [(table, 'pos'|'neg'|'agg')], writes: [cell table]."""
        for t in writes:
            if t not in self.cells:
                raise StratumError(f"{name}: writes {t}, which is not a declared cell table")
            if self.cells[t][1] != stratum:
                raise StratumError(f"{name}: writes {t} (stratum {self.cells[t][1]}) from stratum {stratum}")
        for t, mode in reads:
            ws = self.writers.get(t, set()) | ({self.cells[t][1]} if t in self.cells else set())
            if not ws:
                raise StratumError(f"{name}: reads {t}, which nothing writes")
            if mode == "pos" and max(ws) > stratum:
                raise StratumError(f"{name} (stratum {stratum}) reads {t}, written in stratum {max(ws)}")
            if mode in ("neg", "agg") and max(ws) >= stratum:
                raise StratumError(
                    f"{name} (stratum {stratum}) takes {mode} of {t}, which is still being written "
                    f"in stratum {max(ws)}: rule R2 needs it settled first")
        for t in writes:
            self.writers.setdefault(t, set()).add(stratum)
        self.rules.append((stratum, name, fn, reads, writes))

    # -- cells --
    def write_cells(self, table, items):
        """Join (key, val) pairs into a cell table with its declared merge; returns changed keys."""
        lat = self.cells[table][0]
        cur = dict(self.db.execute(f"SELECT key, val FROM {table}"))
        changed = []
        for k, v in items:
            old = cur.get(k, lat.bottom)
            new = lat.merge(old, v)
            assert lat.merge(new, old) == new, f"{table}[{k}] moved down: {old!r} -> {new!r}"
            if new != old:
                cur[k] = new
                changed.append(k)
        self.db.executemany(f"INSERT OR REPLACE INTO {table} VALUES (?, ?)", [(k, cur[k]) for k in changed])
        return changed

    def cell(self, table):
        return dict(self.db.execute(f"SELECT key, val FROM {table}"))

    # -- evaluation --
    def run(self, ctx=None):
        for s in sorted({r[0] for r in self.rules}):
            for _, name, fn, _, _ in [r for r in self.rules if r[0] == s]:
                fn(self, ctx)
        self.db.commit()

    def table_hash(self, sql):
        """R3: hash of a query's rows in canonical order (the query must ORDER BY its key)."""
        dig = hashlib.sha256()
        for row in self.db.execute(sql):
            dig.update(json.dumps(row).encode())
        return dig.hexdigest()[:16]


def propagate(db, cell, lattice, seeds, edges, transfer, order_seed=None):
    """Worklist least fixpoint for one cell table.

    seeds:    {key: value}
    edges:    {key: [dependent keys]}: when key's cell changes, each dependent d gets
              transfer(value_of_key) joined in.
    Values are held in memory and flushed through `write_cells` at the end, so the
    monotonicity assertion still sees every final write.
    """
    val = {}
    work = list(seeds.items())
    rng = random.Random(order_seed) if order_seed is not None else None
    if rng:
        rng.shuffle(work)
    pending = []
    for k, v in work:
        old = val.get(k, lattice.bottom)
        new = lattice.merge(old, v)
        if new != old:
            val[k] = new
            pending.append(k)
    while pending:
        if rng:
            k = pending.pop(rng.randrange(len(pending)))
        else:
            k = pending.pop()
        out = transfer(val[k])
        for d in edges.get(k, ()):
            old = val.get(d, lattice.bottom)
            new = lattice.merge(old, out)
            if new != old:
                val[d] = new
                pending.append(d)
    db.write_cells(cell, sorted(val.items()))
    return val
