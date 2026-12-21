"""#48 gate 4 task 1 (docs/superpowers/plans/2026-12-04-48-gate4-small-distill.md): tools/lm/distill/distill.py's
contexts as the engine gives them (the boundary marks of a vocabulary that has them, the last --ctx-max units), the
vocabulary checks, and kl_protect (the KL on the sentence alone as before; with --kdw-ctx on the context, the sentence
and the tail, weighted 1 / 0.5 / 0.25). CPU only, small vocabularies in a temporary folder; skipped without torch."""
import os
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)
try:
    import torch
    sys.path.insert(0, os.path.join(ROOT, "tools", "lm", "distill"))
    import distill
except ImportError:  # pragma: no cover
    torch = None

from engine import lm as language_model
from engine.composer import context_units
from engine.lm_units import END_MARK, END_TOKEN, PAUSE_MARK, PAUSE_TOKEN, boundary_units

BASE = ["<unk>", "<s>", "<en>", "沒", "他", "有", "新", "的", "選", "擇", "你", "好", "天", "氣"]


@unittest.skipUnless(torch is not None, "torch missing")
class ContextTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.base = os.path.join(cls.tmp.name, "base.txt")
        cls.marks = os.path.join(cls.tmp.name, "marks.txt")
        open(cls.base, "w", encoding="utf-8").write("\n".join(BASE) + "\n")
        open(cls.marks, "w", encoding="utf-8").write("\n".join(BASE + [PAUSE_TOKEN, END_TOKEN]) + "\n")

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def data(self, boundary, vocab, ctx_max=0):
        return distill.Data(next_mode=True, vocab_data="g", boundary=boundary, ctx_max=ctx_max, vocab_path=vocab,
                            base_vocab_path=self.base)

    def engine_ids(self, d, text, n=0):
        """What the engine gives the model (composer._boundary_context / context_units), as ids of d's vocabulary."""
        n_text = len(BASE)
        special = {language_model.EN_MARK: 2, PAUSE_MARK: n_text, END_MARK: n_text + 1}
        units = boundary_units(text, right_han=True) if d.boundary else list(context_units(text))
        ids = [special[u] if u in special else d.ids.get(u, 0) for u in units]
        return ids[-n:] if n else ids

    def test_the_vocabulary_must_match_the_marks_flag(self):
        with self.assertRaises(SystemExit):
            self.data(True, self.base)  # (--boundary on a vocabulary without the marks)
        with self.assertRaises(SystemExit):
            self.data(False, self.marks)  # (a vocabulary with the marks, read without them)
        d = self.data(True, self.marks)
        self.assertEqual(d.n_text, len(BASE))

    def test_marks_as_the_engine_gives_them(self):
        d = self.data(True, self.marks)
        n = len(BASE)
        self.assertEqual(d.context_ids("沒 "), [d.ids["沒"], n])
        self.assertEqual(d.context_ids("沒。"), [d.ids["沒"], n + 1])
        self.assertEqual(d.context_ids("沒，"), [d.ids["沒"], n])
        self.assertEqual(d.context_ids("你好abc。"), [d.ids["你"], d.ids["好"], 2, n + 1])
        for text in ("沒 ", "沒。", "他有 abc 新的，選擇。", "天氣好. 你", "沒;沒:沒!"):
            self.assertEqual(d.context_ids(text), self.engine_ids(d, text), text)

    def test_the_last_line_alone(self):
        d = self.data(True, self.marks)
        self.assertEqual(d.context_ids("你好。\n沒 "), d.context_ids("沒 "))

    def test_the_last_units_a_mark_first_kept(self):
        d = self.data(True, self.marks, ctx_max=3)
        text = "他有新的。選擇 "
        self.assertEqual(d.context_ids(text), self.engine_ids(d, text, 3))
        self.assertEqual(d.context_ids("他有新的。選擇")[0], len(BASE) + 1)  # (。's end is the first of the last 3)

    def test_a_row_carries_the_context_as_the_composer_gives_it(self):
        # (findings #474: Data.row itself, against a real Composer's _boundary_context - the text sent, encoded whole, the
        # last 64 units - for B; a row read without the marks would have no 14 / 15 in it)
        import tempfile as tf
        from engine import DEFAULTS, create_composer
        d = self.data(True, self.marks, ctx_max=64)
        c = create_composer(os.path.join(tf.mkdtemp(), "user.json"))
        c.config.values = dict(DEFAULTS, lm_model="plus", long_sentence=True, lm_context=True, lm_context_len_plus=64)
        n = len(BASE)
        special = {language_model.EN_MARK: 2, PAUSE_MARK: n, END_MARK: n + 1}
        hyps = [["他有新的選擇", 0.0, None], ["他有心的選擇", -1.0, None]]
        for ctx in ("沒 ", "沒。", "你好abc，他有新的選擇。天氣好 ", "沒。" * 40):
            c.reset()
            c._sent_text = []
            c._sent_add(ctx)
            want = [special[u] if u in special else d.ids.get(u, 0) for u in c._boundary_context()]
            row = d.row({"text": "他有新的選擇", "base": "他有新的選擇", "hyps": hyps, "ctx": ctx})
            self.assertEqual(list(row["ctx"]), want, ctx)
        self.assertIn(n + 1, list(d.row({"text": "他有新的選擇", "base": "", "hyps": hyps, "ctx": "沒。"})["ctx"]))

    def test_without_the_marks_the_engine_units(self):
        d = self.data(False, self.base)
        for text in ("沒 ", "他有 abc 新的，選擇。"):
            self.assertEqual(d.context_ids(text), self.engine_ids(d, text))
        self.assertNotIn(len(BASE), d.context_ids("沒。"))


