"""#48 version B: engine/lm_units.py's boundary rule (consult 2026-12-03, review sections 4 and 6) on hand-picked cases -
the golden cases the training text, the reference engine and later the C++ engine must all give."""
import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from engine import composer  # noqa: E402
from engine.lm import EN_MARK as E  # noqa: E402
from engine.lm_units import END_MARK as D, PAUSE_MARK as P, boundary_units, text_units  # noqa: E402

CASES = [  # (text, right_han, final, units)
    ("沒 他有新的選擇", False, False, list("沒") + [P] + list("他有新的選擇")),
    ("沒，他有", False, False, ["沒", P, "他", "有"]),
    ("沒。他有", False, False, ["沒", D, "他", "有"]),
    ("沒　他", False, False, ["沒", P, "他"]),             # (a full-width space)
    ("新 北", False, False, ["新", P, "北"]),               # (layout space: the narrow rule still takes it)
    ("用 AI 寫", False, False, ["用", E, "寫"]),
    ("in the US", False, False, [E, E, E]),
    ("沒 iPhone", False, False, ["沒", E]),
    ("A 他", False, False, [E, "他"]),
    ("1,000元", False, False, [E, E, "元"]),                # (no pause between digits; the runs as before)
    ("12:30開賽", False, False, [E, E, "開", "賽"]),
    ("好,壞", False, False, ["好", P, "壞"]),
    ("v3.2。好", False, False, [E, D, "好"]),
    ("U.S.好", False, False, [E, "好"]),
    ("打擊率.281", False, False, ["打", "擊", "率", E]),
    ("王金勇.蔡豐安", False, False, list("王金勇蔡豐安")),
    ("等等……", False, True, ["等", "等", D]),              # (… is ... after NFKC)
    ("etc...好", False, False, [E, D, "好"]),
    ("好喔！？", False, True, ["好", "喔", D]),
    ("「好。」我說", False, False, ["好", D, "我", "說"]),
    ("好，，好", False, False, ["好", P, "好"]),
    ("好，。好", False, False, ["好", D, "好"]),
    ("好。，好", False, False, ["好", D, "好"]),
    ("，開頭", False, False, ["開", "頭"]),
    ("好，", False, True, ["好", P]),                      # (written punctuation is kept at a paragraph's end too)
    ("好，", False, False, ["好", P]),
    ("好。", False, True, ["好", D]),
    ("沒 ", True, False, ["沒", P]),                      # (a context ending in a space, a run after it)
    ("沒 ", False, False, ["沒"]),
    ("Ｖ３．２好", False, False, [E, "好"]),               # (full-width letters and digits are one run)
    ("", False, False, []),
]


CODEX_CASES = [  # (consult 2026-12-03, proposals/48-boundary-gate1-review-codex-2026-12-03.md section 4)
    ("甲，乙；丙：丁、戊", False, False, ["甲", P, "乙", P, "丙", P, "丁", P, "戊"]),
    ("甲，；：、乙", False, False, ["甲", P, "乙"]),
    ("甲，？！；乙", False, False, ["甲", D, "乙"]),
    ("甲．乙", False, False, ["甲", "乙"]),
    ("甲．．乙", False, False, ["甲", D, "乙"]),
    ("好．。壞", False, False, ["好", D, "壞"]),
    ("Ａ１，２Ｂ", False, False, [E, E]),
    ("Ａ１：２Ｂ", False, False, [E, E]),
    ("１；２", False, False, [E, P, E]),
    ("１、２", False, False, [E, P, E]),
    ("㍿好", False, False, ["株", "式", "会", "社", "好"]),
    ("㍻\t好", False, False, ["平", "成", P, "好"]),
    ("ﬃ…好", False, False, [E, D, "好"]),
    ("⑴，②好", False, False, [E, P, E, "好"]),
    ("⒈．好", False, False, [E, D, "好"]),
    ("好‥壞", False, False, ["好", D, "壞"]),
    ("好︙壞", False, False, ["好", D, "壞"]),
    ("好︐壞", False, False, ["好", P, "壞"]),
    ("好︓壞", False, False, ["好", P, "壞"]),
    ("好｡壞", False, False, ["好", D, "壞"]),
    ("Ａ̊好", False, False, [E, "好"]),
    ("Á好壞", False, False, [E, "好", "壞"]),
    ("好𤋮壞", False, False, ["好", "壞"]),
    ("A1,2B", False, False, [E, E]),
    ("1A,2B", False, False, [E, P, E]),
    ("A1:B2", False, False, [E, P, E]),
    ("1.2,3.4", False, False, [E, E]),
    ("1,,2", False, False, [E, P, E]),
    ("1, 2", False, False, [E, P, E]),
    ("A;B", False, False, [E, P, E]),
    ("A：好", False, False, [E, P, "好"]),
    ("好，B", False, False, ["好", P, E]),
    ("A?!B", False, False, [E, D, E]),
    ("v3.2...U.S.", False, False, [E, D, E]),
    ("U.S..", False, False, [E, D]),
    ("A-B_C.D", False, False, [E]),
    ("A--B", False, False, [E, E]),
    ("A._B", False, False, [E, E]),
    ("好「，」壞", False, False, ["好", P, "壞"]),
    ("好「，」；壞", False, False, ["好", P, "壞"]),
    ("好「；」！壞", False, False, ["好", D, "壞"]),
    ("好(。)；壞", False, False, ["好", D, "壞"]),
    ("1，」2", False, False, [E, P, E]),
    ("好．「．壞", False, False, ["好", "壞"]),
    ("好 「壞」", False, False, ["好", "壞"]),
    ("「好」 壞", False, False, ["好", "壞"]),
    ("好 「", True, False, ["好"]),
    ("A(B)C", False, False, [E, E, E]),
    ("（，。；）好", False, False, ["好"]),
    ("（，。；）", True, True, []),
    ("好，」", False, True, ["好", P]),
    ("好　\t 壞", False, False, ["好", P, "壞"]),
    ("好 壞", False, False, ["好", P, "壞"]),
    ("好 壞", False, False, ["好", P, "壞"]),
    ("好 壞", False, False, ["好", P, "壞"]),
    ("好​壞", False, False, ["好", "壞"]),
    ("好. .壞", False, False, ["好", "壞"]),
    ("好⋯⋯壞", False, False, ["好", "壞"]),
    ("好 ", False, False, ["好"]),
    ("好 ", True, False, ["好", P]),
    ("好 ", False, True, ["好"]),
    ("好 ", True, True, ["好"]),
    ("好，", True, False, ["好", P]),
    ("好，", True, True, ["好", P]),
    ("好。", False, False, ["好", D]),
    ("好。", True, False, ["好", D]),
    ("好。", True, True, ["好", D]),
    ("A ", True, False, [E]),
    ("好，。", True, True, ["好", D]),
    ("，。 ", True, True, []),
    ("", True, True, []),
]


