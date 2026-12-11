"""Build data/lexicon.txt from McBopomofo source data.

Usage:
    python tools/build_lexicon.py <McBopomofo Source/Data dir> <english word list> <out dir>
    python tools/build_lexicon.py --patch <lexicon.txt>     COMMON_READINGS and the stand-in words applied to a built file

Output (UTF-8, one entry per line):
    lexicon.txt   reading<TAB>phrase<TAB>log10 score   (reading = syllables joined by '-')
    english.txt   english words, most frequent first
"""
import math
import os
import sys

UNK_SCORE = -8.0          # characters never seen in the corpus
POLY_DEFAULT = -6.8       # secondary readings with no priority info (same as McBopomofo)
LN2 = math.log10(2)
# Readings people type that the source does not have, or ranks so low that the syllable counts as
# obscure (engine: RARE_SCORE) and its keys come out as English:
# - 嗨 is ㄏㄞˋ first there, ㄏㄞ a secondary reading with no priority (POLY_DEFAULT): ㄏㄞ + space
#   was "c9 " (GitHub issue 1). It gets the character's own score (COMMON_OWN_SCORE).
# - the neutral tone of the particles of everyday talk, syllables no character had (好囉 was 好xji7)
#   or only obscure ones (ㄌㄡ˙; reported 2026-11-03 and since). They get
#   COMMON_FLOOR, just above RARE_SCORE (-6.0): the engine shares a character's count in the corpus
#   among its readings by their scores, and a new reading at the character's own score took half
#   of it from the reading it had (哇 typed ㄨㄚ came out 挖).
# Left out: 喔 哦 ㄛ˙, 欸 ㄟ˙, 唉 ㄞ˙ - their keys are i7, o7, 97, which people type as they are
# (core i7), and these are typed in the first tone; 哇 ㄨㄚ˙, 嚕 ㄌㄨ˙ - 娃 and 碌 are the common
# characters there (忙碌); 齁 ㄏㄡ˙ - above its own reading ㄏㄡ it was what the lookup tool filled in;
# 咩 ㄇㄧㄝ˙, 唷 ㄧㄛ˙ - even at COMMON_FLOOR they took enough from ㄇㄧㄝ and ㄧㄛ, which type them, to
# change a pair (咩都 came out 乜都).
COMMON_OWN_SCORE = {("ㄏㄞ", "嗨")}  # (the others: COMMON_FLOOR)
COMMON_READINGS = [
    ("ㄏㄞ", "嗨"),
    ("ㄌㄨㄛ˙", "囉"), ("ㄧㄝ˙", "耶"), ("ㄌㄧㄝ˙", "咧"), ("ㄏㄟ˙", "嘿"), ("ㄧㄡ˙", "呦"), ("ㄌㄡ˙", "嘍"),
    # 齁 ㄏㄡ (#103, the user 2026-11-28: c. + space typed English c.): its own reading, the syllable's most common
    # character, at -6.58 below RARE_SCORE - the whole syllable obscure; 齁 has no other reading to take from.
    # The user: not 齁 alone, every one of that kind - of the obscure syllables whose keys came out English
    # (docs/superpowers/items/103/obscure_syllables.py), the characters of everyday typing whose keys are no digits
    # (誒 ,4 and 吽 .6 left out: 3.6 would turn; 俺 03, 玵 06, 摁 p4 likewise) nor obscure (㩙 no, 鞥, 䅰 ...).
    # Left out too: 噘 ㄐㄩㄝ, 簪 ㄗㄢ, 蒿 ㄏㄠ - lifted, their syllable came out as another, obscure character after a
    # common one (我撍, 不䦈, 大䜰: docs/superpowers/items/103/neighbor_changes_2026-11-28.txt), worse than the keys;
    # and 摟 ㄌㄡ: its other reading ㄌㄡˇ shares 摟's corpus count by the readings' scores, so lifting ㄌㄡ took from
    # it and ㄌㄡˇ came out as 㟺 after 公, 民, 廣 (code-reviewer, findings #281); and 囔 ㄋㄤ, 啷 ㄌㄤ, 噌 ㄘㄥ - their
    # keys s; x; h/ are typed as they are in code, as i7 above (int x; came out int 啷, return s; return 囔: findings
    # #282, #285), for characters seldom typed (嘟囔, 噹啷). 齁's c. too in English (born c. 1900) - the user's call.
    ("ㄏㄡ", "齁"), ("ㄋㄠ", "孬"),
]
COMMON_FLOOR = -5.9
# #79 (the user 2026-11-25, 2026-11-30): common words the source lacks, (reading, phrase, score). They are new phrases, and
# data/bigram.bin numbers the dictionary's phrases: after adding one it is redone with tools/build_bigram.py --add (their
# statistics added to the file as it was, the rest unchanged - the user 2026-11-30, after a whole rebuild turned 24 other
# sentences of the evaluation wrong). Each reading must be its characters' own (a check: a typo would add a word no one
# types). The words: 補字 (typed 補自, 2026-11-25) and other common words found missing (2026-12-01, the user's choice
# after a scan). The score: how often the word appears as a string in the corpus
# (tools/lm/common.py TRAIN), log10 of its share of the corpus's words (docs/superpowers/items/79/word_counts.py: 很常
# 8009 times of 846,769,250), at least -6.0 (RARE_SCORE: a word people taught is never obscure). Not the bigram's own
# count: the corpus is segmented with these scores, so it cannot set them (很常 at -6.0 was split everywhere: 0).
# Left out (the user 2026-12-01, after the evaluation): 輕量 跨夜 小瞧 長句 - each took a homophone the dictionary
# writes otherwise (清亮, 跨頁, 小喬, 長劇) in more sentences than it fixed (輕量: 44 right -> wrong, 2 wrong -> right).
SUPPLEMENT_WORDS = [
    ("ㄅㄨˇ-ㄗˋ", "補字", -6.0),
    ("ㄏㄣˇ-ㄔㄤˊ", "很常", -5.02),
    ("ㄧ-ㄐㄧㄢˋ", "一鍵", -5.38), ("ㄧˊ-ㄐㄧㄢˋ", "一鍵", -5.38),  # (一 as 一件 is written: both readings)
    ("ㄘㄜˋ-ㄕˋ-ㄐㄧˊ", "測試集", -6.0),
    ("ㄒㄩㄣˋ-ㄌㄧㄢˋ-ㄐㄧˊ", "訓練集", -6.0),
    ("ㄧㄥ-ㄕㄨˋ", "英數", -6.0),
    ("ㄔㄨㄥˊ-ㄕˋ", "重試", -6.0),
    ("ㄓㄡ-ㄐㄧˇ", "週幾", -6.0),
    ("ㄇㄟˇ-ㄐㄧㄢˋ", "每鍵", -6.0),
    ("ㄓ-ㄩˇ", "支語", -6.0),
    ("ㄗㄥ-ㄕㄤ", "增傷", -6.0),
    ("ㄍㄨㄤ-ㄑㄩ", "光驅", -6.0),
    ("ㄍㄤˋ-ㄐㄧㄥ", "槓精", -6.0),
]
# #106 (the user 2026-11-29): the words of a character's stand-in reading (standin_readings.txt beside the dictionary, made
# by tools/build_standins.py from the MOE dictionary: 那 ㄋㄚˇ for 哪) are lowered by their whole cost (with_minor_readings);
# no other reading is lowered (cap 0)
MINOR_CAP = 0.0
MINOR_THRESHOLD = 0.5


