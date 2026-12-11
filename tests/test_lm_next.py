"""tools/lm/next: the next student model of 長句選字加強 (#41) - its training text with English kept as one mark
(docs/architecture/decisions.md, #42)."""
import importlib.util
import os
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
NEXT = os.path.join(ROOT, "tools", "lm", "next")


def load(name):
    # (by its path: tools/lm on sys.path would shadow modules of other tests)
    spec = importlib.util.spec_from_file_location(f"lm_next_{name}", os.path.join(NEXT, f"{name}.py"))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


class TextUnitsTest(unittest.TestCase):
    def setUp(self):
        self.text = load("text")

    def test_english_and_digits_one_mark(self):
        self.assertEqual(self.text.to_units("我在用Qwen3-1.7B做蒸餾"), ["我", "在", "用", "<en>", "做", "蒸", "餾"])

    def test_full_width_folded(self):
        self.assertEqual(self.text.to_units("Ｇｉｔｈｕｂ，辨識"), ["<en>", "辨", "識"])

    def test_number_with_point(self):
        self.assertEqual(self.text.to_units("1.5倍"), ["<en>", "倍"])

    def test_space_makes_two(self):
        self.assertEqual(self.text.to_units("A - B"), ["<en>", "<en>"])

    def test_punctuation_dropped(self):
        self.assertEqual(self.text.to_units("。，"), [])
        self.assertEqual(self.text.to_units("你好，世界"), ["你", "好", "世", "界"])

    def test_mark_constant(self):
        self.assertEqual(self.text.EN, "<en>")


class PrepareNextTest(unittest.TestCase):
    def test_encode_matches_units(self):
        # (prepare_next.encode_text works on whole texts with numpy: the same units as text.to_units, per paragraph)
        import numpy as np
        prep, text = load("prepare_next"), load("text")
        vocab = ["<unk>", "<s>", "<en>"] + list("我在用做蒸餾你好世界倍")
        lut = np.zeros(0x110000, dtype=np.uint16)
        for i, ch in enumerate(vocab[3:], 3):
            lut[ord(ch)] = i
        lut[ord(prep.MARK)] = prep.EN_ID
        doc = "我在用Qwen3-1.7B做蒸餾\n你\n\n你好，世界 1.5倍\n。"
        ids = prep.encode_text(doc, lut)
        want = []
        for para in doc.split("\n"):
            u = text.to_units(para)
            if len(u) >= 2:
                want += ["<s>"] + u
        self.assertEqual([vocab[i] for i in ids], want)
        self.assertEqual(want.count("<s>"), 2)  # (你 alone: under 2 units)


