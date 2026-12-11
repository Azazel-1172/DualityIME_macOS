"""Build data/bigram.bin: how often phrase B follows phrase A in real text.

Usage:
    python tools/build_bigram.py <out file> <max million chars per file> <corpus.parquet>...
        [--keep N,N,...] [--min-count N]
    python tools/build_bigram.py --add <old lexicon.txt> <old bigram.bin> <out file> <max million chars per file>
        <corpus.parquet>... [--min-count N]

The corpus is segmented with the lexicon itself (best unigram path), then
adjacent phrase pairs are counted. Only pairs seen at least MIN_COUNT times
are kept, the MAX_PAIRS most common. File format: see engine/bigram.py.
A max of 0 chars per file takes each file whole. --keep writes one file per
number of pairs from the same count (<out file>.<N>), --min-count replaces MIN_COUNT.

--add (#79): the phrases data/lexicon.txt has and <old lexicon.txt> lacks (tools/build_lexicon.py SUPPLEMENT_WORDS)
get their statistics added to <old bigram.bin> (built on <old lexicon.txt>), which otherwise stays as it was: its pairs
and unigrams move to the ids of the lexicon now (an id is a phrase's place in the sorted vocabulary, so one new phrase
moves the others: carried_over), and the corpus, segmented with the lexicon now, gives each added phrase its unigram
and its pairs either way seen MIN_COUNT times or more (all of them: they are few), from that corpus's counts.
"""
import collections
import math
import multiprocessing
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from engine.bigram import SHIFT, UNSEEN, BigramModel, write_bigrams, vocabulary  # noqa: E402
from engine.lexicon import Lexicon, MAX_PHRASE_LEN  # noqa: E402

MIN_COUNT = 3
MAX_PAIRS = 3_000_000  # keeps data/bigram.bin around 30 MB
HAN_RUN = re.compile(r"[㐀-鿿豈-﫿]+")

_best = None  # phrase -> best unigram score, per worker
_vocab = None  # phrase -> id
_only = None  # ids whose pairs are counted (--add), or None: every pair


def _init(best, vocab, only=None):
    global _best, _vocab, _only
    _best, _vocab, _only = best, vocab, only


def segment(run):
    n = len(run)
    best = [(0.0, 0, None)] + [None] * n  # (score, back pointer, phrase)
    for i in range(n):
        if best[i] is None:
            continue
        base = best[i][0]
        for l in range(1, min(MAX_PHRASE_LEN, n - i) + 1):
            w = run[i:i + l]
            s = _best.get(w)
            if s is None:
                if l == 1:
                    s = -10.0  # unknown character
                else:
                    continue
            c = base + s
            if best[i + l] is None or c > best[i + l][0]:
                best[i + l] = (c, i, w)
    words = []
    j = n
    while j > 0:
        _, i, w = best[j]
        words.append(w)
        j = i
    return words[::-1]


def count_texts(texts):
    uni = collections.Counter()
    bi = collections.Counter()
    for text in texts:
        for run in HAN_RUN.findall(text):
            ids = [_vocab.get(w, -1) for w in segment(run)]
            uni.update(ids)
            bi.update((a << SHIFT) | b for a, b in zip(ids, ids[1:])
                      if a >= 0 and b >= 0 and (_only is None or a in _only or b in _only))
    return uni, bi


def batches(paths, max_chars_per_file, size=2000):
    """Texts in batches, at most max_chars_per_file from each file so that
    no single source (encyclopedia vs. web) dominates."""
    import pyarrow.parquet as pq
    batch = []
    for path in paths:
        pf = pq.ParquetFile(path)
        column = "text" if "text" in pf.schema_arrow.names else pf.schema_arrow.names[0]
        total = 0
        for rb in pf.iter_batches(columns=[column], batch_size=1000):
            for text in rb.column(0).to_pylist():
                batch.append(text)
                total += len(text)
                if len(batch) >= size:
                    yield batch
                    batch = []
            if 0 < max_chars_per_file <= total:
                break
    if batch:
        yield batch


def parse_args(args):
    """(corpus paths, --keep list or None, --min-count)"""
    paths, keep, min_count = [], None, MIN_COUNT
    args = list(args)
    while args:
        a = args.pop(0)
        if a == "--keep":
            keep = [int(x) for x in args.pop(0).split(",")]
        elif a == "--min-count":
            min_count = int(args.pop(0))
        else:
            paths.append(a)
    return paths, keep, min_count