def with_common_readings(rows):
    """rows [(reading, phrase, score)] with COMMON_READINGS in: those of COMMON_OWN_SCORE at the best
    score of their character, the others at COMMON_FLOOR (the same rows again when they are in already)."""
    best = {}
    for r, p, s in rows:
        if s > best.get(p, UNK_SCORE - 1):
            best[p] = s
    missing = [p for _, p in COMMON_READINGS if p not in best]
    if missing:  # (bigram.bin numbers the dictionary's phrases: a new one would not load with it)
        sys.exit(f"COMMON_READINGS: no such character in the data: {missing}")
    have = {(r, p) for r, p, _ in rows}
    wanted = {(r, p): max(best[p], COMMON_FLOOR) if (r, p) in COMMON_OWN_SCORE else COMMON_FLOOR
              for r, p in COMMON_READINGS}
    # (a floor: a row the data already scores higher keeps its score - findings #289)
    return [(r, p, max(s, wanted[(r, p)]) if (r, p) in wanted else s) for r, p, s in rows] + \
        [(r, p, s) for (r, p), s in wanted.items() if (r, p) not in have]


def with_minor_readings(rows, cap, threshold=0.5, stand_ins=()):
    """rows with each word of 2+ characters lowered under its readings that read a character the way it is seldom read
    (#106: 那間 under ㄋㄚˇ-ㄐㄧㄢ scored as under ㄋㄚˋ-ㄐㄧㄢ and beat 哪 + 間). A reading's cost is the sum over its
    characters of (the character's own score at that syllable - its best own score), a neutral-tone syllable costing
    nothing (我們 ㄇㄣ˙, 什麼 ㄇㄜ˙); a reading costing more than threshold beyond the word's cheapest is lowered by that
    much, at most cap. Only by cap: the source gives most second readings no rank at all (POLY_DEFAULT), so 那 ㄋㄚˇ
    looks no rarer than 角 ㄐㄩㄝˊ (角色's own reading) or 較 ㄐㄧㄠˇ (比較 as typed) - lowered a little, the 選字模型
    decides in context. stand_ins: (character, syllable) pairs read so only as another character's stand-in (那 ㄋㄚˇ for
    哪) - their cost is not capped. Relative to the word's best score over its readings, so applying it twice changes
    nothing."""
    own, best_own = {}, {}
    for r, p, s in rows:
        if len(p) == 1 and "-" not in r:
            own[(p, r)] = max(s, own.get((p, r), UNK_SCORE - 1))
            best_own[p] = max(s, best_own.get(p, UNK_SCORE - 1))

    def cost(word, reading):
        syl = reading.split("-")
        if len(syl) != len(word):
            return 0.0
        return sum(own.get((ch, y), best_own[ch]) - best_own[ch] for ch, y in zip(word, syl)
                   if not y.endswith("˙") and ch in best_own)

    by_word = {}
    for r, p, s in rows:
        if len(p) >= 2:
            by_word.setdefault(p, []).append((r, s))
    new = {}
    for w, rs in by_word.items():
        if len({r for r, _ in rs}) < 2:
            continue
        costs = {r: cost(w, r) for r, _ in rs}
        cheapest = max(costs.values())
        top = max(s for _, s in rs)
        for r, _ in rs:
            d = costs[r] - cheapest
            if d < -threshold:
                free = any((ch, y) in stand_ins for ch, y in zip(w, r.split("-")))
                new[(r, w)] = top + (d if free else max(d, -cap))
    return [(r, p, new.get((r, p), s)) for r, p, s in rows]


