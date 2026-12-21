"""#48 version B (consult 2026-12-03, docs/superpowers/consult/reviews/48-boundary-marks-neon-codex-2026-12-03-review.md
sections 4 and 6): the units a model that knows sentence boundaries reads - each Chinese character, one EN_MARK for each
run of letters and digits (as composer.context_units), and two marks where the text pauses or ends.

    pause: ， , 、 ； ; ： :  (not ， , ： : between two digits: 1,000  12:30  - NFKC folds ， and ： into , and :, so
           3000，4000 gets none either: a version 1 contract, 4 such commas in the 1 million units audited), and
           horizontal space with a Chinese character
           right before and right after it (沒 他有; not 用 AI 寫, not in the US)
    end:   。 ？ ? ！ !, and two or more dots (… and ‥ are dots after NFKC); a single . never (U.S.  打擊率.281  王金勇.蔡豐安)
    dropped: quotes, brackets and other marks, keeping the boundaries around them (「好。」我說: 好 end 我說)

Marks next to each other are one, an end over a pause; none before the first character or English run; a mark the text
ends with is kept (the punctuation is written: 好， ends in a pause), only space at the end depends on what follows
(right_han; at a paragraph's end, final, nothing follows). Horizontal space: space, tab and what NFKC makes a space
(U+00A0, U+2000-200A, U+202F, U+205F, U+3000), and U+1680; not U+200B, not line breaks (a caller splits paragraphs at
them). The characters right next to a space decide, quotes and brackets included (好 「壞」: no pause). Dots: two or more
in a row after each character's NFKC (… ‥ ︙ ．． are; ⋯ is not, in this version). Each character is NFKC on its own, as
composer.context_units and the C++ engine's table (cpp/engine/nfkc_units.h) - the training text too, never the whole
string at once (Ａ + a combining ring would join). Version 1 of this rule: the model's vocabulary has PAUSE_TOKEN and
END_TOKEN at its end; a change of rule is a new version. (consult 2026-12-03: Codex's review of gate 1 for the end rule,
U+1680 and the cases.)
"""
import re
import unicodedata

from .lm import EN_MARK

PAUSE_MARK = ""
END_MARK = ""
PAUSE_TOKEN = "<pause_v1>"   # (their names in a model's vocabulary)
END_TOKEN = "<end_v1>"
MARKS = (PAUSE_MARK, END_MARK)

_TOKEN = re.compile(r"[㐀-鿿豈-﫿]|[A-Za-z0-9]+(?:[-._][A-Za-z0-9]+)*|\.{2,}|[ \t ]+|.", re.S)
_PAUSES = frozenset(",、;:")
_ENDS = frozenset("。?!")


def _is_han(tok):
    return len(tok) == 1 and ("㐀" <= tok <= "鿿" or "豈" <= tok <= "﫿")


def _is_run(tok):
    return tok[0].isascii() and tok[0].isalnum()


def normalize(text):
    """Each character as its NFKC (ASCII as it is), as composer.context_units."""
    return "".join(ch if ch < "\x80" else unicodedata.normalize("NFKC", ch) for ch in text)


def boundary_units(text, right_han=False, final=False, spans=None):
    """The units of text (a list of Chinese characters, EN_MARK, PAUSE_MARK, END_MARK). right_han: a Chinese character
    comes right after the text (a context before a run): space at its end, after a Chinese character, is a pause.
    final: the text ends a paragraph, nothing comes after it (right_han does not count). spans (a list, for audits): gets
    (mark, offset) for each mark given, the offset in normalize(text) of the character that set it."""
    if final:
        right_han = False
    found = list(_TOKEN.finditer(normalize(text)))
    toks = [m.group() for m in found]
    out = []
    pending = None
    pending_at = 0
    for i, tok in enumerate(toks):
        if _is_han(tok) or _is_run(tok):
            if pending and out:
                out.append(pending)
                if spans is not None:
                    spans.append((pending, pending_at))
            pending = None
            out.append(tok if _is_han(tok) else EN_MARK)
            continue
        mark = None
        if len(tok) >= 2 and tok[0] == ".":
            mark = END_MARK
        elif tok[0] in " \t ":
            left = toks[i - 1] if i else ""
            nxt = toks[i + 1] if i + 1 < len(toks) else None
            if _is_han(left) and (_is_han(nxt) if nxt is not None else right_han):
                mark = PAUSE_MARK
        elif tok in _PAUSES:
            between_digits = tok in ",:" and i and i + 1 < len(toks) and toks[i - 1][-1:].isascii() and \
                toks[i - 1][-1:].isdigit() and toks[i + 1][:1].isascii() and toks[i + 1][:1].isdigit()
            if not between_digits:
                mark = PAUSE_MARK
        elif tok in _ENDS:
            mark = END_MARK
        if mark and (pending is None or (mark == END_MARK and pending != END_MARK)):
            pending = mark   # (spans: the first character that set the boundary, or raised it to an end)
            pending_at = found[i].start()
    if pending and out:
        out.append(pending)
        if spans is not None:
            spans.append((pending, pending_at))
    return out


def text_units(units):
    """The units without the marks (what the version 1 rule, composer.context_units, reads)."""
    return [u for u in units if u not in MARKS]
