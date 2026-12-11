"""The training text of the next student model (#41): Chinese characters with English kept as one mark.

    py -3 tools/lm/next/prepare_next.py [--limit-million N] [--jobs N] [--more] [--out NAME]
    py -3 tools/lm/next/prepare_next.py --text <file> [--text <file> ...] [--exclude <file> ...] [--dev-every N]
        [--train-text <file> ...] [--dev-text <file> ...] --out NAME

Reads common.TRAIN (never common.EVAL; --more: common.train_more() too) and common.WORK/vocab.txt (tools/lm/prepare.py:
the characters the model knows). Writes common.WORK/next/ (--out: common.WORK/<NAME>/):
  vocab.txt   <unk> (0), <s> (1), <en> (2), then the characters of WORK/vocab.txt in their order
  train.u16, dev.u16   each paragraph (a line of a text) with 2+ units as <s> + its units (text.to_units: English and
              letters-and-digits runs one <en>, punctuation and spaces dropped without cutting the text), the last
              DEV_SHARE (tools/lm/prepare.py) of each file's row groups apart as the development set (as tools/lm/prepare.py)
  prepare.txt counts
--text (#48: the talk text): these plain text files instead of the corpus, each line a paragraph; one paragraph of
--dev-every (DEV_EVERY; 0: none) goes to dev.u16, chosen by a hash of its ids (para_key: the same encoded text always on
one side); --train-text files go to train.u16 (posts the converter held out are their --dev-text); --dev-text files go
to dev.u16 whole, and a paragraph of LEAK_MIN_UNITS units or more of the others that one of them has is left out of
train; a line holding an evaluation sentence of an --exclude file (a .tsv's second
column, else each line: their Chinese, 4 characters or more) is left out - whole, as one of its sentences (to 。！？!?)
or as one of its runs of Chinese (held_out). The vocabulary is built the same way, so the files match --out next's.

#48 version B (consult 2026-12-03, review sections 6-8): --boundary encodes each paragraph with engine/lm_units.py's
boundary_units(final=True) - the reference rule itself, a paragraph at a time, each character NFKC on its own - and the
vocabulary gets PAUSE_TOKEN and END_TOKEN at its end; --text-view the same way with the marks dropped (version A on
exactly B's text, to compare the two). Paragraphs are kept (2+ units), split (para_key) and checked for leaks
(LEAK_MIN_UNITS) on the text alone, without the marks, so A and B keep and split the same paragraphs.
--group-every K: of each corpus file only every K-th training group (its development groups all) - a fixed share
across the sources.
"""
import hashlib
import multiprocessing
import os
import re
import sys
import unicodedata

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))

UNK, BOS, EN_ID = 0, 1, 2
MARK = ""  # (an English run, replaced before the text becomes codes)
ALNUM = re.compile(r"[A-Za-z0-9]+(?:[-._][A-Za-z0-9]+)*")
HAN = [(0x3400, 0x9FFF), (0xF900, 0xFAFF)]
HAN_RUN = re.compile("[\u3400-\u9fff\uf900-\ufaff]+")
SENTENCE_END = re.compile("[。！？!?]")
DEV_EVERY = 100  # --text: one line of this many to the development set
TEXT_CHUNK = 200000  # --text: lines encoded at once

_lut = None
_mode = None   # (None: encode_text; "boundary" or "text-view": encode_boundary)
_marks = ()    # (the ids of PAUSE_TOKEN and END_TOKEN in --boundary, else none)


def _init(lut, mode=None, marks=()):
    global _lut, _mode, _marks
    _lut, _mode, _marks = lut, mode, marks


def _units_module():
    root = os.path.dirname(os.path.dirname(os.path.dirname(HERE)))
    if root not in sys.path:
        sys.path.insert(0, root)
    from engine import lm_units
    return lm_units


def encode_boundary(text, lut, marks=()):
    """encode_text by the boundary rule: each paragraph (a line) as BOS + engine/lm_units.boundary_units(line,
    final=True) - its marks as marks (PAUSE id, END id), or dropped when marks is empty (--text-view) - kept when it has
    2+ text units."""
    lm_units = _units_module()
    en_mark = __import__("engine.lm", fromlist=["EN_MARK"]).EN_MARK
    out = []
    for line in text.split("\n"):
        units = lm_units.boundary_units(line.rstrip("\r"), final=True)
        if len(lm_units.text_units(units)) < 2:
            continue
        ids = [BOS]
        for u in units:
            if u == en_mark:
                ids.append(EN_ID)
            elif u == lm_units.PAUSE_MARK:
                if marks:
                    ids.append(marks[0])
            elif u == lm_units.END_MARK:
                if marks:
                    ids.append(marks[1])
            else:
                ids.append(int(lut[ord(u)]))
        out.append(ids)
    return np.array([i for p in out for i in p], dtype=np.uint16)