def count(lexicon, vocab, paths, max_million, only=None):
    """(unigram counts by id, pair counts by key) of the corpus segmented with lexicon; only: the ids whose pairs are
    counted (None: every pair)."""
    best = {}
    for lst in lexicon.entries.values():
        for p, s in lst:
            if s > best.get(p, -99.0):
                best[p] = s
    uni = collections.Counter()
    bi = collections.Counter()
    with multiprocessing.Pool(initializer=_init, initargs=(best, vocab, only)) as pool:
        for k, (u, b) in enumerate(pool.imap_unordered(count_texts, batches(paths, float(max_million) * 1e6))):
            uni.update(u)
            bi.update(b)
            if k % 20 == 0:
                print(f"batch {k}: {len(bi)} pairs", flush=True)
    return uni, bi


def carried_over(old_model, old_vocab, new_vocab):
    """rows [(prev id, next id, log10 P)] and unigrams [log10 P or None] of a bigram file built on old_vocab
    (old_model: its BigramModel), in the ids of new_vocab: what involves a phrase new_vocab lacks is dropped, a phrase
    old_vocab lacks is unseen. The values are the file's own (log10 P * 1000, written back unchanged)."""
    ids = {w: i for i, w in enumerate(new_vocab)}
    mask = (1 << SHIFT) - 1
    rows = []
    for k, v in zip(old_model.keys, old_model.vals):
        a, b = ids.get(old_vocab[k >> SHIFT]), ids.get(old_vocab[k & mask])
        if a is not None and b is not None:
            rows.append((a, b, v / 1000))
    unigrams = [None] * len(new_vocab)
    for i, w in enumerate(old_vocab):
        j = ids.get(w)
        if j is not None and old_model.uni[i] != UNSEEN:
            unigrams[j] = old_model.uni[i] / 1000
    return rows, unigrams


def add(old_lexicon_path, old_path, out_path, max_million, *args):
    """--add (see the module docstring)."""
    paths, keep, min_count = parse_args(args)
    if keep:
        sys.exit("--add writes one file: no --keep")
    lexicon, old_lexicon = Lexicon(), Lexicon(old_lexicon_path)
    new_vocab, old_vocab = vocabulary(lexicon), vocabulary(old_lexicon)
    added = sorted(set(new_vocab) - set(old_vocab))
    if not added:
        sys.exit(f"nothing to add: data/lexicon.txt has no phrase {old_lexicon_path} lacks")
    dropped = len(set(old_vocab) - set(new_vocab))
    rows, unigrams = carried_over(BigramModel(old_lexicon, old_path), old_vocab, new_vocab)
    vocab = {w: i for i, w in enumerate(new_vocab)}
    only = {vocab[w] for w in added}
    uni, bi = count(lexicon, vocab, paths, max_million, only=only)
    total = sum(c for i, c in uni.items() if i >= 0)
    for w in added:
        c = uni.get(vocab[w], 0)
        unigrams[vocab[w]] = math.log10(c / total) if c else None
        print(f"{w}: seen {c} times")
    mask = (1 << SHIFT) - 1
    # (only the added phrases' pairs, here too: an old pair counted again would be written twice - a duplicate key the
    # lookup reads either way - and with this corpus's value instead of the file's; findings #411)
    new = [(k >> SHIFT, k & mask, math.log10(c / uni[k >> SHIFT])) for k, c in bi.items()
           if c >= min_count and ((k >> SHIFT) in only or (k & mask) in only)]
    write_bigrams(out_path, rows + new, unigrams)
    print(f"{total} words; {len(rows)} pairs carried over ({dropped} phrases the lexicon no longer has), {len(new)} "
          f"pairs of {len(added)} added phrases seen {min_count}+ times -> {out_path}")


def main(out_path, max_million, *args):
    paths, keep, min_count = parse_args(args)
    lexicon = Lexicon()
    vocab = {w: i for i, w in enumerate(vocabulary(lexicon))}
    uni, bi = count(lexicon, vocab, paths, max_million)
    mask = (1 << SHIFT) - 1
    ranked = sorted(((c, k) for k, c in bi.items() if c >= min_count), reverse=True)
    total = sum(c for i, c in uni.items() if i >= 0)
    unigrams = [None] * len(vocab)
    for i, c in uni.items():
        if i >= 0:
            unigrams[i] = math.log10(c / total)
    for n in keep or [MAX_PAIRS]:
        path = f"{out_path}.{n}" if keep else out_path
        rows = [(k >> SHIFT, k & mask, math.log10(c / uni[k >> SHIFT])) for c, k in ranked[:n]]
        write_bigrams(path, rows, unigrams)
        print(f"{sum(uni.values())} words, kept {len(rows)} of {len(bi)} pairs "
              f"({len(ranked)} seen {min_count}+ times) -> {path}")


if __name__ == "__main__":
    if sys.argv[1:2] == ["--add"]:
        add(*sys.argv[2:])
    else:
        main(*sys.argv[1:])
