#!/usr/bin/env python3
"""Reads the facts that a build leaves for the next one (names.facts, Compiler/Facts/Parts.elm), for the checks that compare them.

`load` takes the facts out of a project's caches: the content of the index, and that of each part that it names. Two builds left the same
facts when these are equal byte for byte. `difference` says where they are not. `canonical` gives the facts without what hangs on the compiler's
executable, for comparing what two compilers left.

usage: facts_files.py FOLDER            what fills the files in the caches under FOLDER
       facts_files.py FOLDER OTHER      where the facts of two folders differ; exit 0 iff they do not
"""

import hashlib
import os
import sys

PART, INDEX = 6, 7
HEADER = 112
VERSION = 8


class Reader:
    def __init__(self, data):
        self.data, self.at = data, 0
        self.spent = {}

    def u(self):
        n = shift = 0
        while True:
            b = self.data[self.at]
            self.at += 1
            n |= (b & 127) << shift
            shift += 7
            if b < 128:
                return n

    def take(self, n):
        self.at += n
        return self.data[self.at - n:self.at]

    def text(self):
        return self.take(self.u()).decode("utf-8")

    def many(self, one):
        return [one() for _ in range(self.u())]

    def many_text(self):
        return self.many(self.text)

    def numbers(self):
        return self.many(self.u)

    def row(self):
        return self.u(), self.numbers(), self.numbers(), self.numbers()

    def wide(self):
        return self.take(13).hex()

    def hash(self, spans=None):
        """A hash that may be absent. With `spans`, the place of its 16 bytes is added to that list."""
        if not self.u():
            return ""
        if spans is not None:
            spans.append((self.at, self.at + 16))
        return self.take(16).hex()

    def pair(self):
        return self.text(), self.hash()

    def item(self):
        if self.u() == 0:
            return None
        return self.stored()

    def stored(self):
        has, rows, specs = self.u(), self.numbers(), self.numbers()
        strings, lambdas = self.numbers() if has & 1 else [], self.numbers() if has & 2 else []
        return dict(rows=rows, strings=strings, specs=specs, lambdas=lambdas, vars=self.u() if has & 4 else 0, blob=self.take(self.u()).hex())

    def field(self, name, one):
        start = self.at
        value = one()
        self.spent[name] = self.spent.get(name, 0) + self.at - start
        return value


def named(tables, item):
    """An item with its links resolved to texts, so that items of two files can be compared."""
    if item is None:
        return None
    return dict(rows=[tables["row"](i) for i in item["rows"]], strings=[tables["strings"][i] for i in item["strings"]], specs=[tables["name"](i) for i in item["specs"]],
                lambdas=[tables["strings"][i] for i in item["lambdas"]], vars=item["vars"], blob=item["blob"])


def tables_of(strings, rows, names, symbols):
    known = {}

    def row(i):
        if i not in known:
            tag, nums, ss, kids = rows[i]
            known[i] = f"({tag} {' '.join(map(str, nums))} {' '.join(strings[s] for s in ss)} {' '.join(map(row, kids))})"
        return known[i]

    return dict(strings=strings, row=row, name=lambda i: symbols.get(names[i], names[i]))


def part_of(data, symbols, stamped=None):
    """The content of a part file as a dict from a path to a value. With `stamped`, a list, the places of the bytes that hang on the compiler's
    executable are added to it (`canonical`)."""
    r = Reader(data)
    assert r.u() == VERSION
    said = {}
    label = r.text()
    said["unit"] = r.hash(stamped)
    said["hoisted"] = r.u()
    strings, rows, names = r.field("strings", lambda: r.many(r.text)), r.field("rows", lambda: r.many(r.row)), r.field("names", lambda: r.many(r.wide))
    t = tables_of(strings, rows, names, symbols)

    def spec():
        symbol = r.field("symbols", r.text)
        for kind in ("source", "inline", "optimize", "closures", "emit"):
            said[f"{symbol} {kind}"] = named(t, r.field(kind, r.item))
        for kind in ("source", "inline", "optimize", "emit"):
            said[f"{symbol} offer {kind}"] = r.field("offers", r.wide)
        said[f"{symbol} slice"] = r.field("slices", lambda: r.hash(stamped))
        for kind in ("before", "inlined", "final", "stamped", "copies", "called"):
            said[f"{symbol} {kind}"] = [t["name"](i) for i in r.field("refs", r.numbers)]

    r.many(spec)

    def ask():
        other, asked, values = r.text(), r.numbers(), r.wide()
        said[f"asks {other}"] = [t["name"](i) for i in asked], values

    r.field("asks", lambda: r.many(ask))
    said["through"] = [t["name"](i) for i in r.field("asks", r.numbers)]
    for kind in ("layouts", "layoutsHash", "erasures", "tested"):
        said[kind] = r.field(kind, r.wide) if kind == "layoutsHash" else [t["row"](i) for i in r.field(kind, r.numbers)]
    said["members"] = r.field("members", lambda: r.many(lambda: (t["row"](r.u()), strings[r.u()])))
    assert r.at == len(data)
    return label, said, r.spent


