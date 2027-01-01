#!/usr/bin/env python3
"""Reads the facts that a build leaves for the next one (names.facts; Compiler/Facts/UnitFile.elm for the file of a part, Compiler/Facts/IndexFile.elm
for the index), for the checks that compare them.

`load` takes the facts out of a project's caches: the content of the index, and that of each part that it names. Two builds left the same
facts when these are equal byte for byte. `difference` says where they are not. `canonical` gives the facts without what hangs on the compiler's
executable, for comparing what two compilers left.

usage: facts_files.py FOLDER            what fills the files in the caches under FOLDER
       facts_files.py FOLDER OTHER      where the facts of two folders differ; exit 0 iff they do not
"""

import hashlib
import os
import struct
import sys

PART, INDEX = 6, 7
HEADER = 112
# The format of the file of a part (UnitFile.format). That of the index is INDEX_FORMAT, below.
PART_VERSION = 9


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


class NotAPart(AssertionError):
    """The bytes are not the file of a part: a check of `Part` failed."""


def need(holds, what):
    if not holds:
        raise NotAPart(what)


KINDS = ("source", "inline", "optimize", "closures", "emit", "adds", "graph", "chain")
LISTS = ("inlined", "copies", "called", "before", "final", "stamped")
HEAD, NAME, RECORD = 52, 13, 112