def read_standins(path):
    """(character, syllable) pairs of standin_readings.txt, # a comment; none without the file."""
    out = set()
    if os.path.isfile(path):
        with open(path, encoding="utf-8") as f:
            for line in f:
                parts = line.rstrip("\r\n").split("\t")
                if not line.startswith("#") and len(parts) >= 2 and parts[0] and parts[1]:
                    out.add((parts[0], parts[1]))
    return out


def with_supplement_words(rows, words=None):
    """rows with SUPPLEMENT_WORDS (or words) in; a row the data has already keeps its score. Stops on a word whose
    reading is not its characters' own."""
    words = SUPPLEMENT_WORDS if words is None else words
    own = {(p, r) for r, p, _ in rows if len(p) == 1}
    wrong = [p for r, p, _ in words if len(r.split("-")) != len(p) or not all(
        (ch, y) in own for ch, y in zip(p, r.split("-")))]
    if wrong:
        sys.exit(f"SUPPLEMENT_WORDS: a reading that is not its characters' own: {wrong}")
    have = {(r, p) for r, p, _ in rows}
    return rows + [(r, p, s) for r, p, s in words if (r, p) not in have]


def finished(rows, folder):
    """rows as written: SUPPLEMENT_WORDS (#79) and COMMON_READINGS in, the words of standin_readings.txt (in folder)
    lowered (#106). Stops without standin_readings.txt: read as none, every word #106 lowered would go back up (findings
    #410: a patched copy without it put 44 rows back, 那邊 ㄋㄚˇ-ㄅㄧㄢ -8.49 -> -4.43, and said nothing)."""
    path = os.path.join(folder, "standin_readings.txt")
    if not os.path.isfile(path):
        sys.exit(f"{path}: missing (tools/build_standins.py makes it) - without it the stand-in words would not be lowered")
    stand_ins = read_standins(path)
    return with_minor_readings(with_common_readings(with_supplement_words(rows)), MINOR_CAP, MINOR_THRESHOLD, stand_ins)