def index_of(data, symbols, stamped=None):
    """The content of the index as a dict from a path to a value, the parts that it names with their files, and the bytes that each kind of thing
    takes. `stamped` is as in `part_of`."""
    r = Reader(data)
    assert r.u() == VERSION
    said = {"state": r.hash(), "definitions": r.hash(), "readers": r.hash()}
    said["buckets"] = r.field("buckets", lambda: r.many(lambda: (r.text(), r.u())))
    said["blocked"] = r.field("blocked", lambda: r.many(lambda: (r.u() << 26) + r.u()))
    said["homeTypes"] = r.field("homeTypes", lambda: r.many(lambda: (r.text(), r.wide())))
    said["roots"] = [symbols.get(name, name) for name in r.field("roots", lambda: r.many(r.wide))]
    forms = tables_of(r.field("forms", lambda: r.many(r.text)), r.field("forms", lambda: r.many(r.row)), [], symbols)
    said["erased"] = [forms["row"](i) for i in r.field("forms", r.numbers)]
    for kind in ("nullable", "tagged"):
        said[kind] = [(forms["row"](i), form) for i, form in r.field("forms", lambda: r.many(lambda: (r.u(), r.text())))]
    parts, widths = [], []

    def part():
        label, file, unit, sections, count, asks = r.text(), r.hash(stamped), r.hash(stamped), r.many(r.pair), r.u(), r.numbers()
        parts.append((label, file))
        widths.append((label, count, r.u()))
        said[f"part {label}"] = file, unit, sections, count, asks

    r.field("parts", lambda: r.many(part))
    for label, count, width in widths:
        rows_of(r.take(width), label, count, said, symbols, r.spent)
    assert r.at == len(data)
    return said, parts, r.spent


def rows_of(data, label, count, said, symbols, spent):
    """Adds what the rows that the index has of a part say (Parts.Segment) to `said`."""
    r = Reader(data)
    own, others = r.u(), r.u()
    assert own == count, label
    names = [r.wide() for _ in range(own + others)]
    spent["names"] = spent.get("names", 0) + 13 * len(names)

    def block(kind):
        width = r.u()
        spent[kind] = spent.get(kind, 0) + width
        return Reader(r.take(width))

    cols, globs, links, holds, tables, made, adds, graph, chain = [block(kind) for kind in ("cols", "globals", "links", "holds", "tables", "madeAs", "adds", "graph", "chain")]
    assert r.at == len(data), label
    made_strings, made_rows = tables.u(), tables.u()
    strings = Reader(tables.take(tables.u())).many_text()
    rows = tables.many(tables.row)
    assert tables.at == len(tables.data) and made_strings <= len(strings) and made_rows <= len(rows), label
    t = tables_of(strings, rows, names, symbols)
    name = [t["name"](i) for i in range(own)]
    said[f"rows {label}"] = name, made_strings, made_rows
    texts = globs.many(globs.text)
    for i in range(own):
        flags = cols.take(1)[0]
        assert flags < 64 and not flags & 16, label
        said[f"{name[i]} global"] = texts[globs.u()], texts[globs.u()], flags & ~8, cols.u(), cols.u()
        said[f"{name[i]} decided"] = cols.wide() if flags & 8 else None
        said[f"{name[i]} refs"] = [t["name"](k) for k in links.numbers()]
        more = links.take(1)[0]
        assert more < 4, label
        said[f"{name[i]} needs"] = [t["name"](k) for k in links.numbers()] if more & 1 else []
        said[f"{name[i]} edges"] = [t["name"](k) for k in links.numbers()] if more & 2 else None
        said[f"{name[i]} holds"] = []
        said[f"{name[i]} madeAs"] = None
    for _ in range(holds.u()):
        at = holds.u()
        said[f"{name[at]} holds"] = holds.many(lambda: (holds.u() << 26) + holds.u())
    for _ in range(made.u()):
        at = made.u()
        said[f"{name[at]} madeAs"] = named(t, made.stored())
    for kind, section in (("adds", adds), ("graph", graph), ("chain", chain)):
        ends = [int.from_bytes(section.take(4), "little") for _ in range(own)]
        start = 0
        for i, end in enumerate(ends):
            assert end >= start, label
            if end == start:
                said[f"{name[i]} {kind}"] = None
            else:
                item = Reader(section.take(end - start))
                said[f"{name[i]} {kind}"] = named(t, item.stored())
                assert item.at == len(item.data), label
            start = end
    for section in (cols, globs, links, holds, made, adds, graph, chain):
        assert section.at == len(section.data), label


def entries(folder):
    """kind -> list of (key, content) of the facts in the caches under `folder`."""
    found = {PART: {}, INDEX: {}}
    for where, _, names in os.walk(folder):
        for name in names:
            if name.endswith(".ecuk"):
                with open(os.path.join(where, name), "rb") as f:
                    header = f.read(HEADER)
                    kind = int.from_bytes(header[8:12], "little")
                    if header[:4] == b"ECUK" and kind in found:
                        found[kind][name[:-5]] = f.read()
    return found