class Part:
    """The file of a part, read whole (format 9, Compiler/Facts/UnitFile.elm; the layout is in the comment at the top of that module).

    The file is read by the positions that it gives, as the compiler reads it, and every check that the compiler's `decode` makes is made here,
    written a second time: a file that this takes is one that the compiler takes whole. `NotAPart` is raised for any other. Numbers are 32 bits,
    little end first, but for `v`, a number of 7 bits a byte, low bits first, in as few bytes as it needs and five at most.

    Beside what the file says (`label`, `unit`, `hoisted`, `strings`, `rows`, `names`, `specs`, `asks`, `through`, `layouts`, `layoutsHash`,
    `erasures`, `tested`, `members`), `where` has the positions of its pieces, for the tests that damage one: `names`, `directory`, `strings`
    (the position table), `rows` (its table), `text`, `types`, `areas`, `tail`, `records` (of each function), `lists` (where each function has
    the count of each of its six lists), `places` (of the rows of each function) and `tail lists` (where the tail has the count of each list).
    `stamped` are the places of the bytes that hang on the compiler's executable, and `spent` the bytes that each kind of thing takes."""

    def __init__(self, data):
        self.data = data
        need(len(data) >= HEAD, "shorter than its head")
        version, specs, names, strings, rows, self.hoisted, label, flags = (self.word(4 * i) for i in range(8))
        tail = self.word(48)
        directory = HEAD + NAME * names
        string_table = directory + RECORD * specs
        row_table = string_table + 4 * (strings + 1)
        text = row_table + 4 * (rows + 1)
        need(version == PART_VERSION, "another format")
        need(tail <= len(data) and text <= tail, "the tables do not end before the tail, or the tail not in the file")
        need(specs <= names, "more functions than names")
        need(label + 1 + specs == strings, "the strings are not those of the rows, the label and the symbols")
        self.unit = self.hash(28)
        types, areas = self.word(row_table - 4), self.word(text - 4)
        first = self.word(directory + 108) if specs else tail
        need(self.word(string_table) == text <= types == self.word(row_table) <= areas <= tail and first == areas, "the pieces do not follow each other")
        self.where = dict(names=HEAD, directory=directory, strings=string_table, rows=row_table, text=text, types=types, areas=areas, tail=tail, records=[], lists=[], places=[])
        self.stamped = [(32, 48)]
        self.spent = dict(names=NAME * names, directory=RECORD * specs, positions=4 * (strings + rows + 2), strings=types - text, rows=areas - types, tail=len(data) - tail)
        self.names = [data[HEAD + NAME * i:HEAD + NAME * (i + 1)].hex() for i in range(names)]
        texts = []
        for i in range(strings):
            start, end = self.word(string_table + 4 * i), self.word(string_table + 4 * i + 4)
            need(text <= start <= end <= types, f"string {i} is not among the strings")
            texts.append(data[start:end].decode("utf-8"))
        self.strings, self.label = texts[:label], texts[label]
        self.rows = []
        for i in range(rows):
            start, end = self.word(row_table + 4 * i), self.word(row_table + 4 * i + 4)
            need(types <= start and end <= areas, f"type row {i} is not among the type rows")
            tag, at = self.v(start)
            nums, at = self.numbers(at)
            ss, at = self.numbers(at)
            kids, at = self.numbers(at)
            need(at == end, f"type row {i} does not end where the next one starts")
            need(all(kid < i for kid in kids), f"type row {i} names a row that is not before it")
            self.rows.append((tag, nums, ss, kids))
        self.specs = []
        for position in range(specs):
            record = directory + RECORD * position
            lists = self.word(record + 108)
            end = self.word(record + RECORD + 108) if position + 1 < specs else tail
            need(self.word(record) == label + 1 + position, f"function {position} has another symbol than its own")
            need(areas <= lists and end <= tail, f"the area of function {position} is not among the areas")
            places = [self.word(record + 76 + 4 * k) for k in range(8)]
            spec = dict(symbol=texts[label + 1 + position], offers=[data[record + 4 + NAME * k:record + 4 + NAME * (k + 1)].hex() for k in range(4)], slice=self.hash(record + 56))
            self.stamped.append((record + 60, record + 76))
            at, counts = lists, []
            for name in LISTS:
                counts.append(at)
                spec[name], at = self.numbers(at)
            self.spent["refs"] = self.spent.get("refs", 0) + at - lists
            starts = [place for place in places if place] + [end]
            need(at == starts[0], f"the lists of function {position} do not end where its first row starts")
            for kind, place in zip(KINDS, places):
                if place == 0:
                    spec[kind] = None
                else:
                    starts.pop(0)
                    need(areas <= place and starts[0] <= tail, f"the {kind} row of function {position} is not among the areas")
                    spec[kind] = self.stored(place, starts[0], f"the {kind} row of function {position}")
                    self.spent[kind] = self.spent.get(kind, 0) + starts[0] - place
            self.where["records"].append(record)
            self.where["lists"].append(counts)
            self.where["places"].append(places)
            self.specs.append(spec)
        counts = self.where["tail lists"] = {}
        count, at = self.v(tail)
        self.asks = []
        for _ in range(count):
            width, at = self.v(at)
            need(at + width <= len(data), "the label of an ask does not end in the file")
            other = data[at:at + width].decode("utf-8")
            asked, at = self.numbers(at + width)
            self.asks.append((other, asked, self.take(at, NAME).hex()))
            at += NAME
        for name in ("through", "layouts"):
            counts[name] = at
            value, at = self.numbers(at)
            setattr(self, name, value)
        self.layoutsHash = self.take(at, NAME).hex()
        at += NAME
        for name in ("erasures", "tested"):
            counts[name] = at
            value, at = self.numbers(at)
            setattr(self, name, value)
        counts["members"] = at
        count, at = self.v(at)
        self.members = []
        for _ in range(count):
            member, at = self.v(at)
            origin, at = self.v(at)
            self.members.append((member, origin))
        need(at == len(data), "the tail does not end with the file")

    def take(self, at, width):
        need(0 <= at and at + width <= len(self.data), "a read outside the file")
        return self.data[at:at + width]

    def word(self, at):
        return int.from_bytes(self.take(at, 4), "little")

    def v(self, at):
        n = 0
        for i in range(5):
            b = self.take(at + i, 1)[0]
            n |= (b & 127) << (7 * i)
            if b < 128:
                need(i == 0 or b != 0, "a number in more bytes than it needs")
                return n, at + i + 1
        raise NotAPart("a number of more than five bytes")

    def numbers(self, at):
        count, at = self.v(at)
        found = []
        for _ in range(count):
            n, at = self.v(at)
            found.append(n)
        return found, at

    def hash(self, at):
        """The hash after the flags at `at`, or an empty text when the flags say that there is none."""
        flags, digits = self.word(at), self.take(at + 4, 16)
        need(flags == 1 or (flags == 0 and digits == bytes(16)), "the flags of a hash")
        return digits.hex() if flags else ""

    def stored(self, at, end, what):
        has = self.take(at, 1)[0]
        need(has <= 7, f"{what} has an unknown mark")
        rows, at = self.numbers(at + 1)
        specs, at = self.numbers(at)
        strings, at = self.numbers(at) if has & 1 else ([], at)
        lambdas, at = self.numbers(at) if has & 2 else ([], at)
        count, at = self.v(at) if has & 4 else (0, at)
        width, at = self.v(at)
        need(at + width == end, f"{what} does not end where the next one starts")
        need(bool(has & 1) == bool(strings) and bool(has & 2) == bool(lambdas) and bool(has & 4) == bool(count), f"the mark of {what} does not say what follows")
        return dict(rows=rows, strings=strings, specs=specs, lambdas=lambdas, vars=count, blob=self.data[at:end].hex())