def encode(text, lut, mode=None, marks=()):
    return encode_boundary(text, lut, marks if mode == "boundary" else ()) if mode else encode_text(text, lut)


def encode_text(text, lut):
    """The ids of one text: each paragraph with 2+ units as BOS + its units (the same as text.to_units)."""
    t = ALNUM.sub(MARK, unicodedata.normalize("NFKC", text))
    codes = np.frombuffer(t.encode("utf-32-le"), dtype=np.uint32)
    keep = codes == ord(MARK)
    for lo, hi in HAN:
        keep |= (codes >= lo) & (codes <= hi)
    para = np.cumsum(codes == 10)[keep]   # (the paragraph of each unit kept)
    ids = lut[codes[keep]]
    if len(ids) == 0:
        return np.zeros(0, dtype=np.uint16)
    counts = np.bincount(para)
    good = counts[para] >= 2
    ids, para = ids[good], para[good]
    if len(ids) == 0:
        return np.zeros(0, dtype=np.uint16)
    starts = np.flatnonzero(np.concatenate(([True], para[1:] != para[:-1])))
    return np.insert(ids, starts, BOS).astype(np.uint16)


def han_only(text):
    """The Chinese characters of text, nothing else."""
    return "".join(HAN_RUN.findall(text))


def eval_sentences(paths):
    """The Chinese (han_only, 4 characters or more) of the evaluation sentences in these files: a .tsv's second column,
    else each line."""
    out = set()
    for path in paths:
        with open(path, encoding="utf-8-sig") as f:
            for line in f:
                line = line.rstrip("\n")
                parts = line.split("\t")
                h = han_only(parts[1] if path.lower().endswith(".tsv") and len(parts) > 1 else line)
                if len(h) >= 4:
                    out.add(h)
    return out


def held_out(line, sentences):
    """line holds one of sentences (eval_sentences): its Chinese whole, a sentence of it (up to 。！？!?) or a run of
    Chinese of it is one. (An evaluation sentence inside a longer run of Chinese is not seen: set lookups only, as
    4.5 million lines against every sentence as a substring would take hours.)"""
    if not sentences:
        return False
    if han_only(line) in sentences:
        return True
    if any(han_only(part) in sentences for part in SENTENCE_END.split(line)):
        return True
    return any(run in sentences for run in HAN_RUN.findall(line))


def paragraphs_of(ids):
    """The paragraphs of encode_text's ids, each with its BOS."""
    if len(ids) == 0:
        return []
    return np.split(ids, np.flatnonzero(ids == BOS)[1:])


def text_of(p, marks=()):
    """A paragraph's ids without the boundary marks (marks: their ids; none: p itself)."""
    return p[~np.isin(p, marks)] if len(marks) else p


def para_key(p, marks=()):
    """What decides a paragraph's side: a hash of its ids (BOS left out) - what the model sees, so the same text, also
    another web address or a character NFKC folds that encode the same, is always on one side (#48, 2026-12-03: the
    line-count split put 1,306 of 44,754 dev paragraphs, 2.92%, in train too, token for token). marks: the boundary
    marks' ids, left out of the hash (version B splits as its text does: consult 2026-12-03)."""
    return hashlib.blake2b(text_of(p, marks)[1:].tobytes(), digest_size=8).digest()


LEAK_MIN_UNITS = 10  # (#48, Neon consult round two 2026-12-03: a train paragraph this long or longer that a --dev-text
#                      file has too is left out of train - memorising it would show in the dev loss; a shorter one (笑死,
#                      好喔) is everyday text both sides have, and leaving it out would take it from training altogether)


def split_ids(ids, dev_every, dev_keys=frozenset(), marks=()):
    """(train ids, dev ids, paragraphs left out) of encode_text's ids: a paragraph whose para_key falls on one of
    dev_every goes to dev (0: none); one in dev_keys (a --dev-text paragraph of LEAK_MIN_UNITS units or more) is left
    out; the others go to train. Nothing goes to dev twice for being in a --dev-text file too. marks: as para_key."""
    train, dev, out = [], [], 0
    for para in paragraphs_of(ids):
        key = para_key(para, marks)
        if dev_every > 0 and int.from_bytes(key, "little") % dev_every == 0:
            dev.append(para)
        elif key in dev_keys:
            out += 1
        else:
            train.append(para)
    empty = np.zeros(0, dtype=np.uint16)
    return (np.concatenate(train) if train else empty), (np.concatenate(dev) if dev else empty), out


