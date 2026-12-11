"""tools/build_bigram.py --add (#79) and tools/build_lexicon.py SUPPLEMENT_WORDS: a word added to the dictionary gets its
statistics while the rest of data/bigram.bin stays as it was."""
import collections
import math
import os
import shutil
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path[:0] = [ROOT, os.path.join(ROOT, "tools")]
import build_bigram  # noqa: E402
import build_lexicon  # noqa: E402
from engine.bigram import SHIFT, BigramModel, vocabulary, write_bigrams  # noqa: E402
from engine.lexicon import Lexicon  # noqa: E402

OLD = [("ㄅㄨˇ", "補", -3.6), ("ㄗˋ", "字", -3.3), ("ㄗˋ", "自", -2.7), ("ㄧ", "一", -2.0), ("ㄒㄧㄚˋ", "下", -3.0),
       ("ㄉㄚˇ", "打", -3.5), ("ㄉㄚˇ-ㄗˋ", "打字", -5.2)]


class Folder(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp()

    def tearDown(self):
        shutil.rmtree(self.dir, ignore_errors=True)

    def lexicon(self, name, rows):
        path = os.path.join(self.dir, name)
        build_lexicon.write_lexicon(path, rows)
        return path


class CarriedOverTest(Folder):
    def test_pairs_and_unigrams_move_to_the_new_ids_unchanged(self):
        old_lex = Lexicon(self.lexicon("old.txt", OLD))
        new_rows = [r for r in OLD if r[1] != "下"] + [("ㄅㄨˇ-ㄗˋ", "補字", -6.0)]
        new_lex = Lexicon(self.lexicon("new.txt", new_rows))
        old_vocab, new_vocab = vocabulary(old_lex), vocabulary(new_lex)
        ids = {w: i for i, w in enumerate(old_vocab)}
        old_path = os.path.join(self.dir, "old.bin")
        unigrams = [None] * len(old_vocab)
        for w, u in (("補", -4.167), ("字", -3.683), ("自", -3.241), ("一", -2.5), ("下", -3.1)):
            unigrams[ids[w]] = u
        write_bigrams(old_path, [(ids["打字"], ids["一"], -1.234), (ids["一"], ids["下"], -0.5), (ids["補"], ids["自"], -2.0)],
                      unigrams)
        old = BigramModel(old_lex, old_path)
        rows, uni = build_bigram.carried_over(old, old_vocab, new_vocab)
        new_path = os.path.join(self.dir, "new.bin")
        write_bigrams(new_path, rows, uni)
        new = BigramModel(new_lex, new_path)  # (it loads: one unigram per phrase of the new dictionary)
        self.assertEqual(len(new), 2)  # (一｜下 dropped with 下)
        for a, b in (("打字", "一"), ("補", "自")):
            self.assertEqual(new.logp(a, b), old.logp(a, b))
        for w in ("補", "字", "自", "一"):
            self.assertEqual(new.unigram(w), old.unigram(w))
        self.assertIsNone(new.unigram("補字"))  # (a phrase the old file never had: unseen)


class AddTest(Folder):
    def test_the_added_word_gets_its_unigram_and_pairs_from_the_corpus_counts(self):
        old_path_lex = self.lexicon("old.txt", OLD)
        old_lex = Lexicon(old_path_lex)
        new_lex = Lexicon(self.lexicon("new.txt", OLD + [("ㄅㄨˇ-ㄗˋ", "補字", -6.0)]))
        old_vocab, vocab = vocabulary(old_lex), vocabulary(new_lex)
        oid = {w: i for i, w in enumerate(old_vocab)}
        old_bin = os.path.join(self.dir, "old.bin")
        old_uni = [None] * len(old_vocab)
        old_uni[oid["一"]] = -2.5
        write_bigrams(old_bin, [(oid["一"], oid["下"], -0.5)], old_uni)
        nid = {w: i for i, w in enumerate(vocab)}
        key = lambda a, b: (nid[a] << SHIFT) | nid[b]  # noqa: E731
        uni = collections.Counter({nid["一"]: 600, nid["補字"]: 30, nid["下"]: 300, nid["打字"]: 70})
        # (2: under 3; 一｜下: an old pair counted again, as when count's only never reached the workers - findings #411)
        bi = collections.Counter({key("一", "補字"): 6, key("補字", "下"): 3, key("打字", "補字"): 2, key("一", "下"): 50})
        seen = {}
        real_lexicon, real_count = build_bigram.Lexicon, build_bigram.count
        try:
            build_bigram.Lexicon = lambda path=None: new_lex if path is None else real_lexicon(path)

            def fake_count(lexicon, v, paths, max_million, only=None):
                seen["only"] = only
                return uni, bi
            build_bigram.count = fake_count
            out = os.path.join(self.dir, "new.bin")
            build_bigram.add(old_path_lex, old_bin, out, "0", "corpus.parquet")
        finally:
            build_bigram.Lexicon, build_bigram.count = real_lexicon, real_count
        self.assertEqual(seen["only"], {nid["補字"]})  # (only the added word's pairs are counted)
        new = BigramModel(new_lex, out)
        self.assertAlmostEqual(new.unigram("補字"), math.log10(30 / 1000), places=3)
        self.assertAlmostEqual(new.logp("一", "補字"), math.log10(6 / 600), places=3)
        self.assertAlmostEqual(new.logp("補字", "下"), math.log10(3 / 30), places=3)
        self.assertIsNone(new.logp("打字", "補字"))  # (seen twice: under MIN_COUNT)
        self.assertEqual(new.logp("一", "下"), -0.5)  # (the old pair as it was, not the corpus's 50 / 600)
        self.assertEqual(len(new), 3)  # (一｜下 once: no duplicate key)
        self.assertEqual(new.unigram("一"), -2.5)  # (the old unigram as it was, not the corpus's -0.22)

    def test_count_with_only_counts_the_pairs_of_those_ids(self):
        lex = Lexicon(self.lexicon("new.txt", OLD + [("ㄅㄨˇ-ㄗˋ", "補字", -1.0)]))
        vocab = {w: i for i, w in enumerate(vocabulary(lex))}
        best = {p: s for lst in lex.entries.values() for p, s in lst}
        try:
            build_bigram._init(best, vocab, {vocab["補字"]})
            uni, bi = build_bigram.count_texts(["一補字一下"])
        finally:
            build_bigram._init(None, None, None)
        pairs = {(k >> SHIFT, k & ((1 << SHIFT) - 1)) for k in bi}
        self.assertEqual(pairs, {(vocab["一"], vocab["補字"]), (vocab["補字"], vocab["一"])})  # (not 一｜下)
        self.assertEqual(uni[vocab["下"]], 1)  # (every word's unigram still counted)


class SupplementWordsTest(unittest.TestCase):
    def test_added_once_and_a_row_already_there_keeps_its_score(self):
        rows = build_lexicon.with_supplement_words(OLD, [("ㄅㄨˇ-ㄗˋ", "補字", -6.0), ("ㄉㄚˇ-ㄗˋ", "打字", -9.0)])
        self.assertIn(("ㄅㄨˇ-ㄗˋ", "補字", -6.0), rows)
        self.assertIn(("ㄉㄚˇ-ㄗˋ", "打字", -5.2), rows)
        self.assertEqual(len(rows), len(OLD) + 1)
        self.assertEqual(build_lexicon.with_supplement_words(rows, [("ㄅㄨˇ-ㄗˋ", "補字", -6.0)]), rows)

    def test_a_reading_not_the_characters_own_stops(self):
        with self.assertRaises(SystemExit):
            build_lexicon.with_supplement_words(OLD, [("ㄅㄨ-ㄗˋ", "補字", -6.0)])  # (補 is ㄅㄨˇ)

    def test_finishing_without_the_stand_in_file_stops(self):
        folder = tempfile.mkdtemp()  # (findings #410: read as none, the #106-lowered words went back up without a word)
        try:
            with self.assertRaises(SystemExit) as stop:
                build_lexicon.finished(OLD, folder)
            self.assertIn("standin_readings.txt", str(stop.exception.code))
        finally:
            shutil.rmtree(folder, ignore_errors=True)

    def test_the_list_reads_right_in_the_dictionary(self):
        build_lexicon.with_supplement_words([(r, p, s) for r, lst in Lexicon().entries.items() for p, s in lst])


if __name__ == "__main__":
    unittest.main()