class PrepareTalkTest(unittest.TestCase):
    """prepare_next.py --text (#48): plain text lines, evaluation sentences left out, one line of N to dev."""

    def setUp(self):
        self.prep = load("prepare_next")

    def test_eval_sentences_from_tsv_and_lines(self):
        import tempfile
        d = tempfile.mkdtemp()
        tsv, txt = os.path.join(d, "talk.tsv"), os.path.join(d, "more.txt")
        with open(tsv, "w", encoding="utf-8") as f:
            f.write("src\t好 那你在做什麼\tkeys\nsrc\t短句\tkeys\n")
        with open(txt, "w", encoding="utf-8") as f:
            f.write("先證實，再修\n")
        self.assertEqual(self.prep.eval_sentences([tsv, txt]), {"好那你在做什麼", "先證實再修"})  # (短句: under 4)

    def test_held_out_whole_sentence_or_run(self):
        s = {"好那你在做什麼", "先證實再修"}
        held = self.prep.held_out
        self.assertTrue(held("好 那你在做什麼?", s))          # (its Chinese whole)
        self.assertTrue(held("哈哈。先證實，再修！然後呢", s))  # (a sentence of it)
        self.assertFalse(held("他說好那你在做什麼啊", s))  # (inside a longer run: not seen - held_out's limit)
        self.assertTrue(held("abc 先證實再修 def", s))        # (a run of Chinese of it)
        self.assertFalse(held("今天天氣很好", s))
        self.assertFalse(held("好那你在做什麼", set()))

    def _lut(self):
        import numpy as np
        lut = np.zeros(0x110000, dtype=np.uint16)
        lut[0x4E00:0x9FFF] = np.arange(3, 3 + 0x9FFF - 0x4E00, dtype=np.uint16)
        lut[ord(self.prep.MARK)] = self.prep.EN_ID
        return lut

    def test_split_ids_about_one_of_n_and_same_text_same_side(self):
        # (#48: the line-count split put 2.92% of dev in train too; a text and its copies - also another web address
        # or other English that encode the same - are now always on one side)
        lut = self._lut()
        lines = [f"第{chr(0x4E00 + i)}行文字" for i in range(300)]
        ids = self.prep.encode_text("\n".join(lines * 2), lut)
        train, dev, _ = self.prep.split_ids(ids, 3)
        tr = {q.tobytes() for q in self.prep.paragraphs_of(train)}
        dv = {q.tobytes() for q in self.prep.paragraphs_of(dev)}
        self.assertFalse(tr & dv)
        self.assertTrue(60 < len(dv) < 140)  # (about one of 3 of the 300 texts)
        urls = self.prep.encode_text("網址 https://i.imgur.com/abcd.jpg\n網址 https://i.imgur.com/wxyz.jpg", lut)
        train, dev, _ = self.prep.split_ids(urls, 2)
        self.assertIn(len(self.prep.paragraphs_of(dev)), (0, 2))  # (both encode as 網址<en>: one side)

    def test_split_ids_dev_keys_left_out_and_none_by_hash(self):
        lut = self._lut()
        long = "留給開發集的這一整段比較長的句子"
        ids = self.prep.encode_text(long + "\n其他的句子", lut)
        key = self.prep.para_key(self.prep.encode_text(long, lut))
        train, dev, out = self.prep.split_ids(ids, 0, {key})  # (dev_every 0: no hash split)
        self.assertEqual((len(self.prep.paragraphs_of(train)), len(dev), out), (1, 0, 1))  # (left out, not into dev)

    def test_text_main_dev_text_train_text(self):
        import tempfile
        import numpy as np
        d = tempfile.mkdtemp()
        lut = self._lut()

        def write(name, lines):
            path = os.path.join(d, name)
            with open(path, "w", encoding="utf-8") as f:
                f.write("\n".join(lines) + "\n")
            return path
        long = "留下來的整篇文章裡比較長的一段話"
        dev_text = write("own_dev.txt", [long, "笑死了啦"])
        train_text = write("own.txt", ["訓練用的文章", long, "笑死了啦", "好那你在做什麼"])
        excl = write("eval.txt", ["好那你在做什麼"])
        self.prep._text_main([], [excl], 0, lut, d, [], [dev_text], [train_text])
        read = lambda name: {q[1:].tobytes() for q in self.prep.paragraphs_of(np.fromfile(os.path.join(d, name),
                                                                                         dtype=np.uint16))}
        enc = lambda t: self.prep.encode_text(t, lut)[1:].tobytes()
        self.assertEqual(read("dev.u16"), {enc(long), enc("笑死了啦")})
        # (the long dev paragraph and the evaluation sentence out of train; the short everyday one on both sides)
        self.assertEqual(read("train.u16"), {enc("訓練用的文章"), enc("笑死了啦")})