def part_of(data, symbols, stamped=None):
    """The content of a part file as a dict from a path to a value. With `stamped`, a list, the places of the bytes that hang on the compiler's
    executable are added to it (`canonical`)."""
    part = Part(data)
    if stamped is not None:
        stamped.extend(part.stamped)
    t = tables_of(part.strings, part.rows, part.names, symbols)
    said = {"unit": part.unit, "hoisted": part.hoisted}
    for spec in part.specs:
        symbol = spec["symbol"]
        for kind in KINDS:
            said[f"{symbol} {kind}"] = named(t, spec[kind])
        for kind, offer in zip(("source", "inline", "optimize", "emit"), spec["offers"]):
            said[f"{symbol} offer {kind}"] = offer
        said[f"{symbol} slice"] = spec["slice"]
        for kind in ("before", "inlined", "final", "stamped", "copies", "called"):
            said[f"{symbol} {kind}"] = [t["name"](i) for i in spec[kind]]
    for other, asked, values in part.asks:
        said[f"asks {other}"] = [t["name"](i) for i in asked], values
    said["through"] = [t["name"](i) for i in part.through]
    for kind in ("layouts", "erasures", "tested"):
        said[kind] = [t["row"](i) for i in getattr(part, kind)]
    said["layoutsHash"] = part.layoutsHash
    said["members"] = [(t["row"](member), part.strings[origin]) for member, origin in part.members]
    return part.label, said, part.spent


INDEX_MAGIC, INDEX_FORMAT = 0x39494345, 10
HEAD_SECTIONS, GRAPH_SECTIONS, ROW_SECTIONS = 29, 44, 10
FILES_AT = 8 + 4 * HEAD_SECTIONS + 28


def wide_of(a, b):
    """The 13 bytes of a name (Parts.nameE) from its two lanes, as hex."""
    high = ((a >> 32) << 20) + (b >> 32)
    return (struct.pack("<III", a & 0xFFFFFFFF, b & 0xFFFFFFFF, high & 0xFFFFFFFF) + bytes([high >> 32])).hex()


class Columns:
    """The sections of a directory of ends: `at` is where the directory starts, and the ends count from `base`."""

    def __init__(self, data, at, count, base, limit, what):
        self.data, self.what = data, what
        ends = struct.unpack_from(f"<{count}I", data, at)
        starts = (at - base + 4 * count,) + ends[:-1]
        assert all(s <= e for s, e in zip(starts, ends)) and base + ends[-1] <= limit, what
        self.spans = [(base + s, base + e) for s, e in zip(starts, ends)]
        self.end = base + ends[-1]

    def raw(self, i):
        start, end = self.spans[i]
        return self.data[start:end]

    def width(self, i):
        return self.spans[i][1] - self.spans[i][0]

    def many(self, i, code, count=None):
        size = struct.calcsize("<" + code)
        raw = self.raw(i)
        assert len(raw) % size == 0 and (count is None or len(raw) == size * count), (self.what, i)
        return list(struct.unpack(f"<{len(raw) // size}{code}", raw))

    def lanes(self, i, count=None):
        found = self.many(i, "d", count)
        assert all(x >= 0 and x == int(x) and x < 2 ** 52 for x in found), (self.what, i)
        return [int(x) for x in found]

    def names(self, i, count=None):
        return [wide_of(a, b) for a, b in zip(self.lanes(i, count), self.lanes(i + 1, count))]

    def cut(self, i, each, count):
        """The items that the ends of section `i` cut section `i + 1` into, which has items of `each` bytes."""
        ends = self.many(i, "I", count)
        raw = self.raw(i + 1)
        assert len(raw) % each == 0 and (ends[-1] if ends else 0) * each == len(raw) and all(a <= b for a, b in zip([0] + ends, ends)), (self.what, i)
        return [raw[a * each:b * each] for a, b in zip([0] + ends[:-1], ends)]

    def hashes(self, i, count):
        raw = self.raw(i)
        assert len(raw) == 16 * count, (self.what, i)
        return [raw[16 * k:16 * k + 16].hex() for k in range(count)], [(self.spans[i][0] + 16 * k, self.spans[i][0] + 16 * k + 16) for k in range(count)]