def kept_lines(lines, sentences):
    """(the lines not held_out, how many were)."""
    kept = [line for line in lines if not held_out(line, sentences)]
    return kept, len(lines) - len(kept)


def _chunks(path):
    with open(path, encoding="utf-8-sig") as f:
        while True:
            chunk = [line.rstrip("\n") for _, line in zip(range(TEXT_CHUNK), f)]
            if not chunk:
                return
            yield chunk


def _text_main(texts, excludes, dev_every, lut, out_dir, report, dev_texts=(), train_texts=(), mode=None, marks=()):
    """--text: the plain text files as train.u16 and dev.u16 of out_dir (held_out lines left out, encode_text, then
    split_ids). --dev-text files go to dev whole (posts held out by the converter, user_jsonl.py --dev-every);
    --train-text files to train but for the paragraphs a --dev-text file has too; --text files are split by
    split_ids with --dev-every, the --dev-text paragraphs going to dev as well. mode, marks: as encode (--boundary,
    --text-view); the split and the leak check on the text alone."""
    sentences = eval_sentences(excludes)
    dev_keys = set()
    for path in dev_texts:
        for chunk in _chunks(path):
            dev_keys.update(para_key(q, marks) for q in paragraphs_of(encode("\n".join(kept_lines(chunk, sentences)[0]),
                                                                             lut, mode, marks))
                            if len(text_of(q, marks)) - 1 >= LEAK_MIN_UNITS)
    report.append(f"--text {len(texts)} files (one paragraph of {dev_every} to dev, by its ids), --train-text "
                  f"{len(train_texts)}, --dev-text {len(dev_texts)} ({len(dev_keys)} distinct paragraphs of {LEAK_MIN_UNITS}+ "
                  f"units, left out of train); {len(sentences)} evaluation sentences left out where found ({len(excludes)} files)")
    print(report[-1], flush=True)
    n = {"train": [0, 0, 0, 0], "dev": [0, 0, 0, 0]}  # ids, paragraphs, <en>, boundary marks
    left = lines_in = leaked = 0
    sources = [(q, "dev") for q in dev_texts] + [(q, "split") for q in texts] + [(q, "train") for q in train_texts]
    with open(os.path.join(out_dir, "train.u16"), "wb") as ft, open(os.path.join(out_dir, "dev.u16"), "wb") as fd:
        for path, side in sources:
            for chunk in _chunks(path):
                lines_in += len(chunk)
                kept, out = kept_lines(chunk, sentences)
                left += out
                ids = encode("\n".join(kept), lut, mode, marks) if kept else np.zeros(0, dtype=np.uint16)
                if side == "dev":
                    train, dev = np.zeros(0, dtype=np.uint16), ids
                else:
                    train, dev, out = split_ids(ids, dev_every if side == "split" else 0, dev_keys, marks)
                    leaked += out
                for name, part, fh in (("train", train, ft), ("dev", dev, fd)):
                    part.tofile(fh)
                    n[name][0] += len(part)
                    n[name][1] += int((part == BOS).sum())
                    n[name][2] += int((part == EN_ID).sum())
                    n[name][3] += int(np.isin(part, marks).sum()) if len(marks) else 0
    report.append(f"lines {lines_in}, left out (an evaluation sentence) {left}, train paragraphs left out (a --dev-text "
                  f"file has them) {leaked}")
    print(report[-1], flush=True)
    for name in ("train", "dev"):
        ids, bos, en, nm = n[name]
        units = ids - bos - nm
        report.append(f"{name}.u16: {ids} ids, {bos} paragraphs, {units} units, <en> {en} ({en / max(1, units):.2%})"
                      + (f", boundary marks {nm} ({nm / max(1, units):.2%} of the units)" if len(marks) else ""))
        print(report[-1], flush=True)


def _tools():
    """tools/lm on the path (only when run: tests import this file for encode_text alone)."""
    if os.path.dirname(HERE) not in sys.path:
        sys.path.insert(0, os.path.dirname(HERE))


def encode_job(job):
    _tools()
    from prepare import read_group
    path, i = job
    parts = [encode(text, _lut, _mode, _marks) for text in read_group(path, i) if text]
    parts = [p for p in parts if len(p)]
    return np.concatenate(parts) if parts else np.zeros(0, dtype=np.uint16)


def every_kth_train_group(gs, k):
    """Of a file's groups [(index, is_dev)], every k-th training group (the first, the k+1-th, ...) and every dev one."""
    train = [g for g in gs if not g[1]]
    return train[::max(1, k)] + [g for g in gs if g[1]]