@unittest.skipUnless(torch is not None, "torch missing")
class KlProtectTest(unittest.TestCase):
    V = 12

    def model(self, seed):
        torch.manual_seed(seed)
        return torch.nn.Sequential(torch.nn.Embedding(self.V, 6), torch.nn.Linear(6, self.V))

    def rows(self):
        return [{"text": "abc", "ctx": [5, 6]}, {"text": "de", "ctx": []}, {"text": "fgh", "ctx": [7]}]

    IDS = {ch: i + 3 for i, ch in enumerate("abcdefgh")}

    def kl_at(self, model, ref, xt):
        p_ref = torch.log_softmax(ref(xt).float(), -1)
        p_new = torch.log_softmax(model(xt).float(), -1)
        return (p_ref.exp() * (p_ref - p_new)).sum(-1)

    def test_without_the_context_as_before(self):
        model, ref = self.model(1), self.model(2)
        got = distill.kl_protect(model, ref, self.rows(), self.IDS, "cpu", False, False)
        texts = [[self.IDS[ch] for ch in r["text"]] for r in self.rows()]
        T = max(len(t) for t in texts)
        xt = torch.full((3, T), distill.BOS, dtype=torch.long)
        mask = torch.zeros((3, T), dtype=torch.bool)
        for b, t in enumerate(texts):
            xt[b, 1:len(t)] = torch.tensor(t[:-1])
            mask[b, :len(t)] = True
        want = self.kl_at(model, ref, xt)[mask].mean()
        self.assertAlmostEqual(got.item(), want.item(), places=5)

    def test_with_the_context_three_parts_weighted(self):
        model, ref = self.model(1), self.model(2)
        got = distill.kl_protect(model, ref, self.rows(), self.IDS, "cpu", False, True)
        seqs = [list(r["ctx"]) + [self.IDS[ch] for ch in r["text"]] for r in self.rows()]
        T = max(len(s) for s in seqs) + 1
        xt = torch.full((3, T), distill.BOS, dtype=torch.long)
        for b, s in enumerate(seqs):
            xt[b, 1:1 + len(s)] = torch.tensor(s)
        kl = self.kl_at(model, ref, xt)
        ctx = [kl[b, i] for b, r in enumerate(self.rows()) for i in range(len(r["ctx"]))]
        text = [kl[b, i] for b, r in enumerate(self.rows()) for i in range(len(r["ctx"]), len(seqs[b]))]
        tail = [kl[b, len(seqs[b])] for b in range(3)]
        want = torch.stack(text).mean() + 0.5 * torch.stack(ctx).mean() + 0.25 * torch.stack(tail).mean()
        self.assertAlmostEqual(got.item(), want.item(), places=5)

    def test_the_tail_trains_the_last_character(self):
        # (the position after the last character reads it: its embedding gets a gradient only with the context on)
        for with_ctx, moved in ((False, False), (True, True)):
            model, ref = self.model(1), self.model(2)
            distill.kl_protect(model, ref, self.rows(), self.IDS, "cpu", False, with_ctx).backward()
            g = model[0].weight.grad[self.IDS["h"]].abs().sum().item()
            self.assertEqual(g > 0, moved, with_ctx)

    def test_no_context_in_the_batch_no_context_part(self):
        model, ref = self.model(1), self.model(2)
        rows = [{"text": "abc", "ctx": []}]
        got = distill.kl_protect(model, ref, rows, self.IDS, "cpu", False, True)
        xt = torch.tensor([[distill.BOS, self.IDS["a"], self.IDS["b"], self.IDS["c"]]])
        kl = self.kl_at(model, ref, xt)
        want = kl[0, :3].mean() + 0.25 * kl[0, 3]
        self.assertAlmostEqual(got.item(), want.item(), places=5)


if __name__ == "__main__":
    unittest.main()
