"""The words with which a build that has `names.facts` at `skip` says why it made everything (CGEN_133).

The list is the table of design_docs/theory/compiler/stored-facts.md under "When the build makes everything": the words in the first column of its
rows. A test takes the word of every build that it runs (`FACTS skipped=0 reason=WORD` under --stats) and fails on one that the table does not
have (`unlisted`). So a new way for a build to make everything needs a row in the table, and a word that is renamed in the compiler alone is found by
the first test build that says it. A word that no test build reaches is not checked by this.

usage: facts_reasons.py     prints the list
"""

import os
import re

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
DOC = os.path.join(ROOT, "design_docs", "theory", "compiler", "stored-facts.md")
_listed = None


def listed():
    """The reasons of the table, without those that it gives for another line than `skipped=0`."""
    global _listed
    if _listed is None:
        with open(DOC, encoding="utf-8") as f:
            text = f.read()
        table = re.search(r"\*\*When the build makes everything\.\*\*(?:[^\n]|\n)*?\n\| Reason \| When \|\n\|---\|---\|\n((?:\|[^\n]*\n)+)", text)
        if not table:
            raise SystemExit(f"facts_reasons: no table of reasons in {DOC}")
        words = set()
        for row in table[1].splitlines():
            first = row.split("|")[1]
            if "on the line" not in first:
                words.update(re.findall(r"`([a-z-]+)`", first))
        if len(words) < 20:
            raise SystemExit(f"facts_reasons: the table of reasons in {DOC} has only {sorted(words)}")
        _listed = frozenset(words)
    return _listed


def unlisted(log):
    """The words of the lines `FACTS skipped=0 reason=` of a build's output that the table does not have."""
    return sorted({word for word in re.findall(r"^FACTS skipped=0 reason=(\S*)", log, re.M) if word not in listed()})


if __name__ == "__main__":
    print(" ".join(sorted(listed())))