def main(argv):
    _tools()
    sys.stdout.reconfigure(encoding="utf-8")
    from common import TRAIN, EVAL, WORK, train_more
    from prepare import groups
    limit = float(argv[argv.index("--limit-million") + 1]) if "--limit-million" in argv else 0
    every = int(argv[argv.index("--group-every") + 1]) if "--group-every" in argv else 0
    jobs = int(argv[argv.index("--jobs") + 1]) if "--jobs" in argv else max(1, (os.cpu_count() or 2) // 2)
    mode = "boundary" if "--boundary" in argv else "text-view" if "--text-view" in argv else None
    if "--boundary" in argv and "--text-view" in argv:
        sys.exit("--boundary or --text-view, not both")
    files = TRAIN + (train_more() if "--more" in argv else [])
    assert not set(files) & set(EVAL.values())
    old = open(os.path.join(WORK, "vocab.txt"), encoding="utf-8").read().rstrip("\n").split("\n")
    assert old[:2] == ["<unk>", "<s>"], "WORK/vocab.txt: run tools/lm/prepare.py first"
    vocab = ["<unk>", "<s>", "<en>"] + old[2:]
    lut = np.zeros(0x110000, dtype=np.uint16)  # (UNK for all the rest)
    for i, ch in enumerate(vocab[3:], 3):
        lut[ord(ch)] = i
    lut[ord(MARK)] = EN_ID
    marks = ()
    if mode == "boundary":
        lm_units = _units_module()
        marks = (len(vocab), len(vocab) + 1)
        vocab = vocab + [lm_units.PAUSE_TOKEN, lm_units.END_TOKEN]
    out_dir = os.path.join(WORK, argv[argv.index("--out") + 1] if "--out" in argv else "next")
    texts = [argv[i + 1] for i, a in enumerate(argv) if a == "--text"]
    text_mode = any(a in ("--text", "--train-text", "--dev-text") for a in argv)
    if (text_mode or mode or every) and "--out" not in argv:  # (else it would write over the corpus's own next/)
        sys.exit("--text, --boundary, --text-view and --group-every need --out")
    os.makedirs(out_dir, exist_ok=True)
    with open(os.path.join(out_dir, "vocab.txt"), "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(vocab) + "\n")
    what = {"boundary": " + the boundary marks", "text-view": ", the boundary rule's text"}.get(mode, "")
    if text_mode:
        report = []
        dev_every = int(argv[argv.index("--dev-every") + 1]) if "--dev-every" in argv else DEV_EVERY
        _text_main(texts, [argv[i + 1] for i, a in enumerate(argv) if a == "--exclude"], dev_every, lut, out_dir,
                   report, [argv[i + 1] for i, a in enumerate(argv) if a == "--dev-text"],
                   [argv[i + 1] for i, a in enumerate(argv) if a == "--train-text"], mode, marks)
        report.append(f"vocabulary {len(vocab)} (WORK/vocab.txt + <en>{what})")
        with open(os.path.join(out_dir, "prepare.txt"), "w", encoding="utf-8") as f:
            f.write("\n".join(report) + "\n")
        return
    work = []
    print(f"{len(files)} files", flush=True)
    for path in files:
        gs = groups(path)
        if limit:  # (a quick run: the first groups of each file, and its development groups)
            train = [g for g in gs if not g[1]][:max(1, int(limit))]
            gs = train + [g for g in gs if g[1]]
        if every:
            gs = every_kth_train_group(gs, every)
        work += [(path, i, dev) for i, dev in gs]
    report = []
    for name, want_dev in (("train", False), ("dev", True)):
        n = en = bos = nm = 0
        with open(os.path.join(out_dir, name + ".u16"), "wb") as f, \
                multiprocessing.Pool(jobs, initializer=_init, initargs=(lut, mode, marks)) as pool:
            for ids in pool.imap(encode_job, [(p, i) for p, i, dev in work if dev == want_dev], chunksize=2):
                ids.tofile(f)
                n += len(ids)
                en += int((ids == EN_ID).sum())
                bos += int((ids == BOS).sum())
                nm += int(np.isin(ids, marks).sum()) if marks else 0
        units = n - bos - nm
        report.append(f"{name}.u16: {n} ids, {bos} paragraphs, {units} units, <en> {en} ({en / max(1, units):.2%})"
                      + (f", boundary marks {nm} ({nm / max(1, units):.2%} of the units)" if marks else ""))
        print(report[-1], flush=True)
    report.append(f"vocabulary {len(vocab)} (WORK/vocab.txt + <en>)")
    with open(os.path.join(out_dir, "prepare.txt"), "w", encoding="utf-8") as f:
        f.write("\n".join(report) + "\n")


if __name__ == "__main__":
    main(sys.argv[1:])