class PrepareBoundaryTest(unittest.TestCase):
    """prepare_next.py --boundary / --text-view (#48 version B, consult 2026-12-03): the reference rule a paragraph at
    a time, the marks at the vocabulary's end; kept, split and leak-checked on the text alone."""

    def setUp(self):
        import numpy as np
        self.np = np
        self.prep = load("prepare_next")
        self.lut = np.zeros(0x110000, dtype=np.uint16)
        self.lut[0x4E00:0x9FFF] = np.arange(3, 3 + 0x9FFF - 0x4E00, dtype=np.uint16)
        self.marks = (60000, 60001)

    def test_marks_where_the_rule_puts_them_and_text_view_without(self):
        import sys
        sys.path.insert(0, ROOT)
        from engine.lm_units import END_MARK, PAUSE_MARK, boundary_units
        doc = "沒 他有新的選擇\n好。\n你好，世界。再見"
        b = self.prep.encode_boundary(doc, self.lut, self.marks)
        a = self.prep.encode_boundary(doc, self.lut)
        P, D = self.marks
        names = {P: PAUSE_MARK, D: END_MARK, self.prep.BOS: "<s>", self.prep.EN_ID: "<en>"}
        got = [names.get(int(i), chr(int(i) - 3 + 0x4E00)) for i in b]
        want = []
        for line in doc.split("\n"):
            u = boundary_units(line, final=True)
            if len([x for x in u if x not in (PAUSE_MARK, END_MARK)]) >= 2:   # (好。: one text unit, left out)
                want += ["<s>"] + u
        self.assertEqual(got, want)
        self.assertEqual(want.count("<s>"), 2)
        self.assertEqual(list(a), [int(i) for i in b if int(i) not in self.marks])   # (--text-view: B without marks)

    def test_split_and_key_on_the_text_alone(self):
        lines = [f"第{chr(0x4E00 + i)}行，文字。" for i in range(200)]
        b = self.prep.encode_boundary("\n".join(lines), self.lut, self.marks)
        a = self.prep.encode_boundary("\n".join(lines), self.lut)
        _, dev_b, _ = self.prep.split_ids(b, 3, frozenset(), self.marks)
        _, dev_a, _ = self.prep.split_ids(a, 3)
        strip = lambda ids: [q[~self.np.isin(q, self.marks)].tobytes() for q in self.prep.paragraphs_of(ids)]
        self.assertEqual(strip(dev_b), strip(dev_a))   # (the same paragraphs go to dev in A and B)
        self.assertTrue(len(strip(dev_b)) > 0)

    def test_text_main_boundary_keeps_splits_and_leaks_as_text_view(self):
        """findings #448: --text with --boundary and with --text-view write the same paragraphs to the same side - the
        hash split and the leak check (LEAK_MIN_UNITS) on the text without the marks."""
        import tempfile
        np = self.np
        d = tempfile.mkdtemp()

        def write(name, lines):
            path = os.path.join(d, name)
            with open(path, "w", encoding="utf-8") as f:
                f.write("\n".join(lines) + "\n")
            return path
        nine = "一二三，四五六，七八九"            # (9 text units, 11 with its two pauses: under LEAK_MIN_UNITS)
        twelve = "甲乙丙丁，戊己庚辛，壬癸子丑"    # (12 text units: a leak)
        self.assertEqual(self.prep.LEAK_MIN_UNITS, 10)
        split = write("talk.txt", [f"第{chr(0x4E00 + 50 + i)}句話，還有{chr(0x4E00 + 300 + i)}字。" for i in range(60)])
        dev_text = write("own_dev.txt", [nine, twelve])
        train_text = write("own.txt", ["訓練用的，文章", nine, twelve, "最後一行，也留著"])
        out, raw = {}, {}
        for mode, marks in (("text-view", ()), ("boundary", self.marks)):
            o = os.path.join(d, mode)
            os.makedirs(o)
            self.prep._text_main([split], [], 3, self.lut, o, [], [dev_text], [train_text], mode, marks)
            raw[mode] = {side: np.fromfile(os.path.join(o, side + ".u16"), dtype=np.uint16) for side in ("train", "dev")}
            # (each paragraph without its <s> and without the marks)
            out[mode] = {side: [q[1:][~np.isin(q[1:], self.marks)].tobytes() for q in self.prep.paragraphs_of(ids)]
                         for side, ids in raw[mode].items()}
        self.assertEqual(out["boundary"], out["text-view"])   # (same paragraphs, same sides, same order)
        # findings #451: B wrote its marks (every paragraph here has a comma), A' none
        for side in ("train", "dev"):
            self.assertTrue(np.isin(raw["boundary"][side], self.marks).any(), side)
            self.assertFalse(np.isin(raw["text-view"][side], self.marks).any(), side)
        b_paras = self.prep.paragraphs_of(raw["boundary"]["train"])
        self.assertTrue(all(np.isin(q, self.marks).any() for q in b_paras))
        enc = lambda t: self.prep.encode_boundary(t, self.lut)[1:].tobytes()
        train = out["boundary"]["train"]
        self.assertIn(enc(nine), train)          # (kept: 9 text units, whatever its marks)
        self.assertNotIn(enc(twelve), train)     # (left out: a --dev-text paragraph of 10+ text units)
        talk = {enc(f"第{chr(0x4E00 + 50 + i)}句話，還有{chr(0x4E00 + 300 + i)}字。") for i in range(60)}
        self.assertTrue(talk & set(out["boundary"]["dev"]) and talk & set(train))   # (the split put some on each side)

    def test_every_kth_train_group(self):
        gs = [(i, i >= 8) for i in range(10)]   # (8 train groups, 2 dev)
        self.assertEqual(self.prep.every_kth_train_group(gs, 3), [(0, False), (3, False), (6, False), (8, True),
                                                                 (9, True)])