def segment_of(data, at, end, label, count, said, symbols, spent):
    """Adds what a segment says to `said`, and returns the names of the labels of the parts that the part read."""
    g = Columns(data, at, GRAPH_SECTIONS, at, end, label)
    r = Columns(data, g.end, ROW_SECTIONS, g.end, end, label)
    assert r.end == end, label
    spent["graph parts"] = spent.get("graph parts", 0) + g.end - at
    spent["rows parts"] = spent.get("rows parts", 0) + end - g.end
    own, foreign, reads, texts, decided, made, made_strings, made_rows, lost, fits = g.many(0, "I", 10)
    assert own == count, label
    meta = Reader(g.raw(1))
    assert meta.text() == label, label
    sections = meta.many_text()
    assert meta.at == len(meta.data), label
    names = g.names(4, own + foreign)
    assert sorted(names[own:], key=lambda n: lanes_of(n)) == names[own:] and len(set(names[own:])) == foreign, label
    in_order = g.many(7, "I", own)
    assert sorted(range(own), key=lambda i: lanes_of(names[i])) == in_order and g.lanes(6, own) == [lanes_of(names[i])[0] for i in in_order], label
    asked = list(g.raw(8))
    assert len(asked) == foreign and all(a <= 3 for a in asked), label
    flags, arity, shows, home, name_at = g.many(9, "H", own), g.many(10, "I", own), g.many(11, "I", own), g.many(12, "I", own), g.many(13, "I", own)
    text = [t.decode("utf-8") for t in g.cut(14, 1, texts)]
    strings = [t.decode("utf-8") for t in g.cut(40, 1, made_strings)] + [t.decode("utf-8") for t in r.cut(0, 1, None)]
    rows = []
    for raw in g.cut(42, 1, made_rows) + r.cut(2, 1, None):
        one = Reader(raw)
        rows.append(one.row())
        assert one.at == len(raw), label
    t = tables_of(strings, rows, names, symbols)
    name = [t["name"](i) for i in range(own)]
    said[f"rows {label}"] = name, made_strings, made_rows

    def links(i):
        found = [struct.unpack(f"<{len(raw) // 4}I", raw) for raw in g.cut(i, 4, own)]
        assert all(k < own + foreign for one in found for k in one), (label, i)
        return found

    refs, needs, edges, calls, chained = links(16), links(18), links(20), links(24), links(26)
    holds = [list(struct.unpack(f"<{len(raw) // 8}d", raw)) for raw in g.cut(22, 8, own)]
    decided_names = g.names(28, decided)
    made_raw = g.cut(38, 1, made)

    def stored(raw):
        if not raw:
            return None
        one = Reader(raw)
        item = one.stored()
        assert one.at == len(raw) and all(k < own + foreign for k in item["specs"]), label
        return item

    three = [[stored(raw) for raw in r.cut(k, 1, own)] for k in (4, 6, 8)]
    for i in range(own):
        f = flags[i]
        assert f < 1024, label
        said[f"{name[i]} global"] = text[home[i]], text[name_at[i]], f & 15, arity[i], shows[i]
        said[f"{name[i]} decided"] = decided_names.pop(0) if f & 32 else None
        said[f"{name[i]} refs"] = [t["name"](k) for k in refs[i]]
        said[f"{name[i]} needs"] = [t["name"](k) for k in needs[i]]
        assert f & 16 or not edges[i], label
        said[f"{name[i]} edges"] = [t["name"](k) for k in edges[i]] if f & 16 else None
        said[f"{name[i]} holds"] = [int(x) for x in holds[i]]
        item = stored(made_raw.pop(0)) if f & 512 else None
        assert (item is not None) == bool(f & 512), label
        said[f"{name[i]} madeAs"] = named(t, item)
        for kind, bit, items, column in (("adds", 64, three[0], None), ("graph", 128, three[1], calls), ("chain", 256, three[2], chained)):
            item = items[i]
            assert (item is not None) == bool(f & bit), (label, kind)
            assert column is None or list(column[i]) == (item["specs"] if item else []), (label, kind)
            said[f"{name[i]} {kind}"] = named(t, item)
    assert not decided_names and not made_raw, label
    fit = list(zip(g.lanes(35, fits), g.names(36, fits)))
    said[f"asks {label}"] = dict(types=g.names(30), layouts=g.names(32), members=g.lanes(34), fits=fit, lost=lost,
                                 early=[t["name"](own + i) for i in range(foreign) if asked[i] & 1], late=[t["name"](own + i) for i in range(foreign) if asked[i] & 2])
    return sections, g.names(2, reads), data[at:g.end]