NEON_CASES = [  # (consult 2026-12-03, proposals/48-boundary-gate1-review-neon-2026-12-03.md section 2, review section 8)
    ("１，０００元", False, False, [E, E, "元"]),
    ("價格5，6萬", False, False, ["價", "格", E, E, "萬"]),   # (，between digits: no pause either, the v1 contract (A))
    ("好！？。", False, True, ["好", D]),
    ("好。 壞", False, False, ["好", D, "壞"]),
    ("好 ！壞", False, False, ["好", D, "壞"]),
    ("１２：３０開賽", False, False, [E, E, "開", "賽"]),
    ("好‼壞", False, False, ["好", D, "壞"]),            # (‼ is !! after NFKC)
    ("好⁉壞", False, False, ["好", D, "壞"]),            # (⁉ is !?)
    ("好､壞", False, False, ["好", P, "壞"]),            # (half-width ideographic comma)
    ("⼀ ⼆", False, False, ["一", P, "二"]),        # (Kangxi radicals are Chinese characters after NFKC)
    ("好￣壞", False, False, ["好", "壞"]),              # (NFKC: a space and a combining mark, not Chinese-space-Chinese)
    ("好゛壞", False, False, ["好", "壞"]),
    ("好\U0001f102壞", False, False, ["好", E, P, "壞"]),     # (1, after NFKC)
    ("\U0001f1022", False, False, [E, E]),
    ("好⩴壞", False, False, ["好", P, "壞"]),            # (::=)
    ("好;壞", False, False, ["好", P, "壞"]),            # (Greek question mark is ; after NFKC)
    ("1,000,000", False, False, [E, E, E]),
    ("1:2:3", False, False, [E, E, E]),
    ("1:", False, False, [E, P]),
    (":1", False, False, [E]),
    ("1. 今天", False, False, [E, "今", "天"]),
    ("好壞", False, False, ["好", "壞"]),              # (the private-use marks in the text itself are dropped)
    ("「沒」 ", True, False, ["沒"]),
    ("沒， ", False, False, ["沒", P]),
    ("沒。 ", True, False, ["沒", D]),
    ("沒， ", True, True, ["沒", P]),
    ("好\r 壞", False, False, ["好", "壞"]),                 # (a lone CR breaks the adjacency: callers split lines first)
]


class BoundaryUnitsTest(unittest.TestCase):
    def test_neon_cases(self):
        for text, right, final, want in NEON_CASES:
            with self.subTest(text=text, right_han=right, final=final):
                self.assertEqual(boundary_units(text, right, final), want)

    def test_spans_give_the_first_character_that_set_the_boundary(self):
        for text, want in (("好，，壞", [(P, 1)]), ("好。。壞", [(D, 1)]), ("好，。壞", [(D, 2)]), ("好，。，壞", [(D, 2)])):
            with self.subTest(text=text):
                spans = []
                boundary_units(text, spans=spans)
                self.assertEqual(spans, want)

    def test_codex_cases(self):
        for text, right, final, want in CODEX_CASES:
            with self.subTest(text=text, right_han=right, final=final):
                self.assertEqual(boundary_units(text, right, final), want)

    def test_golden_cases(self):
        for text, right, final, want in CASES:
            with self.subTest(text=text, right_han=right, final=final):
                self.assertEqual(boundary_units(text, right, final), want)

    def test_the_text_units_are_the_version_1_rule(self):
        # (marks added, nothing else: without them the units are composer.context_units')
        for text, right, final, _ in CASES + CODEX_CASES + NEON_CASES:
            with self.subTest(text=text):
                self.assertEqual(text_units(boundary_units(text, right, final)), list(composer.context_units(text)))


if __name__ == "__main__":
    unittest.main()