class PickBatchTest(unittest.TestCase):
    """pretrain.py --mix (#48): which text a step trains on."""

    def setUp(self):
        try:
            import torch  # noqa: F401
        except ImportError:
            self.skipTest("no torch")
        self.pre = load("pretrain")

    def test_shares(self):
        pick = self.pre.pick_batch
        self.assertEqual([pick(r, 0.3, [("talk", 0.2)]) for r in (0.0, 0.29, 0.3, 0.49, 0.5, 0.99)],
                         ["runs", "runs", "talk", "talk", "text", "text"])
        self.assertEqual([pick(r, 0.0, [("talk", 0.3)]) for r in (0.1, 0.5)], ["talk", "text"])
        self.assertEqual(pick(0.1, 0.5), "runs")  # (without --mix: runs or text, as before)
        self.assertEqual(pick(0.6, 0.5), "text")

    def test_several_sources(self):
        # (consult #48 round two: talk sources of their own - public, the user's content, the user's comments)
        pick = self.pre.pick_batch
        mixes = [("pub", 0.04), ("own", 0.035), ("cmt", 0.025)]
        self.assertEqual([pick(r, 0.3, mixes) for r in (0.31, 0.339, 0.341, 0.374, 0.376, 0.399, 0.401)],
                         ["pub", "pub", "own", "own", "cmt", "cmt", "text"])

    def test_best_chosen_by_text_and_runs(self):
        self.assertEqual(self.pre.PROTECTED, ("text", "runs"))  # (a talk loss is printed, never in the choice)


class ModelsTest(unittest.TestCase):
    def setUp(self):
        try:
            import torch  # noqa: F401
        except ImportError:
            self.skipTest("no torch")
        self.m = load("models")

    def test_causal(self):
        # (changing the character at 5 changes nothing before it, in both prototypes)
        import torch
        torch.manual_seed(0)
        for model in (self.m.TinyTransformer(50, d=32, layers=2, heads=4, ffn=64),
                      self.m.GruAttn(50, emb=16, hidden=32, layers=2, heads=4)):
            model.eval()
            a = torch.randint(3, 50, (1, 12))
            b = a.clone()
            b[0, 5] = (a[0, 5] + 1 - 3) % 47 + 3
            with torch.no_grad():
                la, lb = model(a), model(b)
            self.assertTrue(torch.allclose(la[0, :5], lb[0, :5], atol=1e-5), type(model).__name__)
            self.assertFalse(torch.allclose(la[0, 5:], lb[0, 5:]), type(model).__name__)

    def test_light_budget(self):
        # light: int8 weights <= 12M, cost per character <= 1.10x the shipped XL GRU's (plan, Global Constraints)
        spec = importlib.util.spec_from_file_location("lm_train_budget", os.path.join(ROOT, "tools", "lm", "train.py"))
        train = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(train)
        xl = train.CharLM(12263, 384, 768, 2)  # (the vocabulary of today's model: 12263)
        limit = 1.10 * self.m.macs_per_step(xl, 72)
        for arch in ("tf", "ga"):
            model = self.m.build(arch, "light", 12264)
            self.assertLessEqual(self.m.count_int8_weights(model), 12_000_000, arch)
            self.assertLessEqual(self.m.macs_per_step(model, 72), limit, arch)