def lanes_of(wide):
    """The two lanes of a name, from its 13 bytes as hex (Parts.nameD)."""
    raw = bytes.fromhex(wide)
    a, b, low = struct.unpack("<III", raw[:12])
    high = (raw[12] << 32) + low
    return ((high >> 20) << 32) + a, ((high & 0xFFFFF) << 32) + b


def index_of(data, symbols, stamped=None, graph_parts=None):
    """The content of the index as a dict from a path to a value, the parts that it names with their files, and the bytes that each kind of thing
    takes. With `stamped`, a list, the places of the bytes that hang on the compiler's executable are added to it (`canonical`). With `graph_parts`,
    a dict, the graph part of each segment is added to it by its label, with the hash that the head has of it."""
    magic, version = struct.unpack_from("<II", data, 0)
    assert magic == INDEX_MAGIC and version == INDEX_FORMAT
    h = Columns(data, 8, HEAD_SECTIONS, 0, len(data), "the head")
    units, functions, types, layouts, members, origins, erased = h.many(0, "I", 7)
    assert h.spans[1] == (FILES_AT, FILES_AT + 34)
    files = h.raw(1)
    assert files[0] <= 1 and files[17] <= 1
    said = {"state": files[1:17].hex() if files[0] else "", "definitions": files[18:34].hex() if files[17] else ""}
    assert (files[0] or files[1:17] == bytes(16)) and (files[17] or files[18:34] == bytes(16))
    labels = h.names(2, units)
    seg_end, counts, unit_flags = h.many(4, "I", units), h.many(5, "I", units), list(h.raw(6))
    assert len(unit_flags) == units and all(f <= 1 for f in unit_flags) and sum(counts) == functions
    (file_hashes, file_spans), (unit_keys, unit_spans), (seg_hashes, _) = h.hashes(7, units), h.hashes(8, units), h.hashes(9, units)
    if stamped is not None:
        stamped.extend(file_spans + unit_spans)
    r = Reader(h.raw(10))
    section_hashes = dict(r.field("sections", lambda: r.many(r.pair)))
    said["buckets"] = r.field("buckets", lambda: r.many(lambda: (r.text(), r.u())))
    said["blocked"] = r.field("blocked", lambda: r.many(lambda: (r.u() << 26) + r.u()))
    said["homeTypes"] = r.field("homeTypes", lambda: r.many(lambda: (r.text(), r.wide())))
    said["roots"] = [symbols.get(name, name) for name in r.field("roots", lambda: r.many(r.wide))]
    assert r.at == len(r.data)
    said["types"] = list(zip(h.names(11, types), h.names(13, types)))
    said["layouts"] = list(zip(h.names(15, layouts), h.names(17, layouts)))
    origin = [raw.decode("utf-8") for raw in h.cut(21, 1, origins)]
    said["members"] = [(member, origin[at]) for member, at in zip(h.lanes(19, members), h.many(20, "I", members))]
    has = list(h.raw(27))
    assert len(has) == erased and all(x <= 1 for x in has)
    said["erasedTypes"] = [(key, other if there else None) for key, other, there in zip(h.names(23, erased), h.names(25, erased), has)]
    f = Reader(h.raw(28))
    forms = tables_of(f.many(f.text), f.many(f.row), [], symbols)
    said["erased"] = [forms["row"](i) for i in f.numbers()]
    for kind in ("nullable", "tagged"):
        said[kind] = [(forms["row"](i), form) for i, form in f.many(lambda: (f.u(), f.text()))]
    assert f.at == len(f.data)
    spent = dict(r.spent)
    spent["head"] = h.end
    segments_at = h.end
    assert all(a <= b for a, b in zip([0] + seg_end, seg_end)) and segments_at + (seg_end[-1] if seg_end else 0) == len(data)
    place = {wide: i for i, wide in enumerate(labels)}
    parts, start = [], 0
    for i in range(units):
        at, end = segments_at + start, segments_at + seg_end[i]
        start = seg_end[i]
        meta_at = at + struct.unpack_from("<I", data, at)[0]
        label = Reader(data[meta_at:end]).text()
        assert labels[i] == label_name(label), label
        sections, reads, graph_part = segment_of(data, at, end, label, counts[i], said, symbols, spent)
        assert unit_flags[i] or unit_keys[i] == bytes(16).hex(), label
        said[f"part {label}"] = file_hashes[i], unit_keys[i] if unit_flags[i] else "", [(s, section_hashes.get(s)) for s in sections], counts[i], [place.get(n, n) for n in reads]
        parts.append((label, file_hashes[i]))
        if graph_parts is not None:
            graph_parts[label] = seg_hashes[i], graph_part
    return said, parts, spent