def load(folder):
    """The facts in the caches under `folder`, or None unless there is one index and every part that it names. {"": the index, label: a part}

    The hash of the definitions file is left out of the index. That file holds the hash of each module's typed graph as it was when the
    module was last computed, so it is not that of a clean build after an edit that only moves code (Builder.Generate.countedArtefacts)."""
    found = entries(os.path.join(folder, "eco-stuff"))
    if len(found[INDEX]) != 1:
        return None
    index = next(iter(found[INDEX].values()))
    said, parts, _ = index_of(index, {})
    if not all(file in found[PART] for file in [said["readers"]] + [file for _, file in parts]):
        return None
    at = 1 + 17 + 1
    index = index[:at] + bytes(16) + index[at + 16:]
    return {"": index, **{label: found[PART][file] for label, file in parts}}


def canonical(facts):
    """A result of `load` with every field that hangs on the compiler's executable set to zero, or None for None.

    The key of a unit and the hash of a slice have the stamp of the store in them (`Compiler.GenerateMlir.Slices.stamp`), and the stamp has the hash
    of the executable. So two builds of one program by two compilers that make the same code leave facts that differ in three kinds of field: in a
    part, the key of its unit and the slice of each specialization; in the index, for each part, the hash of its file and the key of its unit.
    Everything else is the same bytes, in the same order, and is left as it is here. What this cannot show, then, is a key or a slice that is not
    the one that this compiler makes for the code: for that, compare with a build of the same compiler."""
    if facts is None:
        return None
    found = {}
    for label, data in facts.items():
        stamped = []
        if label == "":
            index_of(data, {}, stamped)
        else:
            part_of(data, {}, stamped)
        plain = bytearray(data)
        for start, end in stamped:
            plain[start:end] = bytes(end - start)
        found[label] = bytes(plain)
    return found


def symbols_in(facts):
    """name -> symbol, of the specializations of all parts. Read from the parts themselves, whose own names come first."""
    symbols = {}
    for label, data in facts.items():
        if label:
            r = Reader(data)
            r.u(), r.text(), r.hash(), r.u(), r.many(r.text), r.many(r.row)
            names, count = r.many(r.wide), r.u()
            _ = count
            own = []

            def spec():
                own.append(r.text())
                for _ in range(5):
                    r.item()
                r.take(52), r.hash()
                for _ in range(6):
                    r.numbers()

            for _ in range(count):
                spec()
            symbols.update(zip(names, own))
    return symbols


def difference(a, b, most=8):
    """Where two results of `load` differ, in words, or None."""
    if a is None or b is None:
        return "a build did not leave an index with all of its parts"
    if a == b:
        return None
    symbols = {**symbols_in(a), **symbols_in(b)}
    said = []
    for label in sorted(set(a) | set(b), key=lambda label: (label == "", label)):
        if a.get(label) == b.get(label):
            continue
        if label not in a or label not in b:
            said.append(f"part {label} is only in the {'second' if label not in a else 'first'}")
            continue
        x, y = [index_of(d[label], symbols)[0] if label == "" else part_of(d[label], symbols)[1] for d in (a, b)]
        keys = [k for k in list(x) + [k for k in y if k not in x] if x.get(k) != y.get(k)]
        where = label or "the index"
        if not keys:
            said.append(f"{where}: the same content in another order")
        for k in keys[:3]:
            u, v = str(x.get(k)), str(y.get(k))
            at = next((i for i, (p, q) in enumerate(zip(u, v)) if p != q), min(len(u), len(v)))
            said.append(f"{where}: {k}: ...{u[max(0, at - 60):at + 60]}... against ...{v[max(0, at - 60):at + 60]}...")
    return f"{len(said)} differences: " + "\n    ".join(said[:most])


def main():
    if len(sys.argv) not in (2, 3):
        sys.exit(__doc__)
    found = [load(d) for d in sys.argv[1:]]
    if len(found) == 2:
        said = difference(*found)
        print(said or "the same facts")
        sys.exit(1 if said else 0)
    facts = found[0]
    if facts is None:
        sys.exit("no facts")
    print(f"index {len(facts[''])} bytes, {len(facts) - 1} parts of {sum(map(len, facts.values())) - len(facts[''])} bytes, hash {hashlib.md5(b''.join(facts[k] for k in sorted(facts))).hexdigest()[:12]}")
    print("index:", dict(sorted(index_of(facts[""], {})[2].items(), key=lambda kv: -kv[1])))
    total = {}
    for label, data in facts.items():
        if label:
            for kind, n in part_of(data, {})[2].items():
                total[kind] = total.get(kind, 0) + n
    print("parts:", dict(sorted(total.items(), key=lambda kv: -kv[1])))


if __name__ == "__main__":
    main()