class IntNextTest(unittest.TestCase):
    """engine/lm_next.py: the integer inference of the next student (plan Task 13) against the float prototypes."""

    def setUp(self):
        try:
            import torch  # noqa: F401
        except ImportError:
            self.skipTest("no torch")
        from engine import lm_next
        self.ln = lm_next
        self.m = load("models")
        self.qn = load("quantize_next")

    def test_isqrt_exact(self):
        import math
        import random
        rng = random.Random(3)
        for v in [0, 1, 2, 3, 4, 15, 16, 17, 2 ** 40 - 1, 2 ** 40, 2 ** 62 + 12345] + \
                [rng.randrange(1, 2 ** 50) for _ in range(2000)]:
            self.assertEqual(self.ln.isqrt(v), math.isqrt(v), v)

    def test_clip_keeps_int32_sums(self):
        for n in (16, 384, 640, 1280, 3072):
            c = self.ln.clip_of(n)
            self.assertLess(127 * c * n, 2 ** 31)
            self.assertLessEqual(c, 32767)
        self.assertEqual(self.ln.clip_of(1280), (2 ** 31 - 1) // (127 * 1280))

    def test_boundary_marks_known_only_to_a_vocabulary_ending_with_them(self):
        # (#48 version B, plan 2026-12-04 task 1: the marks the engine writes map to the vocabulary's last two tokens;
        # a model without them - every one shipped - has no entry for a mark and says it knows none)
        import tempfile
        torch = __import__("torch")
        from engine.lm import EN_MARK
        from engine.lm_units import END_MARK, END_TOKEN, PAUSE_MARK, PAUSE_TOKEN
        torch.manual_seed(0)
        for marks in (False, True):
            model = self.m.TinyTransformer(60, d=16, layers=1, heads=2, ffn=32)
            vocab = ["<unk>", "<s>", "<en>"] + [chr(0x4E00 + i) for i in range(55 if marks else 57)]
            vocab += [PAUSE_TOKEN, END_TOKEN] if marks else []
            h, t = self.qn.quantize(model, weight=0.6, context_max=32, tier="plus")
            with tempfile.TemporaryDirectory() as d:
                path = os.path.join(d, "lm.bin")
                self.qn.export(h, t, vocab, {}, path)
                lm = self.ln.NextLM(path)
            self.assertEqual(lm.knows_boundaries, marks)
            self.assertEqual(lm.ids[EN_MARK], self.ln.EN_ID)
            if marks:
                self.assertEqual((lm.ids[PAUSE_MARK], lm.ids[END_MARK]), (58, 59))
            else:
                self.assertNotIn(PAUSE_MARK, lm.ids)
                self.assertNotIn(END_MARK, lm.ids)

    def test_load_refuses_what_cpp_refuses(self):
        # (a file loads in both engines or in neither: sizes no model has and threshold text other than a plain integer
        # are refused here as in cpp/engine/lm_next.cpp - code-reviewer 2026-11-16)
        import struct
        import tempfile
        torch = __import__("torch")
        torch.manual_seed(0)
        model = self.m.TinyTransformer(60, d=16, layers=1, heads=2, ffn=32)
        vocab = ["<unk>", "<s>", "<en>"] + [chr(0x4E00 + i) for i in range(57)]
        h, t = self.qn.quantize(model, weight=0.6, context_max=32, tier="plus")
        with tempfile.TemporaryDirectory() as d:
            ok = os.path.join(d, "ok.bin")
            self.qn.export(h, t, vocab, {"ㄅㄚ˙": 1234}, ok)
            self.ln.NextLM(ok)  # (the control: loads)
            for tier, version, recorded in (("plus", 3, "plus"), ("max", 3, "max"), ("ja", 2, None)):
                # (findings #496: the Japanese model has no Chinese tier and stays version 2 - its own path reads it)
                hj, tj = self.qn.quantize(model, weight=0.6, context_max=32, tier=tier)
                path = os.path.join(d, f"{tier}.bin")
                self.qn.export(hj, tj, vocab, {}, path)
                self.assertEqual(struct.unpack_from("<I", open(path, "rb").read(), 4)[0], version, tier)
                self.assertEqual(self.ln.NextLM(path).file_tier, recorded, tier)
            for q16, refused in ((" 5", True), ("1_000", True), ("５", True), ("1" * 19, True), ("", True),
                                 ("77", False)):  # (a good value through the same edit: the edit itself breaks nothing)
                path = os.path.join(d, "t.bin")
                self.qn.export(h, t, vocab, {"ㄅㄚ˙": 0}, path)
                data = open(path, "rb").read().replace("ㄅㄚ˙\t0".encode(), f"ㄅㄚ˙\t{q16}".encode())
                head = 4 + 4 * len(self.ln.HEADER) + 4  # (version 3: the tier after the header - findings #487)
                vlen, = struct.unpack_from("<I", data, head)
                tpos = head + 4 + vlen
                tlen, = struct.unpack_from("<I", data, tpos)
                data = data[:tpos] + struct.pack("<I", len(f"ㄅㄚ˙\t{q16}".encode())) + data[tpos + 4:]
                open(path, "wb").write(data)
                if refused:
                    with self.assertRaisesRegex(ValueError, "threshold", msg=repr(q16)):
                        self.ln.NextLM(path)
                else:
                    self.assertEqual(self.ln.NextLM(path).order_thresholds, {"ㄅㄚ˙": 77})
            raw = bytearray(open(ok, "rb").read())
            layers_at = 4 + 4 * self.ln.HEADER.index("layers")
            struct.pack_into("<I", raw, layers_at, 0)
            bad = os.path.join(d, "layers0.bin")
            open(bad, "wb").write(bytes(raw))
            with self.assertRaises(ValueError):
                self.ln.NextLM(bad)

    def test_large_input_shifted_not_clipped(self):
        # (a trained model's rare large activation - 37 against the down projection's clip of 12.9 - was cut, moving
        # every score after it: now the vector is shifted right to fit and the bits given back at requant)
        import numpy as np
        from engine.lm import requant
        rng = np.random.default_rng(0)
        n = 1280
        w = rng.integers(-127, 128, (8, n)).astype(np.int64)
        m = rng.integers(1 << 16, 1 << 18, 8).astype(np.int32)
        x = rng.integers(-3000, 3000, n).astype(np.int64)
        self.assertEqual(self.ln.shift_of(x, self.ln.clip_of(n)), 0)
        xs, k = self.ln.shifted(x, n)
        np.testing.assert_array_equal(self.ln.requant_shift(w @ xs, m, k), requant(w @ x, m))  # (k = 0: requant)
        x[7] = 38273  # (tf_light_s1's largest, Q10)
        xs, k = self.ln.shifted(x, n)
        self.assertEqual(k, 2)
        self.assertLessEqual(int(np.abs(xs).max()), self.ln.clip_of(n))
        exact = (w @ x) * m.astype(np.int64) / (1 << 24)
        got = self.ln.requant_shift(w @ xs, m, k)
        # (within what the 2 low bits dropped from each input can move: n * 127 * 3 / 4, times the multiplier)
        bound = n * 127 * 3 / 4 * m.astype(np.float64) / (1 << 24) + 1
        self.assertTrue((np.abs(got - exact) <= bound).all(), (got - exact, bound))
        self.assertEqual(self.ln.shift_of(np.array([-13211]), 13210), 1)  # (floor: -13211 >> 1 = -6606)

    def roundtrip(self, model):
        import tempfile
        import numpy as np
        import torch
        torch.manual_seed(0)
        vocab = ["<unk>", "<s>", "<en>"] + [chr(0x4E00 + i) for i in range(model.cfg["vocab"] - 3)]
        h, t = self.qn.quantize(model, weight=0.65, context_max=32, tier="plus")
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "lm.bin")
            self.qn.export(h, t, vocab, {"ㄅㄚ˙": 1234}, path)
            lm = self.ln.NextLM(path)
        self.assertEqual((lm.lm_weight, lm.context_max, lm.order_thresholds), (0.65, 32, {"ㄅㄚ˙": 1234}))
        for name, a in t.items():  # (every array read back as exported: the slopes, Q16, were once written as int8)
            np.testing.assert_array_equal(lm.t[name], a, err_msg=name)
        self.assertEqual([n for n in t if self.ln.is_int8(n)], [n for n in t if n.rstrip("0123456789").endswith("_q")
                                                                and t[n].dtype == np.int8])
        rng = np.random.default_rng(1)
        dev = np.concatenate([np.concatenate(([1], rng.integers(3, model.cfg["vocab"], 30))) for _ in range(20)])
        return self.qn.check(model, lm, dev.astype(np.uint16), 12, model.cfg["vocab"])

    def test_transformer_int_matches_float(self):
        r = self.roundtrip(self.m.TinyTransformer(60, d=32, layers=2, heads=4, ffn=64))
        self.assertLess(r["mean_diff"], 0.05, r)
        self.assertLess(r["clear_best_differs"], 0.02, r)  # (an untrained model's candidates are near ties)
        self.assertEqual(r["clipped"], 0, r)

    def test_gru_attention_int_matches_float(self):
        import torch
        torch.manual_seed(0)
        model = self.m.GruAttn(60, emb=16, hidden=32, layers=2, heads=4)
        with torch.no_grad():  # (its embedding starts at N(0, 1): logits that large make every small error large)
            model.emb.weight.mul_(0.1)
        r = self.roundtrip(model)
        self.assertLess(r["mean_diff"], 0.05, r)
        self.assertLess(r["clear_best_differs"], 0.02, r)  # (an untrained model's candidates are near ties)
        self.assertEqual(r["clipped"], 0, r)


if __name__ == "__main__":
    unittest.main()