def label_name(text):
    """The name of a text, as 13 bytes in hex: its hash in two lanes (Parts.nameOf, Compiler.Core.StableHash.stringW and finishW)."""
    a, b, c, d = 1, 7, 3, 11
    for w in [ord(ch) for ch in text] + [2097153]:
        a, b, c, d = (a * 16777619 + w) % 67108859, (b * 40503 + w) % 67108837, (c * 12582917 + w) % 67108819, (d * 98317 + w) % 67108777
    return wide_of(a * 67108864 + b, c * 67108864 + d)


def hash128(data):
    """The hash that the store has in the header of an entry for its payload, and by which the file of a part is named: 32 hex digits
    (Eco.Hash.bytes128, eco-kernel/src/eco-kernel/Hash.cpp: MurmurHash3 x86_128 with the seed 0, its four lanes as eight digits each)."""
    mask = 0xFFFFFFFF
    c1, c2, c3, c4 = 0x239B961B, 0xAB0E9789, 0x38B34AE5, 0xA1E38B93

    def rotl(x, r):
        return ((x << r) | (x >> (32 - r))) & mask

    def fmix(h):
        h ^= h >> 16
        h = (h * 0x85EBCA6B) & mask
        h ^= h >> 13
        h = (h * 0xC2B2AE35) & mask
        return h ^ (h >> 16)

    def lane1(k):
        return (rotl((k * c1) & mask, 15) * c2) & mask

    def lane2(k):
        return (rotl((k * c2) & mask, 16) * c3) & mask

    def lane3(k):
        return (rotl((k * c3) & mask, 17) * c4) & mask

    def lane4(k):
        return (rotl((k * c4) & mask, 18) * c1) & mask

    h1 = h2 = h3 = h4 = 0
    whole = len(data) - len(data) % 16
    for k1, k2, k3, k4 in struct.iter_unpack("<4I", data[:whole]):
        h1 = ((rotl(h1 ^ lane1(k1), 19) + h2) * 5 + 0x561CCD1B) & mask
        h2 = ((rotl(h2 ^ lane2(k2), 17) + h3) * 5 + 0x0BCAA747) & mask
        h3 = ((rotl(h3 ^ lane3(k3), 15) + h4) * 5 + 0x96CD1C35) & mask
        h4 = ((rotl(h4 ^ lane4(k4), 13) + h1) * 5 + 0x32AC3B17) & mask
    # The last 1 to 15 bytes: a lane is mixed in only if it has a byte.
    rest = len(data) - whole
    k1, k2, k3, k4 = struct.unpack("<4I", bytes(data[whole:]) + bytes(16 - rest))
    if rest > 12:
        h4 ^= lane4(k4)
    if rest > 8:
        h3 ^= lane3(k3)
    if rest > 4:
        h2 ^= lane2(k2)
    if rest > 0:
        h1 ^= lane1(k1)
    length = len(data) & mask
    h1, h2, h3, h4 = h1 ^ length, h2 ^ length, h3 ^ length, h4 ^ length
    h1 = (h1 + h2 + h3 + h4) & mask
    h2, h3, h4 = (h2 + h1) & mask, (h3 + h1) & mask, (h4 + h1) & mask
    h1, h2, h3, h4 = fmix(h1), fmix(h2), fmix(h3), fmix(h4)
    h1 = (h1 + h2 + h3 + h4) & mask
    h2, h3, h4 = (h2 + h1) & mask, (h3 + h1) & mask, (h4 + h1) & mask
    return f"{h1:08x}{h2:08x}{h3:08x}{h4:08x}"