def write_lexicon(path, rows):
    rows = sorted(rows, key=lambda x: (x[0], -x[2]))
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        for r, p, s in rows:
            f.write(f"{r}\t{p}\t{s:.4f}\n")


def patch(path):
    """COMMON_READINGS and the stand-in words applied to a lexicon.txt built before they were listed (no source data
    needed: standin_readings.txt beside it)."""
    rows = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            r, p, s = line.rstrip("\n").split("\t")
            rows.append((r, p, float(s)))
    out = finished(rows, os.path.dirname(os.path.abspath(path)))
    new = sorted({p for _, p, _ in out} - {p for _, p, _ in rows})
    write_lexicon(path, out)
    print(f"{len(rows)} lexicon rows, {len(COMMON_READINGS)} common readings")
    if new:  # (bigram.bin numbers the dictionary's phrases: it no longer loads until redone)
        print(f"new phrases {new}: redo data/bigram.bin with tools/build_bigram.py --add <the lexicon before> "
              f"<the bigram.bin before> ... (docs/development.md)")


def read_pairs(path):
    out = {}
    with open(path, encoding="utf-8") as f:
        for line in f:
            parts = line.split()
            if len(parts) >= 2 and not line.startswith("#"):
                out.setdefault(parts[0], parts[1])
    return out


def main(src, english_path, out_dir):
    occ = {}
    with open(os.path.join(src, "phrase.occ"), encoding="utf-8") as f:
        for line in f:
            parts = line.split()
            if len(parts) == 2 and parts[1].isdigit():
                occ[parts[0]] = int(parts[1])
    total = sum(occ.values())

    phon = [read_pairs(os.path.join(src, f"heterophony{i}.list")) for i in (1, 2, 3)]

    readings = {}  # phrase -> [reading, ...] keeping file order
    with open(os.path.join(src, "BPMFBase.txt"), encoding="utf-8") as f:
        for line in f:
            parts = line.split()
            if len(parts) >= 2:
                readings.setdefault(parts[0], []).append(parts[1])
    with open(os.path.join(src, "BPMFMappings.txt"), encoding="utf-8") as f:
        for line in f:
            parts = line.split()
            if len(parts) >= 2 and not line.startswith("#"):
                readings.setdefault(parts[0], []).append("-".join(parts[1:]))

    rows = []
    for phrase, rs in readings.items():
        if any("㄀" <= ch <= "ㄯ" for ch in phrase):
            continue  # bare zhuyin symbols would make "ㄇ" look like a syllable
        count = occ.get(phrase)
        base = math.log10(count / total) if count else UNK_SCORE
        rs = list(dict.fromkeys(rs))
        for r in rs:
            score = base
            if len(phrase) == 1 and len(rs) > 1 and phrase in phon[0]:
                if r == phon[0][phrase]:
                    score = base
                elif r == phon[1].get(phrase):
                    score = max(base - LN2, POLY_DEFAULT)
                elif r == phon[2].get(phrase):
                    score = max(base - 2 * LN2, POLY_DEFAULT)
                else:
                    score = min(base, POLY_DEFAULT)
            rows.append((r, phrase, score))

    os.makedirs(out_dir, exist_ok=True)
    write_lexicon(os.path.join(out_dir, "lexicon.txt"), finished(rows, out_dir))

    words = []
    with open(english_path, encoding="utf-8") as f:
        for line in f:
            w = line.strip().lower()
            if w.isascii() and w.isalpha():
                words.append(w)
    with open(os.path.join(out_dir, "english.txt"), "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(dict.fromkeys(words)) + "\n")
    print(f"{len(rows)} lexicon rows, {len(words)} english words")


if __name__ == "__main__":
    if sys.argv[1:2] == ["--patch"]:
        patch(sys.argv[2])
    else:
        main(*sys.argv[1:4])