def sealed(header, key, payload):
    """The bytes of an entry of the store with this payload, under the key `key` (32 hex digits), with the hash of the payload that the store
    checks when it reads the entry. `header` is that of an entry of the same kind in the same store: its version, kind and stamp are kept.
    (Compiler/GenerateMlir/Store.elm: "ECUK", version, kind, length of the payload, stamp, key, hash, payload.)"""
    assert len(header) == HEADER and header[:4] == b"ECUK" and len(key) == 32
    return header[:12] + struct.pack("<I", len(payload)) + header[16:48] + key.encode() + hash128(payload).encode() + payload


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
    if not all(file in found[PART] for _, file in parts):
        return None
    at = FILES_AT + 18
    index = index[:at] + bytes(16) + index[at + 16:]
    return {"": index, **{label: found[PART][file] for label, file in parts}}


def chosen_in(folder):
    """What the one index in the caches under `folder` says was chosen for the custom types, before the wrappers are erased and after that, or None
    unless there is one index that can be read."""
    found = entries(os.path.join(folder, "eco-stuff"))[INDEX]
    if len(found) != 1:
        return None
    try:
        said, _, _ = index_of(next(iter(found.values())), {})
    except (AssertionError, struct.error, IndexError):
        return None
    return said["types"], said["layouts"]


def canonical(facts):
    """A result of `load` with every field that hangs on the compiler's executable set to zero, or None for None.

    The key of a unit and the hash of a slice have the stamp of the store in them (`Compiler.GenerateMlir.Slices.stamp`), and the stamp has the hash
    of the executable. So two builds of one program by two compilers that make the same code leave facts that differ in three kinds of field: in a
    part, the key of its unit (16 bytes of its head) and the slice of each specialization (16 bytes of its record in the directory); in the index,
    for each part, the hash of its file and the key of its unit.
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
    """name -> symbol, of the specializations of all parts. Read from the parts themselves, by position: the names of a part's own functions come
    first, and their symbols are its last strings."""
    symbols = {}
    for label, data in facts.items():
        if label:
            specs, names, strings, rows = (int.from_bytes(data[4 * i:4 * i + 4], "little") for i in range(1, 5))
            assert int.from_bytes(data[:4], "little") == PART_VERSION and specs <= names and specs < strings, label
            table = HEAD + NAME * names + RECORD * specs
            assert table + 4 * (strings + 1) <= len(data), label
            ends = [int.from_bytes(data[table + 4 * i:table + 4 * i + 4], "little") for i in range(strings - specs, strings + 1)]
            assert all(a <= b <= len(data) for a, b in zip(ends, ends[1:])), label
            for i in range(specs):
                symbols[data[HEAD + NAME * i:HEAD + NAME * (i + 1)].hex()] = data[ends[i]:ends[i + 1]].decode("utf-8")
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
