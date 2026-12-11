"""Phrase dictionary plus the per-user learned preferences."""
import itertools
import json
import math
import os
import re
import time

from . import symbols

MAX_PHRASE_LEN = 8
DATA_DIR = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "data")

# (#47) 不 and 一 change their tone before others: the dictionary writes the changed one (不對 ㄅㄨˊ ㄉㄨㄟˋ, 一定
# ㄧˊ ㄉㄧㄥˋ), people type their own (ㄅㄨˋ, ㄧ). Typed syllable -> (the changed ones, the character).
SANDHI = {"ㄅㄨˋ": (("ㄅㄨˊ",), "不"), "ㄧ": (("ㄧˊ", "ㄧˋ"), "一")}
SANDHI_TYPED = {c: t for t, (changed, _) in SANDHI.items() for c in changed}  # changed -> typed
SANDHI_MAX = 2  # positions changed in one word at most (一年一度, 天不怕地不怕)


def is_sandhi(typed, syl, ch):
    """syl is the changed tone of typed for ch (ㄅㄨˋ, ㄅㄨˊ, 不)."""
    rule = SANDHI.get(typed)
    return rule is not None and ch == rule[1] and syl in rule[0]



def is_han(ch):
    """A Chinese character as the engine counts one: the ranges the language model's training text keeps
    (tools/lm/prepare.py RANGES: 㐀-鿿, 豈-﫿; cpp/engine/util.h is_han)."""
    return "㐀" <= ch <= "鿿" or "豈" <= ch <= "﫿"


def _is_han(text):
    """Chinese characters only (肯德基)."""
    return bool(text) and all(is_han(ch) for ch in text)

def _toneless(reading_key):
    """ㄒㄧㄚˋ-ㄗㄞˋ -> ㄒㄧㄚ-ㄗㄞ"""
    return "-".join(s.rstrip("ˊˇˋ˙") for s in reading_key.split("-"))


def _name_units(syls, written):
    """The units of a name as written in names.txt (#14): ("zh", reading, character), ("lit", "·"), ("k", letter);
    the | between a Japanese family and given name is none."""
    units, n = [], 0
    for ch in written:
        if ch == "|":
            continue
        if _is_han(ch):
            units.append(("zh", syls[n] if n < len(syls) else "", ch))
            n += 1
        else:
            units.append(("lit", ch) if ch == "·" else ("k", ch))
    return units


UNRANKED = -6.79   # (a single character's score at or below this: the source gave that reading no rank - POLY_DEFAULT)
RARE_SHARE = 0.1   # (#106: an unranked reading under this share of its character's words is shared out in pairs too)


class Lexicon:
    def __init__(self, path=None):
        path = path or os.path.join(DATA_DIR, "lexicon.txt")
        self.entries = {}  # reading -> [(phrase, score)] best first
        with open(path, encoding="utf-8") as f:
            for line in f:
                reading, phrase, score = line.rstrip("\n").split("\t")
                self.entries.setdefault(reading, []).append((phrase, float(score)))
        mass = {}  # phrase -> sum of 10^score over its readings
        for lst in self.entries.values():
            lst.sort(key=lambda x: -x[1])
            for p, s in lst:
                mass[p] = mass.get(p, 0.0) + 10 ** s
        # phrase -> log10 of the total over all its readings, so a reading's share of the phrase is
        # 10 ** (score - reading_mass[phrase]). (#106 tried counting readings apart only by the neutral tone once - 吧
        # ㄅㄚ / ㄅㄚ˙ - for the share of every minor reading in pairs; with the share only for stand-in and rare readings
        # it is not needed, and it left 你老嗎 as typed under 注音自動校正 and wrote 吧 for 18 alone: dropped 2026-11-30)
        self.reading_mass = {p: math.log10(m) for p, m in mass.items()}
        # (reading, phrase) whose pair term carries the reading's share of the phrase too (#106, composer._edge)
        self.shared_readings = self._shared_readings(os.path.join(os.path.dirname(path), "standin_readings.txt"))
        self._by_start = None  # first reading -> phrases of 2+ syllables, see completions()
        self._by_toneless = None  # readings without tones -> reading keys, see reads_with_other_tones()
        self._with_char = None  # character -> [(reading, word of 2+ characters with it)], see variant_share()
        self._variant_shares = {}
        # Names of well-known people and characters (names.txt next to the dictionary, made by
        # tools/build_names.py): reading -> [(name, score)]. Kept apart from entries: they are candidates
        # for converting only (phrase_candidates(..., names=True)), not words for the English / zhuyin
        # judgment, 注音自動校正 or completions, and bigram.bin numbers the dictionary's words alone.
        self.names = {}
        # Characters' names come with the way they are written (a fourth column, #14): 艾連·葉卡, 竈門|炭治郎.
        self.name_written = {}  # Han characters -> as written with its dots (艾連葉卡 -> 艾連·葉卡)
        self._name_starts = {}  # reading key of a name's first parts -> [(those parts, written, rest units)]
        self._name_rows = []  # (reading key, written) of every name, names.txt's order (name_prefixes)
        self._name_prefix = None  # reading key of a name's first 2+ characters -> [(row, characters)], on first use
        names_path = os.path.join(os.path.dirname(path), "names.txt")
        if os.path.isfile(names_path):
            with open(names_path, encoding="utf-8") as f:
                self.add_names(f)
        # The character usually typed right after an English word, by syllable (after_english.txt next to the
        # dictionary, made by tools/build_after_english.py; #42): (word lower-cased, reading) -> character (CP + ㄓˊ: 值)
        self.after_english = {}
        after_path = os.path.join(os.path.dirname(path), "after_english.txt")
        if os.path.isfile(after_path):
            with open(after_path, encoding="utf-8") as f:
                self.add_after_english(f)
        # 簡體輸出 (#32): OpenCC's tables (data/opencc next to the dictionary)
        from engine.script import Script
        self.script = Script.load(os.path.dirname(path))

    def _shared_readings(self, standin_path):
        """(reading, phrase) entries whose pair term carries the reading's share of the phrase too (#106, the user
        2026-11-29 「罕用 <10%」): P(phrase | prev) counts the phrase however it was read, so 是 + ㄋㄚˇ got all of 是那
        (哪 meant), 看 + ㄧㄡˋ all of 看有, 剛剛 + ㄉㄧˋ all of 剛剛的. Those of standin_readings.txt next to the dictionary
        (a character read so as another's stand-in, from the MOE dictionary: 那 ㄋㄚˇ for 哪) with every word reading a
        character so, and a single character's unranked reading (UNRANKED) that under RARE_SHARE of the weight of its
        words of 2+ characters reads so, or that has no such words (有 ㄧㄡˋ none, 的 ㄉㄧˋ 6%). Not 得 ㄉㄜ˙ (36%): a
        reading people use, and the pair (修得) already tells it - sharing it out wrote 修的 (the evaluations of
        docs/superpowers/items/106)."""
        stand_ins = set()
        if os.path.isfile(standin_path):
            with open(standin_path, encoding="utf-8") as f:
                for line in f:
                    parts = line.rstrip("\r\n").split("\t")
                    if not line.startswith("#") and len(parts) >= 2 and parts[0] and parts[1]:
                        stand_ins.add((parts[0], parts[1]))
        out, words = set(), {}
        for r, lst in self.entries.items():
            syls = r.split("-")
            for p, s in lst:
                if len(p) != len(syls):
                    continue
                if stand_ins and any((ch, y) in stand_ins for ch, y in zip(p, syls)):
                    out.add((r, p))
                if len(p) > 1:
                    for ch, y in zip(p, syls):
                        w = words.setdefault(ch, {})
                        w[y] = w.get(y, 0.0) + 10 ** s
        for r, lst in self.entries.items():
            if "-" in r:
                continue
            for p, s in lst:
                if len(p) != 1 or s > UNRANKED:
                    continue
                w = words.get(p, {})
                total = sum(w.values())
                if total <= 0 or w.get(r, 0.0) / total < RARE_SHARE:
                    out.add((r, p))
        return out

    def add_after_english(self, lines):
        """Lines of after_english.txt: "word<TAB>reading<TAB>character", # a comment; whatever is broken is left out."""
        for line in lines:
            parts = line.rstrip("\r\n").split("\t")
            if line.startswith("#") or len(parts) != 3 or not all(parts) or len(parts[2]) != 1:
                continue
            self.after_english[(parts[0].lower(), parts[1])] = parts[2]

    def add_names(self, lines):
        """Lines of names.txt: "reading<TAB>name<TAB>score", a character's with "<TAB>written" too - its Han
        characters as name, written with · between the parts of a foreign name (and letters: 蒙其·D·魯夫), | between
        a Japanese family and given name. A name written with letters is no candidate (they are not typed as
        its reading); one part or more of 2+ characters typed leads to the rest (name_starts)."""
        for line in lines:
            cols = line.rstrip("\n").split("\t")
            reading, name, score = cols[0], cols[1], float(cols[2])
            written = cols[3] if len(cols) > 3 else name
            lst = self.names.setdefault(reading, [])
            letters = any(c.isascii() and c.isalpha() for c in written)  # (蒙其·D·魯夫: | is no letter)
            if not letters and all(p != name for p, _ in lst):
                lst.append((name, score))
            if "·" in written and not letters:
                self.name_written.setdefault(name, written.replace("|", ""))
            self._name_rows.append((reading, written))
            self._name_prefix = None
            parts = re.split(r"([·|])", written)  # parts and the marks between them
            if len(parts) < 3:
                continue
            syls = reading.split("-")
            shown = written.replace("|", "")
            units = _name_units(syls, written)
            done, typed = 0, ""
            for k in range(0, len(parts) - 2, 2):  # the first k/2 + 1 parts typed
                part = parts[k]
                if not _is_han(part):
                    break
                done += len(part)
                typed += part
                if len(typed) < 2:
                    continue
                key = "-".join(syls[:done])
                starts = self._name_starts.setdefault(key, [])
                if all(w != shown for _, w, _ in starts):
                    starts.append((typed, shown, units))

    def name_starts(self, readings):
        """[(the first parts of a name as typed, the name as written, its units)] for these readings being a
        name's first parts (#14): units of the whole name as 自訂詞彙's (("zh", reading, character), ("k", letters))
        and ("lit", "·"). In names.txt's order."""
        return self._name_starts.get("-".join(readings), [])

    def name_prefixes(self, readings, limit):
        """[(the name's first characters, the name as written, its units)] of the names (people's and
        characters') whose first 2+ characters read as these, at most `limit`, names.txt's order: for the
        candidate list (我愛 -> 我愛羅; the user's call 2026-11-13 - any start, not only a whole part as for Tab)."""
        if len(readings) < 2:
            return []
        if self._name_prefix is None:  # built on first use: a list opened at a name's start
            self._name_prefix = {}
            for row, (reading, written) in enumerate(self._name_rows):
                syls = reading.split("-")
                han = sum(1 for ch in written if _is_han(ch))
                for k in range(2, min(han, len(syls))):
                    self._name_prefix.setdefault("-".join(syls[:k]), []).append((row, k))
        out, seen = [], set()
        for row, k in self._name_prefix.get("-".join(readings), ()):
            reading, written = self._name_rows[row]
            shown = written.replace("|", "")
            if shown in seen:
                continue
            seen.add(shown)
            units = _name_units(reading.split("-"), written)
            out.append(("".join(u[2] for u in units if u[0] == "zh")[:k], shown, units))
            if len(out) >= limit:
                break
        return out

    def lookup(self, readings):
        return self.entries.get("-".join(readings), [])

    def sandhi_lookup(self, readings):
        """[(phrase, score)] the dictionary has under these readings with 不 typed ㄅㄨˋ or 一 typed ㄧ in its changed
        tone (不對 ㄅㄨˊ ㄉㄨㄟˋ for ㄅㄨˋ ㄉㄨㄟˋ; 一年一度 ㄧˋ ㄋㄧㄢˊ ㄧˊ ㄉㄨˋ: SANDHI_MAX positions at once). Words of 2+
        syllables; one position changed first, then two, positions and tones in order."""
        at = [i for i, r in enumerate(readings) if r in SANDHI]
        if len(readings) < 2 or not at:
            return []
        out = []
        for n in range(1, min(SANDHI_MAX, len(at)) + 1):
            for pos in itertools.combinations(at, n):
                for tones in itertools.product(*(SANDHI[readings[i]][0] for i in pos)):
                    alt = list(readings)
                    for i, t in zip(pos, tones):
                        alt[i] = t
                    out += [(p, s) for p, s in self.lookup(alt)
                            if len(p) == len(readings) and all(p[i] == SANDHI[readings[i]][1] for i in pos)]
        return out

    def has(self, readings, phrase):
        """phrase is the dictionary's for these readings (不 / 一 typed in their own tone too: sandhi_lookup)."""
        return any(p == phrase for p, _ in self.lookup(readings)) or \
            (("不" in phrase or "一" in phrase) and any(p == phrase for p, _ in self.sandhi_lookup(readings)))

    def variant_share(self, a, b):
        """Of the dictionary's words of two characters or more with a, the share also written with b in its place
        (same syllables): 你 -> 妳 0.31, 業 -> 頁 0.0 (#47). The words with each character are listed once, on first
        use (a pair is worked out from a's alone, while typing), and each pair once."""
        key = (a, b)
        if key not in self._variant_shares:
            if self._with_char is None:
                self._with_char = {}
                for reading, lst in self.entries.items():
                    for p in dict.fromkeys(p for p, _ in lst):
                        if len(p) >= 2:
                            for ch in dict.fromkeys(p):
                                self._with_char.setdefault(ch, []).append((reading, p))
            words = self._with_char.get(a, ())
            n = sum(1 for reading, p in words if any(q == p.replace(a, b) for q, _ in self.entries[reading]))
            self._variant_shares[key] = n / len(words) if words else 0.0
        return self._variant_shares[key]

    def reads_with_other_tones(self, readings, phrase):
        """The dictionary has phrase under readings that differ from these only in tones (下載 is
        ㄒㄧㄚˋ ㄗㄞˇ there; 教育部 reads ㄒㄧㄚˋ ㄗㄞˋ), and each character of it has its syllable here
        (載 is a ㄗㄞˋ too). Words of 2+ syllables only."""
        if len(readings) < 2 or len(phrase) != len(readings):
            return False
        if not any(p == phrase for r in self._other_tones(readings) for p, _ in self.entries[r]):
            return False
        return all(self.has([syl], ch) for ch, syl in zip(phrase, readings))

    def other_tone_shares(self, readings):
        """A word the dictionary reads as these syllables with other tones (as reads_with_other_tones looks) with a
        character whose syllable here is a reading #106 shares (shared_readings): 多汁, ㄉㄨㄛ-ㄓ, for ㄉㄨㄛˊ ㄓ - 多 typed
        ㄉㄨㄛˊ is rare. A pick then looks for its other-tone words in a guess without the share (Composer._keep_before)."""
        if len(readings) < 2 or not self.shared_readings:
            return False
        return any(len(p) == len(readings) and any((syl, ch) in self.shared_readings for ch, syl in zip(p, readings))
                   for r in self._other_tones(readings) for p, _ in self.entries[r])

    def other_tones_words(self, readings):
        """[(reading key, word)] the dictionary reads as these syllables with the tone of one of them
        other (教育部 against the dictionary: (ㄆㄧˇ-ㄆㄟˋ, 匹配) for ㄆㄧ ㄆㄟˋ; not 比分 ㄅㄧˇ ㄈㄣ for
        ㄅㄧˋ ㄈㄣˋ, a slip of 部分), each character with its syllable here (reads_with_other_tones)."""
        if len(readings) < 2:
            return []
        out = []
        for r in self._other_tones(readings):
            if sum(a != b for a, b in zip(r.split("-"), readings)) != 1:
                continue
            out += [(r, p) for p, _ in self.entries[r]
                    if len(p) == len(readings) and all(self.has([syl], ch) for ch, syl in zip(p, readings))]
        return out

    def has_other_tones_word(self, readings, at):
        """Some word reads as these syllables with the tone of another one than `at` other (匹配 for
        ㄆㄧ ㄆㄟˋ at 1). 注音自動校正 leaves syllable `at` alone then."""
        return any(r.split("-")[at] == readings[at] for r, _ in self.other_tones_words(readings))

    def _other_tones(self, readings):
        """The reading keys of the dictionary that differ from these only in tones."""
        if self._by_toneless is None:  # built on first use
            self._by_toneless = {}
            for reading in self.entries:
                if "-" in reading:
                    self._by_toneless.setdefault(_toneless(reading), []).append(reading)
        key = "-".join(readings)
        return [r for r in self._by_toneless.get(_toneless(key), ()) if r != key]

    def completions(self, readings, min_score=-6.5):
        """Longer phrases whose readings start with `readings`:
        ㄕㄣˊ -> 神奇, 神經... Returns [(readings, phrase, score)], most common first. 不 / 一 typed in their own tone
        lead to the words the dictionary writes with the changed one too (ㄅㄨˋ -> 不是 ㄅㄨˊ ㄕˋ: SANDHI)."""
        if not readings:
            return []
        if self._by_start is None:  # built on first use: most users type a while first
            self._by_start = {}
            for reading, lst in self.entries.items():
                syls = tuple(reading.split("-"))
                if len(syls) >= 2:
                    typed = SANDHI_TYPED.get(syls[0])
                    for p, s in lst:
                        if s >= min_score:
                            self._by_start.setdefault(syls[0], []).append((s, syls, p))
                            if typed and p[0] == SANDHI[typed][1]:
                                self._by_start.setdefault(typed, []).append((s, syls, p))
            for lst in self._by_start.values():
                lst.sort(key=lambda x: -x[0])
        n = len(readings)
        return [(syls, p, s) for s, syls, p in self._by_start.get(readings[0], ())
                if len(syls) > n and all(a == b or (k < len(p) and is_sandhi(a, b, p[k]))
                                         for k, (a, b) in enumerate(zip(readings, syls)))]


def load_english(path=None):
    """{word: rank}, most common first. english_tech.txt adds computer words
    (cmd, git, json...) the everyday list lacks, ranked after it."""
    words = {}
    for name in ([path] if path else ["english.txt", "english_tech.txt"]):
        with open(os.path.join(DATA_DIR, name) if not path else name, encoding="utf-8") as f:
            for w in f:
                w = w.strip()
                if w and w not in words:
                    words[w] = len(words)
    return words


_COMPLETION = None


def load_completion():
    """data/english_complete.txt (#40): more English words Tab completion may offer, most common first ([] without the
    file) - read once. Only completion uses them: Chinese against English stays with english.txt."""
    global _COMPLETION
    if _COMPLETION is None:
        try:
            with open(os.path.join(DATA_DIR, "english_complete.txt"), encoding="utf-8") as f:
                _COMPLETION = [w for w in (line.strip() for line in f) if w]
        except OSError:
            _COMPLETION = []
    return _COMPLETION


def completion_index(everyday, extra):
    """{first 3 letters: [words]} in Tab completion's order - the everyday list's (english.txt, english_tech.txt) first,
    then the extra words it lacks - each 5 letters at least (3 typed, 2 more offered): the first word of a prefix's list
    that starts with what is typed is what a scan of the whole order finds, without scanning 80,000 words a key."""
    index, seen = {}, set()
    for w in list(everyday) + list(extra):
        if len(w) >= 5 and w not in seen:
            seen.add(w)
            index.setdefault(w[:3], []).append(w)
    return index


ZHUYIN_TEXT = "~"  # phrases["~ㄅㄨㄚ"]: 注音文 picked (its keys spell no syllable), counted


def _alnum(ch):
    return ch.isascii() and ch.isalnum()


def is_custom_english(word):
    """An English word for 自訂詞彙: a letter first, letters and digits, - or ' between them (Kazuma, e-sports,
    rock'n'roll, iPhone15), at most 32."""
    return 0 < len(word) <= 32 and word[0].isascii() and word[0].isalpha() and _alnum(word[-1]) and \
        all(_alnum(ch) or ch in "-'" for ch in word) and \
        all(_alnum(word[i - 1]) and _alnum(word[i + 1]) for i, ch in enumerate(word) if ch in "-'")


def custom_zhuyin_word(word):
    """#104: a word of 自訂詞彙 of Chinese characters (1 to MAX_PHRASE_LEN) followed by 注音文 of 1 to 4 symbols (好ㄉ, 很好ㄉ,
    好ㄅㄨㄚ: the user 2026-11-29): (characters, symbols), else None. Its 注音 is of the characters alone."""
    han = 0
    while han < len(word) and _is_han(word[han]):
        han += 1
    syms = word[han:]
    if not 0 < han <= MAX_PHRASE_LEN or not 0 < len(syms) <= 4 or not all("\u3105" <= ch <= "\u3129" for ch in syms):
        return None
    return word[:han], syms


def syllable_shape_ok(syl):
    """A 注音 syllable's shape (findings #354): an initial, a medial and a final, each at most once and in that order, with
    its tone mark; an initial alone only ㄓ to ㄙ (知 吃 詩 日 資 雌 思). ㄊㄚㄚ (two finals) or ㄊ alone is none."""
    s = "".join(ch for ch in syl if ch not in TONE_MARKS)
    k = 0
    initial = k < len(s) and "\u3105" <= s[k] <= "\u3119"
    k += initial
    medial = k < len(s) and "\u3127" <= s[k] <= "\u3129"
    k += medial
    final = k < len(s) and "\u311a" <= s[k] <= "\u3126"
    k += final
    return k == len(s) > 0 and (medial or final or "\u3113" <= s[0] <= "\u3119")


def custom_han_reading(word, reading):
    """#104 (the user 2026-11-29): the 注音 of a word's Chinese characters, written for the whole word - its English,
    digits, spaces and 注音文 as they are where they stand (AMI新功能: AMIㄒㄧㄣ ㄍㄨㄥ ㄋㄥˊ, 好ㄉ: ㄏㄠˇㄉ) - or for its Chinese
    characters alone, as before (then as it is): those parts taken out, each run of Chinese characters' 注音 joined by
    spaces. As the settings page's hanReading: each run the shortest that lets the rest match, spaces around free. Only
    注音 symbols, as many syllables as the word has Chinese characters: the characters alone, as written (findings #348:
    他ㄚ written ㄊㄚ; 自動填入注音 puts a space after a first-tone syllable before 注音文 - ㄊㄚ ㄚ, the user 2026-11-29)."""
    key = reading_key(reading)
    if key and len(key.split("-")) == sum(1 for ch in word if _is_han(ch)) and \
            all("\u3105" <= ch <= "\u3129" or ch in TONE_MARKS or ch in "ˉ-" or ch.isspace() for ch in reading) and \
            all(syllable_shape_ok(s) for s in key.split("-")):  # (ㄊㄚㄚ for 他ㄚ: the whole word, findings #354)
        return reading
    parts = []
    for ch in word:
        han = _is_han(ch)
        if parts and parts[-1][0] == han:
            parts[-1][1] += ch
        else:
            parts.append([han, ch])
    groups = []

    def match(i, r):
        if i == len(parts):
            return reading[r:].strip() == ""
        han, text = parts[i]
        if han:
            for end in range(r + 1, len(reading) + 1):
                groups.append(reading[r:end])
                if match(i + 1, end):
                    return True
                groups.pop()
            return False
        lit = text.strip()
        while r < len(reading) and reading[r].isspace():
            r += 1
        return reading.startswith(lit, r) and match(i + 1, r + len(lit))
    return " ".join(g.strip() for g in groups) if match(0, 0) else reading


def is_custom_mixed(word):
    """A word of 自訂詞彙 mixing Chinese with English letters or digits (PQC技法的ABC功能, iPhone15手機, PQC 功能):
    Chinese characters, letters, digits, single spaces (not first or last), - or ' between letters or digits;
    at least one Chinese character and one letter or digit; at most 32 characters, MAX_PHRASE_LEN Chinese."""
    if not 0 < len(word) <= 32 or word[0] == " " or word[-1] == " " or "  " in word:
        return False
    han = sum(1 for ch in word if _is_han(ch))
    if not 0 < han <= MAX_PHRASE_LEN or not any(_alnum(ch) for ch in word):
        return False
    for i, ch in enumerate(word):
        if ch in "-'":
            if not (0 < i < len(word) - 1 and _alnum(word[i - 1]) and _alnum(word[i + 1])):
                return False
        elif not (_alnum(ch) or ch == " " or _is_han(ch)):
            return False
    return True


def is_zhuyin_text(text):
    """Zhuyin symbols (and tone marks), at least one symbol: ㄅㄨㄚ, ㄏㄏ, ㄍㄢˋ."""
    return bool(text) and all("\u3105" <= ch <= "\u312f" or ch in "ˊˇˋ˙" for ch in text) and \
        any("\u3105" <= ch <= "\u312f" for ch in text)


def is_email(word):
    """A remembered e-mail address (else an English word)."""
    return "@" in word


def is_url(word):
    """A URL: never remembered."""
    return "://" in word or word.lower().startswith("www.")


def is_one_key(raw):
    """One letter or digit key, with or without a space (t, a, 5): never learned as English
    (t is 吃 too, 5 is ㄓ)."""
    raw = raw.rstrip(" ")
    return len(raw) == 1 and raw.isascii() and raw.isalnum()


FORGET_DAYS = 20     # a pick unused this many days counts half as much
KEEP_PHRASES = 2000  # learned phrases kept (the most used); the rest are dropped
KEEP_EMAILS = 2000   # remembered e-mail addresses kept (the most recently used); they never fade
KEEP_ENGLISH_WORDS = 2000  # remembered English words kept
WORD_MIN_USES = 2    # an English word is offered once typed this many times (an e-mail: once)
COMPLETION_START_KEYS = 4  # the start of what Tab would complete, this long, reads as English (#54: a063, not 蠻3; a06
                           # alone stays 蠻)
KEEP_CORRECTIONS = 2000  # key strings 注音自動校正 remembers
CORRECTION_MIN_USES = 2  # a choice there counts once picked this many times
JA_READING = re.compile("[\u3041-\u3096\u30fc]+")  # 日文自訂詞彙's reading: hiragana, ー (#36 plan 7)
KEYS_SECTION = "standard"  # keys.json keeps them under the keyboard's name
AS_ENGLISH = "en"  # 代碼記憶's choice: the keys are English (mp3), not the zhuyin they spell
# keys.json: English keys, this, then the keys of the syllable right after them (CP→56: CP值 picked from the bar, #42).
# No key types it, so a version before, which looks up the keys of a syllable only, never finds one (a space would do:
# CP 56 is five keys, a syllable's length) and keeps it when it writes the file.
SPLIT_MARK = "→"


def split_keys(english, keys):
    """The keys.json key of a syllable typed right after English (CP, 56: CP→56)."""
    return english + SPLIT_MARK + keys
REPLACE_MIN_USES = 2  # 簡體輸出 (#32): a Mainland word picked this many times for a Taiwan one comes by itself
FORGOT_FILE = "forgot.json"  # 記憶清單 (#65): {"format": 1, "applied": the last forget_list id applied}


def _drop(counts, days, key, value):
    """counts[key][value] and days[key][value] removed (an emptied key goes too); True when it was there."""
    if value not in counts.get(key, {}):
        return False
    for table in (counts, days):
        bucket = table.get(key)
        if isinstance(bucket, dict):
            bucket.pop(value, None)
            if not bucket:
                del table[key]
    return True


def _drop_word(counts, days, word):
    """counts[word] and days[word] removed; True when it was there."""
    if word not in counts:
        return False
    counts.pop(word, None)
    days.pop(word, None)
    return True

# 快速填入 until quick_fill.json is first saved (#33, as ASUS 快捷文字本 ships them; the same list in
# cpp/engine/lexicon.cpp, installer/src/Settings.cs and settings/ui/bridge.js: tests.test_engine checks them)
QUICK_FILL_SAMPLES = (
    ("sample@example.com", "email"), ("王小明", "name1"), ("John", "name2"), ("Xiaoming Wang", "name3"),
    ("0912345678", "phone"), ("A123456789", "id"), ("西元_年_月_日", "birth"), ("_市_區_路_巷_號_樓", "addr"),
    ("感謝您的幫忙", "tks"), ("(*'∀')~♥", "em1"), ("( ˙ 3 ˙ )", "em2"), ("(\"∀\")", "em3"), ("∑( ° Δ °)", "em4"),
)
_NOT_READ = object()  # (a file's modification time before the first look: then even "no file" is news)


def is_code(keys):
    """A code for 代碼記憶: letters and digits only, both, 2-16 of them (mp3, win10, rtx4090; ji3 too,
    which is why it takes two picks)."""
    return 2 <= len(keys) <= 16 and keys.isascii() and keys.isalnum() and \
        any(k.isalpha() for k in keys) and any(k.isdigit() for k in keys)
CUSTOM_BONUS = 4.0   # the user's own words (個人詞庫) come first, like a pick made 10 times
TONE_MARKS = "ˊˇˋ˙"


def reading_key(text):
    """'ㄏㄨㄚˊ ㄕㄨㄛˋ' (or with -, or ˉ for the first tone) -> 'ㄏㄨㄚˊ-ㄕㄨㄛˋ'.
    Syllables may also be written without separators when each ends in a
    tone mark: 'ㄏㄨㄚˊㄕㄨㄛˋ'."""
    text = text.replace("ˉ", " ").replace("-", " ")
    syllables = []
    for part in text.split():
        cur = ""
        for ch in part:
            cur += ch
            if ch in TONE_MARKS:
                syllables.append(cur)
                cur = ""
        if cur:
            syllables.append(cur)
    return "-".join(syllables)


def _today():
    return int(time.time() // 86400)


class CorrectionMemory:
    """校正記憶 and 代碼記憶 (keys.json next to user.json, apart so user.json keeps its format):
    what the user did with a key string. "" is "as typed" (no correction: 817 a number, xl3 老);
    a reading is "this syllable" (si3 read ㄋㄧˇ); AS_ENGLISH is "English" (mp3, not 允). A choice
    picked CORRECTION_MIN_USES times, more than every other, is what those keys do from then on.
    Counts fade like the other picks; only a pick counts as use. Read at start; with 注音自動校正
    off only AS_ENGLISH and the split ones are used. Split (split_keys, #42): English keys, SPLIT_MARK and the
    keys right after them: a reading is "this syllable right after that English" (CP→56 read ㄓˊ: CP值, not the
    number CP56), "" is "as typed".

    {"format": 1, "standard": {"picks": {keys: {choice: count}}, "used": {keys: {choice: day}}}}
    """

    def __init__(self, path=None, today=_today):
        self.path = path
        self.today = today
        self.loaded = False
        self.picks, self.used = {}, {}  # keys -> {choice: count}, keys -> {choice: day}
        self._codes = None  # (day, version) -> the codes read as English, for codes()
        self._splits = None  # (version, whether any key is a split one), for has_splits()
        self.version = 0

    def _faded(self, count, day):
        return count / 2 ** ((self.today() - day) // FORGET_DAYS) if day is not None else count

    def _load(self):
        if self.loaded:
            return
        self.loaded = True
        raw = None
        if self.path and os.path.exists(self.path):
            try:
                with open(self.path, encoding="utf-8-sig") as f:
                    raw = json.load(f)
            except (OSError, ValueError):
                raw = None
        self.picks, self.used = self._parse(raw)

    @staticmethod
    def _parse(raw):
        """(picks, used) from the file's (or a backup's) JSON; whatever is broken is left out."""
        picks, used = {}, {}
        part = raw.get(KEYS_SECTION) if isinstance(raw, dict) else None
        if not isinstance(part, dict):
            return picks, used
        their_used = part.get("used") if isinstance(part.get("used"), dict) else {}
        for keys, choices in (part.get("picks") or {}).items() if isinstance(part.get("picks"), dict) else ():
            if not isinstance(keys, str) or not keys or not isinstance(choices, dict):
                continue
            days = their_used.get(keys) if isinstance(their_used.get(keys), dict) else {}
            for choice, n in choices.items():
                if isinstance(choice, str) and isinstance(n, (int, float)) and not isinstance(n, bool) and n > 0:
                    picks.setdefault(keys, {})[choice] = n
                    day = days.get(choice)
                    if isinstance(day, int) and not isinstance(day, bool):
                        used.setdefault(keys, {})[choice] = day
        return picks, used

    def enable(self, on):
        """The setting turned on (or on at start): read the file once."""
        if on:
            self._load()

    def count(self, keys, choice):
        n = self.picks.get(keys, {}).get(choice, 0)
        return self._faded(n, self.used.get(keys, {}).get(choice)) if n else 0

    def choice(self, keys):
        """What these keys do by the user's picks: "" (as typed), a reading, or None (the rules)."""
        if not self.loaded:
            return None
        picks = self.picks.get(keys)
        if not picks:
            return None
        counts = sorted(((self.count(keys, c), c) for c in picks), reverse=True)
        best, choice = counts[0]
        if best >= self.MIN_USES and (len(counts) == 1 or best > counts[1][0]):
            return choice
        return None

    def codes(self):
        """The key strings read as English by the user's picks (代碼記憶), for the tokenizer."""
        if not self.loaded:
            return frozenset()
        key = (self.today(), self.version)
        if self._codes is None or self._codes[0] != key:
            self._codes = (key, frozenset(k for k, c in self.picks.items()
                                          if AS_ENGLISH in c and self.choice(k) == AS_ENGLISH))
        return self._codes[1]

    def has_splits(self):
        """Some key strings are split ones (split_keys, #42): the tokenizer looks them up only then (almost no one has
        any: no lookup a key - /code-review)."""
        if not self.loaded:
            return False
        if self._splits is None or self._splits[0] != self.version:
            self._splits = (self.version, any(SPLIT_MARK in k for k in self.picks))
        return self._splits[1]

    def record(self, keys, choice):
        """One pick, sent. Returns what it changed, as it was: for restore (undo)."""
        self._load()
        self.version += 1
        was = (self.picks.get(keys, {}).get(choice), self.used.get(keys, {}).get(choice))
        self.picks.setdefault(keys, {})[choice] = self.count(keys, choice) + 1
        self.used.setdefault(keys, {})[choice] = self.today()
        return [(keys, choice, was)]

    def touch(self, keys, choice):
        """Used as remembered and sent unchanged (#78): the day is today, the count as it stands now - no more, and
        nothing faded given back; under 1 (it no longer counts) or already today: nothing. Returns what it changed, as
        it was: for restore."""
        self._load()
        n = self.count(keys, choice)
        if n < 1 or self.used.get(keys, {}).get(choice) == self.today():
            return []
        self.version += 1
        was = (self.picks.get(keys, {}).get(choice), self.used.get(keys, {}).get(choice))
        self.picks.setdefault(keys, {})[choice] = n
        self.used.setdefault(keys, {})[choice] = self.today()
        return [(keys, choice, was)]

    def restore(self, changes):
        self.version += 1
        for keys, choice, (count, day) in reversed(changes):  # (a touch, then a record of the same: back in turn)
            for table, value in ((self.picks, count), (self.used, day)):
                if value is None:
                    table.get(keys, {}).pop(choice, None)
                    if keys in table and not table[keys]:
                        del table[keys]
                else:
                    table.setdefault(keys, {})[choice] = value
        self.save()

    def forget(self):
        """全部清除 (on or off)."""
        self.loaded = True
        self.picks, self.used = {}, {}
        self.version += 1
        self.save()

    def forget_choice(self, keys, choice):
        """記憶清單 (#65): one choice of these keys deleted; True when it was there (the caller saves)."""
        self._load()
        if choice not in self.picks.get(keys, {}):
            return False
        for table in (self.picks, self.used):
            bucket = table.get(keys)
            if bucket is not None:
                bucket.pop(choice, None)
                if not bucket:
                    del table[keys]
        self.version += 1
        return True

    def merge(self, raw):
        """A backup restored (on or off): the higher count and the later day of each, so the
        same backup twice adds nothing."""
        self._load()
        self.version += 1
        their_picks, their_used = self._parse(raw)
        for keys, choices in their_picks.items():
            for choice, n in choices.items():
                mine = self.picks.setdefault(keys, {})
                mine[choice] = max(mine.get(choice, 0), n)
                day = their_used.get(keys, {}).get(choice, self.today())
                days = self.used.setdefault(keys, {})
                days[choice] = max(days.get(choice, 0), day)
        self.save()

    def size(self):
        """Key strings remembered (for the backup's count)."""
        return len(self.picks)

    KEEP = KEEP_CORRECTIONS  # key strings kept
    MIN_USES = CORRECTION_MIN_USES  # (a choice counts once picked this many times; 選字學習: once)

    def _prune(self):
        """The KEEP key strings most counted - among equal counts the most recently used (findings #194: a new one,
        once, was dropped at its own save while older ones of one count filled the memory) - and of each the choices
        still counting."""
        entries = []
        for keys, choices in self.picks.items():
            best = max((self.count(keys, c) for c in choices), default=0)
            last = max((d for d in self.used.get(keys, {}).values()), default=0)
            entries.append((best, last, keys))
        keep = {keys for best, _, keys in sorted(entries, reverse=True)[:self.KEEP] if best >= 1}
        for keys in list(self.picks):
            if keys not in keep:
                self.picks.pop(keys, None)
                self.used.pop(keys, None)
                continue
            for c in [c for c in self.picks[keys] if self.count(keys, c) < 1]:
                self.picks[keys].pop(c, None)
                self.used.get(keys, {}).pop(c, None)

    def save(self):
        if not self.path:
            return
        self._prune()
        out = {"format": 1, KEYS_SECTION: {"picks": self.picks, "used": self.used}}
        os.makedirs(os.path.dirname(self.path), exist_ok=True)
        tmp = self.path + ".tmp"
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump(out, f, ensure_ascii=False)
        os.replace(tmp, self.path)


class PunctMemory(CorrectionMemory):
    """標點記憶 (#83, the user 2026-11-26): a mark swapped from its row (#53) and sent - keys the mark as typed (an
    opening bracket for a pair: its closing one follows), a choice the mark it became; one picked CORRECTION_MIN_USES
    times, more than every other, is what that mark's key types from then on (the mark itself picked back counts for
    the default). Fading and the renewal of a mark used as remembered as the other memories (#78). punct.json next to
    user.json, a file of its own (keys.json's save writes its own part only: an older version would drop another).

    {"format": 1, "picks": {mark: {choice: count}}, "used": {mark: {choice: day}}}
    """

    @staticmethod
    def _parse(raw):
        return CorrectionMemory._parse({KEYS_SECTION: raw} if isinstance(raw, dict) else None)

    def choice(self, keys):
        self._load()
        return super().choice(keys)

    def save(self):
        if not self.path:
            return
        self._prune()
        out = {"format": 1, "picks": self.picks, "used": self.used}
        os.makedirs(os.path.dirname(self.path), exist_ok=True)
        tmp = self.path + ".tmp"
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump(out, f, ensure_ascii=False)
        os.replace(tmp, self.path)


class JaPickMemory(PunctMemory):
    """日文選字學習 (#36 plan 7, the user 2026-11-26: 「選一次就記」): a word written another way by ↓ and sent - keys its
    reading, the choice how it was written; the last way picked is the one (picked back, the earlier goes), in effect
    from one send. Fading and the renewal of one used as remembered as the other memories (#78). ja_picks.json next to
    user.json, a file of its own, in PunctMemory's layout."""

    KEEP = 5000
    MIN_USES = 1

    def learn(self, reading, surface):
        """A pick sent: from now on this reading is written so (the other ways it was written go) - or, already so,
        used (#78: renewed). Returns what changed, for restore."""
        self._load()
        if self.choice(reading) == surface:
            return self.touch(reading, surface)
        changes = []
        for other in [c for c in self.picks.get(reading, {}) if c != surface]:
            changes.append((reading, other, (self.picks[reading].get(other), self.used.get(reading, {}).get(other))))
            self.picks[reading].pop(other, None)
            self.used.get(reading, {}).pop(other, None)
        return changes + self.record(reading, surface)

    def merge(self, raw):
        """A backup restored, the rule kept (findings #210): of each reading one way of writing, the one picked last -
        the backup's when its day is later than every one here, else what is here; the same way as here: the higher
        count and the later day, as every memory (the same backup twice adds nothing). cpp CorrectionMemory::merge with
        last_wins the same."""
        self._load()
        self.version += 1
        their_picks, their_used = self._parse(raw)
        for keys, choices in their_picks.items():
            if not choices:
                continue
            days = their_used.get(keys, {})
            theirs = max(choices, key=lambda c: (days.get(c, self.today()), choices[c], c))
            n, day = choices[theirs], days.get(theirs, self.today())
            mine = self.picks.get(keys) or {}
            if mine and theirs not in mine:
                if day <= max(self.used.get(keys, {}).values(), default=0):
                    continue
                self.picks[keys], self.used[keys] = {}, {}
            self.picks.setdefault(keys, {})[theirs] = max(self.picks.get(keys, {}).get(theirs, 0), n)
            used = self.used.setdefault(keys, {})
            used[theirs] = max(used.get(theirs, 0), day)
        self.save()


class JaPhraseMemory(PunctMemory):
    """The phrases the user sends (plan 6, the user 2026-11-26: 「記住常打的搭配」): keys are readings, choices what was
    written; one sent CORRECTION_MIN_USES times, more than every other way of writing that reading, is predicted first.
    Fading and the renewal of one used as remembered as the other memories (#78). ja_phrases.json next to user.json, a
    file of its own, in PunctMemory's layout: {"format": 1, "picks": {reading: {surface: count}}, "used": {...}}."""

    KEEP = 5000  # (every 文節 sent is one: more than keys.json's, findings #194)

    def learn(self, reading, surface):
        """A phrase sent: one more send of it - or, in effect already and sent so, used (#78: renewed, not counted
        up, findings #195). Returns what changed, for restore."""
        if self.choice(reading) == surface:
            return self.touch(reading, surface)
        return self.record(reading, surface)

    def starting(self, prefix):
        """[(surface, reading, faded count)] of the phrases in effect whose reading starts with prefix and is longer,
        most counted first, then reading."""
        self._load()
        out = []
        from .ja_predict import phrase_ok
        for reading in self.picks:
            if reading.startswith(prefix) and len(reading) > len(prefix):
                surface = self.choice(reading)
                if surface is not None and phrase_ok(reading, surface):  # (findings #199: not a broken file's)
                    out.append((surface, reading, self.count(reading, surface)))
        out.sort(key=lambda x: (-x[2], x[1], x[0]))
        return out


class ZhFragmentMemory(PunctMemory):
    """#80 中文的補字提示記住常打的搭配 (the user 2026-11-29): the Chinese the user sends, 2-4 characters at a time - keys
    the readings ("ㄓㄠˋ-ㄐㄧㄢˋ-ㄧˋ"), choices how they were written ("照建議"); one sent MIN_USES times, more than every
    other way of writing them, is what Tab suggests ahead of the dictionary (照 then 建, 議). A character picked away
    forgets the fragments it was sent in (改了就忘). Fading and the renewal of one used as remembered as the other
    memories (#78). zh_fragments.json next to user.json, a file of its own, in PunctMemory's layout."""

    KEEP = 20000  # (a sentence of n syllables is up to 3n fragments: more than 日文's phrases)
    MIN_USES = CORRECTION_MIN_USES

    def __init__(self, path=None, today=_today):
        super().__init__(path, today)
        self._by_first = (None, {})  # ((version, size), {first reading: [keys]}) for starting()
        self._unsaved = False  # (save_later: what a send learned, not written yet)

    def save(self):
        self._unsaved = False
        super().save()

    def save_later(self):
        """What a send learned, written by flush - after the engine replied to the key (Composer.after_reply): a whole
        file of 20,000 fragments took 54 ms in the C++ engine, not to be waited for. save() writes at once."""
        self._unsaved = True

    def flush(self):
        if self._unsaved:
            self.save()

    def learn(self, reading, surface):
        """A fragment sent: one more send of it - or, in effect already and sent so, used (#78: renewed, not counted
        up). Returns what changed, for restore."""
        if self.choice(reading) == surface:
            return self.touch(reading, surface)
        return self.record(reading, surface)

    def starting(self, readings, chars):
        """[(text, its readings, faded count)] of the fragments in effect whose readings start with these and are
        longer, written starting with chars."""
        self._load()
        stamp = (self.version, len(self.picks))
        if self._by_first[0] != stamp:
            index = {}
            for key in self.picks:
                index.setdefault(key.split("-", 1)[0], []).append(key)
            self._by_first = (stamp, index)
        out = []
        for key in self._by_first[1].get(readings[0], ()):
            syls = key.split("-")
            if len(syls) <= len(readings) or syls[:len(readings)] != list(readings):
                continue
            text = self.choice(key)
            if text is not None and len(text) == len(syls) and text.startswith(chars):
                out.append((text, syls, self.count(key, text)))
        return out


class ContextMemory(PunctMemory):
    """#98 (the user 2026-11-28: 只在前後文相同時用; 2026-11-30: E3): a spelling learned across words - 測是 picked in
    當時測｜是可以的嗎, sent: what the half learning of a word broken by a pick wrote into user.json before - kept with its
    neighbours: keys the readings and the characters around it ("ㄘㄜˋ-ㄕˋ|時可"; ^ the start, $ the end, or English, a
    digit or a mark beside it), a choice the spelling; one sent so CORRECTION_MIN_USES times (as half a word twice
    before), more than every other, is shown there again (Composer._pin_contexts); picked in CONTEXT_SPREAD different
    neighbours it is a word everywhere (user.json, Composer._learn_broken_words). Fading, the renewal of one used as
    remembered (#78) and keeping as the other memories. context.json next to user.json, a file of its own (an older
    version reads none), in PunctMemory's layout."""

    MIN_USES = CORRECTION_MIN_USES

    def places(self, readings, choice):
        """E3 (#98, the user 2026-11-30): the neighbours this spelling of these readings was picked in and is still
        remembered with (counting 1 at least) - CONTEXT_SPREAD of them make it a word everywhere."""
        self._load()
        head = readings + "|"
        return sum(1 for k in self.picks if k.startswith(head) and self.count(k, choice) >= 1)

    def has_readings(self, readings):
        """Some spelling of these readings is remembered, with any neighbours (Composer._note_contexts asks it of every
        stretch typed: the readings known kept while nothing changes)."""
        self._load()
        known = getattr(self, "_readings", None)
        stamp = (self.version, len(self.picks))  # (as ZhFragmentMemory.starting: _prune drops keys without a new
        if known is None or known[0] != stamp:   # version - findings #509; C++ has_prefix reads the live map)
            known = self._readings = (stamp, {k.split("|", 1)[0] for k in self.picks})
        return readings in known[1]


class CustomPickMemory:
    """How often each word of 自訂詞彙 was taken with Tab (custom_picks.json next to user.json, apart so a version
    before, rewriting user.json, keeps it): words that start alike are offered most taken first (#13). Counts
    fade like the other picks.

    {"format": 1, "picks": {word: count}, "used": {word: day}}
    """

    def __init__(self, path=None, today=_today):
        self.path = path
        self.today = today
        self.picks, self.used = self._parse(self._read())

    def _read(self):
        if not self.path or not os.path.exists(self.path):
            return None
        try:
            with open(self.path, encoding="utf-8-sig") as f:
                return json.load(f)
        except (OSError, ValueError):
            return None

    @staticmethod
    def _parse(raw):
        """(picks, used) from the file's (or a backup's) JSON; whatever is broken is left out."""
        picks, used = {}, {}
        if not isinstance(raw, dict) or not isinstance(raw.get("picks"), dict):
            return picks, used
        their_used = raw.get("used") if isinstance(raw.get("used"), dict) else {}
        for word, n in raw["picks"].items():
            if isinstance(word, str) and word and isinstance(n, (int, float)) and not isinstance(n, bool) and n > 0:
                picks[word] = n
                day = their_used.get(word)
                if isinstance(day, int) and not isinstance(day, bool):
                    used[word] = day
        return picks, used

    def count(self, word):
        n = self.picks.get(word, 0)
        day = self.used.get(word)
        return n / 2 ** ((self.today() - day) // FORGET_DAYS) if n and day is not None else n

    def record(self, word):
        self.picks[word] = self.count(word) + 1
        self.used[word] = self.today()
        self.save()

    def forget(self):
        """全部清除."""
        self.picks, self.used = {}, {}
        self.save()

    def merge(self, raw):
        """A backup restored: the higher count and the later day of each (the same backup twice adds nothing)."""
        their_picks, their_used = self._parse(raw)
        for word, n in their_picks.items():
            self.picks[word] = max(self.picks.get(word, 0), n)
            self.used[word] = max(self.used.get(word, 0), their_used.get(word, self.today()))
        self.save()

    def save(self):
        if not self.path:
            return
        keep = sorted(((self.count(w), w) for w in self.picks), reverse=True)[:KEEP_CORRECTIONS]
        keep = {w for n, w in keep if n >= 1}
        self.picks = {w: n for w, n in self.picks.items() if w in keep}
        self.used = {w: d for w, d in self.used.items() if w in keep}
        os.makedirs(os.path.dirname(self.path), exist_ok=True)
        tmp = self.path + ".tmp"
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump({"format": 1, "picks": self.picks, "used": self.used}, f, ensure_ascii=False)
        os.replace(tmp, self.path)


class UserModel:
    """Remembers what the user picked so the next guess is better.

    phrases: reading -> {phrase: count}
    english: raw key strings the user wanted as English rather than zhuyin (never one letter or digit)
    words: English words typed -> count, offered for Tab completion
    emails: e-mail addresses typed -> count, offered for Tab completion (URLs are not kept)
    used: the day (days since 1970) each phrase / word / e-mail was last used. A phrase's or
    word's count halves for every FORGET_DAYS it goes unused, so old picks fade away; an
    e-mail's does not.
    """

    def __init__(self, path=None, today=_today):
        self.path = path
        self.today = today
        self.phrases = {}
        self.english = set()
        self.words = {}
        self.emails = {}
        self.phrase_used = {}  # reading -> {phrase: day}
        self.word_used = {}    # word -> day
        self.email_used = {}   # e-mail -> day
        self.forgot = 0  # last Config.forget_words handled
        self.forgot_emails = 0  # last Config.forget_emails handled
        self.forgot_applied = None  # 記憶清單 (#65): the last forget_list id applied (forgot.json), read when first needed
        self.imported = 0  # last Config.import_memory handled (not kept: the file is gone once merged)
        # 個人詞庫, edited in the settings window (dictionary.json next to user.json)
        self.custom = {}       # reading key -> [phrase]
        self.custom_zhuyin = set()  # 注音文 in 個人詞庫 (ㄅㄨㄚ): offered where its keys are typed
        self.custom_zhuyin_words = {}  # (#104) 注音文 -> [(syllables, characters)] of 個人詞庫's 好ㄉ: read at once after them
        self.custom_words = []      # English words in 個人詞庫 (Kazuma), in the order given
        # its Chinese and mixed words (大谷翔平, PQC技法的ABC功能) in the order given, each with its units: ("k", key)
        # for a letter, digit, space, - or ', ("zh", reading, character) for a Chinese character (#13)
        self.custom_entries = []
        self.custom_english = set()  # ...the same, lower case
        self.shortcuts = {}    # shortcut keys (lower case) -> text
        self.chinese_shortcuts = {}  # 映射詞彙 both ways, Chinese side as shown -> the other side(s)
        self.custom_path = os.path.join(os.path.dirname(path), "dictionary.json") if path else None
        # 自訂詞彙 taken with Tab, in a file of its own (#13)
        self.custom_picks = CustomPickMemory(os.path.join(os.path.dirname(path), "custom_picks.json") if path else None,
                                             lambda: self.today())
        # 校正記憶 and 代碼記憶, in a file of their own
        self.corrections = CorrectionMemory(os.path.join(os.path.dirname(path), "keys.json") if path else None,
                                            lambda: self.today())
        # 標點記憶 (#83), in a file of its own
        self.punct = PunctMemory(os.path.join(os.path.dirname(path), "punct.json") if path else None,
                                 lambda: self.today())
        # 日文 (#36 plan 6): the phrases sent, for the prediction - in a file of its own
        self.ja_phrases = JaPhraseMemory(os.path.join(os.path.dirname(path), "ja_phrases.json") if path else None,
                                         lambda: self.today())
        # 日文 (#36 plan 7): 選字學習, and the 日文自訂詞彙 the settings tool writes - each a file of its own
        self.ja_picks = JaPickMemory(os.path.join(os.path.dirname(path), "ja_picks.json") if path else None,
                                     lambda: self.today())
        # #80: the Chinese sent, 2-4 characters at a time, for Tab - in a file of its own
        self.zh_fragments = ZhFragmentMemory(os.path.join(os.path.dirname(path), "zh_fragments.json") if path else None,
                                             lambda: self.today())
        # #98: a spelling learned across words with its neighbours - in a file of its own
        self.contexts = ContextMemory(os.path.join(os.path.dirname(path), "context.json") if path else None,
                                      lambda: self.today())
        self.ja_words_path = os.path.join(os.path.dirname(path), "ja_dictionary.json") if path else None
        self._ja_words = (None, {})
        self._custom_mtime = None
        self.reload_custom()
        # 快速填入 (#21): [(text, shortcut)] in the order given, quick_fill.json next to user.json (its own file:
        # a version before it rewriting dictionary.json would drop it)
        self.quick_fill_path = os.path.join(os.path.dirname(path), "quick_fill.json") if path else None
        self.quick_fill = []
        self._quick_fill_mtime = _NOT_READ
        self.reload_quick_fill()
        # 符號鍵盤自訂 (#69): symbols.json next to user.json (a file of its own), read again when it changes
        self.symbols_path = os.path.join(os.path.dirname(path), "symbols.json") if path else None
        self.symbols = symbols.SymbolTable()
        self._symbols_mtime = _NOT_READ
        self.reload_symbols()
        # 簡體輸出 (#32): what Simplified mode learned, in a file of its own laid over phrases / phrase_used
        # (set_simplified); replacements: a Taiwan word -> {its Mainland word: count} picked in Simplified mode
        self.simplified = False
        self.simplified_path = os.path.join(os.path.dirname(path), "user_simplified.json") if path else None
        self._simp_phrases, self._simp_used = {}, {}
        self._simp_dirty = False  # (changed in Traditional mode: saved with user.json, _drop_simplified)
        self.simp_dropped = []  # [(reading key, phrase, count, day)] _drop_simplified took: for undo (Composer)
        self.replacements, self.replacement_used = {}, {}
        self._shared = None  # (phrases, phrase_used) while Simplified mode shows the merged ones
        if self.simplified_path and os.path.exists(self.simplified_path):
            try:
                with open(self.simplified_path, encoding="utf-8") as f:
                    data = json.load(f)
                self._simp_phrases = data.get("phrases", {})
                self._simp_used = data.get("used", {}).get("phrases", {})
                self.replacements = data.get("replacements", {})
                self.replacement_used = data.get("replacements_used", {})
            except (OSError, ValueError, AttributeError):
                pass
        if path and os.path.exists(path):
            try:
                with open(path, encoding="utf-8") as f:
                    data = json.load(f)
                self.phrases = data.get("phrases", {})
                self.english = {w for w in data.get("english", [])
                                if isinstance(w, str) and not is_one_key(w)}
                self.words = data.get("words", {})
                self.emails = data.get("emails", {})
                self.forgot = data.get("forgot", 0)
                self.forgot_emails = data.get("forgot_emails", 0)
                used = data.get("used", {})
                self.phrase_used = used.get("phrases", {})
                self.word_used = used.get("words", {})
                self.email_used = used.get("emails", {})
            except (OSError, ValueError, AttributeError):
                pass

    def _faded(self, count, day):
        """count as it stands today; files from before "used" existed start fresh."""
        if day is None:
            return count
        return count / 2 ** ((self.today() - day) // FORGET_DAYS)

    def phrase_count(self, reading_key, phrase):
        count = self.phrases.get(reading_key, {}).get(phrase, 0)
        return self._faded(count, self.phrase_used.get(reading_key, {}).get(phrase)) if count else 0

    def word_count(self, word):
        count = self.words.get(word, 0)
        return self._faded(count, self.word_used.get(word)) if count else 0

    def sure_english(self):
        """English words the tokenizer takes as English when the keys are all of one (lower case):
        自訂詞彙's, and the ones sent WORD_MIN_USES times (faded), the words Tab offers (mochi + 5p
        is mochi真, not mochi5p). Built each time: tests change words directly (the C++ caches it)."""
        typed = {w.lower() for w in self.words if self.word_count(w) >= WORD_MIN_USES}
        return self.custom_english | typed if typed else self.custom_english

    def reload_symbols(self):
        """Re-read symbols.json if it changed (engine/symbols.py: no file or one breaking a rule, the built-in table).
        True when it was read again."""
        if not self.symbols_path:
            return False
        try:
            mtime = os.stat(self.symbols_path).st_mtime
        except OSError:
            mtime = None
        if mtime == self._symbols_mtime:
            return False
        self._symbols_mtime = mtime
        self.symbols = symbols.SymbolTable() if mtime is None else symbols.SymbolTable.load(self.symbols_path)
        return True

    def reload_quick_fill(self):
        """Re-read quick_fill.json if it changed: {"format": 1, "items": [["text", "shortcut"], ...]}.
        No file (never saved): QUICK_FILL_SAMPLES; a file, even empty or unreadable: what it holds."""
        if not self.quick_fill_path:
            return False
        try:
            mtime = os.stat(self.quick_fill_path).st_mtime
        except OSError:
            mtime = None
        if mtime == self._quick_fill_mtime:
            return False
        self._quick_fill_mtime = mtime
        items = list(QUICK_FILL_SAMPLES) if mtime is None else []
        if mtime is not None:
            try:
                with open(self.quick_fill_path, encoding="utf-8-sig") as f:
                    data = json.load(f)
                listed = data.get("items")
                for item in listed if isinstance(listed, list) else []:
                    if (isinstance(item, list) and len(item) == 2 and all(isinstance(x, str) for x in item)
                            and item[0]):
                        items.append((item[0], item[1]))
            except (OSError, ValueError, AttributeError):
                items = []
        self.quick_fill = items
        return True

    def ja_words(self):
        """日文自訂詞彙 (#36 plan 7): {reading: [word, ...]} from ja_dictionary.json, {"format": 1, "words": [[word,
        reading], ...]} (the settings tool's); read again when the file changed. A reading not hiragana (ー for a long
        vowel) or a word empty is left out; one reading may hold several words (the user 2026-11-26), in the file's
        order, a word given twice once."""
        if not self.ja_words_path:
            return {}
        try:
            mtime = os.stat(self.ja_words_path).st_mtime
        except OSError:
            mtime = None
        if mtime != self._ja_words[0]:
            words = {}
            try:
                with open(self.ja_words_path, encoding="utf-8-sig") as f:  # (a BOM a hand edit left, findings #211)
                    raw = json.load(f)
                items = raw.get("words") if isinstance(raw, dict) else None
                for item in items if isinstance(items, list) else []:  # ("words" not a list: none, as C++, #223)
                    if isinstance(item, list) and len(item) == 2 and all(isinstance(x, str) for x in item):
                        word, reading = item[0].strip(), item[1].strip()
                        if word and JA_READING.fullmatch(reading) and word not in words.get(reading, ()):
                            words.setdefault(reading, []).append(word)
            except (OSError, ValueError):
                words = {}
            self._ja_words = (mtime, words)
        return self._ja_words[1]

    def reload_custom(self):
        """Re-read dictionary.json if it changed. Format:
        {"words": [["華碩", "ㄏㄨㄚˊ ㄕㄨㄛˋ"], ...], "shortcuts": [["addr", "台北市..."], ...]}"""
        if not self.custom_path:
            return False
        try:
            mtime = os.stat(self.custom_path).st_mtime
        except OSError:
            mtime = None
        if mtime == self._custom_mtime:
            return False
        self._custom_mtime = mtime
        custom, shortcuts, custom_zhuyin, custom_words, custom_english = {}, {}, set(), [], set()
        custom_zhuyin_words = {}
        entries = []
        chinese = {}
        if mtime is not None:
            try:
                with open(self.custom_path, encoding="utf-8-sig") as f:  # PowerShell may add a BOM
                    data = json.load(f)
                for phrase, reading in data.get("words", []):
                    if is_custom_english(phrase) and not reading:  # (an English word has no 注音)
                        if phrase.lower() not in custom_english:
                            custom_english.add(phrase.lower())
                            custom_words.append(phrase)
                        continue
                    if is_zhuyin_text(phrase):  # (its reading, if any, is the same symbols)
                        custom_zhuyin.add(phrase)
                        continue
                    word = custom_zhuyin_word(phrase)
                    if word or is_custom_mixed(phrase):  # (#104: 注音 written for the whole word too - AMIㄒㄧㄣ ㄍㄨㄥ ㄋㄥˊ)
                        reading = custom_han_reading(phrase, reading or "")
                    key = reading_key(reading)
                    if not key:
                        continue
                    syllables = key.split("-")
                    if word:  # (#104: 好ㄉ; a version before reads a row written for the whole word with a syllable no key types)
                        if len(word[0]) == len(syllables):
                            custom_zhuyin_words.setdefault(word[1], []).append((tuple(syllables), word[0]))
                        continue
                    if is_custom_mixed(phrase):
                        # (a version before reads a row written for the whole word with a syllable no key types: not typed there)
                        if sum(1 for ch in phrase if _is_han(ch)) == len(syllables):
                            it = iter(syllables)
                            entries.append((phrase, tuple(("zh", next(it), ch) if _is_han(ch) else ("k", ch)
                                                          for ch in phrase)))
                        continue
                    if phrase and len(phrase) == len(syllables) <= MAX_PHRASE_LEN:
                        custom.setdefault(key, []).append(phrase)
                        if _is_han(phrase):
                            entries.append((phrase, tuple(("zh", r, ch) for r, ch in zip(syllables, phrase))))
                for keys, text in data.get("shortcuts", []):
                    if keys and text:
                        shortcuts[keys.lower()] = text
                        # either side in Chinese brings up the other (KFC <-> 肯德基)
                        for a, b in ((keys, text), (text, keys)):
                            if _is_han(a) and b not in chinese.setdefault(a, []):
                                chinese[a].append(b)
            except (OSError, ValueError, TypeError, AttributeError):
                pass
        self.custom, self.shortcuts, self.custom_zhuyin = custom, shortcuts, custom_zhuyin
        self.custom_zhuyin_words = custom_zhuyin_words
        self.chinese_shortcuts = chinese
        self.custom_words, self.custom_english = custom_words, custom_english
        self.custom_entries = entries
        return True

    def pick_bonus(self, reading_key, phrase):
        """The part of bonus the picks give (not the personal dictionary's)."""
        count = self.phrase_count(reading_key, phrase)
        return 0.0 if count < 1 else 3.0 + math.log10(count)

    def bonus(self, reading_key, phrase):
        return self.pick_bonus(reading_key, phrase) + (CUSTOM_BONUS if phrase in self.custom.get(reading_key, ()) else 0.0)

    def learn_phrase(self, reading_key, phrase):
        count = self.phrase_count(reading_key, phrase)
        self.phrases.setdefault(reading_key, {})[phrase] = count + 1
        self.phrase_used.setdefault(reading_key, {})[phrase] = self.today()
        self._drop_simplified(reading_key, phrase)

    def learned(self, reading_key, phrase):
        """Picked (a whole pick at least, faded or not): a word the user taught. Not a half (learn_half)."""
        return self.phrases.get(reading_key, {}).get(phrase, 0) >= 1

    def learn_half(self, reading_key, phrase):
        """Half a pick (a pair of characters, Composer._learn_pairs): a word once picked twice;
        under 1 it counts for nothing (bonus, phrase_candidates), so older versions ignore it too."""
        count = self.phrase_count(reading_key, phrase)
        self.phrases.setdefault(reading_key, {})[phrase] = count + 0.5
        self.phrase_used.setdefault(reading_key, {})[phrase] = self.today()
        self._drop_simplified(reading_key, phrase)

    def forget_phrase(self, reading_key, phrase):
        """The user corrected this phrase away (部隊 made 不對): their earlier picks of it no longer count."""
        if self.phrases.get(reading_key, {}).pop(phrase, None) is not None:
            self.phrase_used.get(reading_key, {}).pop(phrase, None)
        self._drop_simplified(reading_key, phrase)

    # ---- 簡體輸出 (#32) ------------------------------------------------------------------------------------
    def _drop_simplified(self, reading_key, phrase):
        """A pick (or a forgetting) in Traditional mode is the latest word on the phrase: Simplified mode's own
        entry for it goes, and Simplified mode reads the shared one again (review 2026-11-14 #4, the user's B)."""
        if self.simplified:
            return
        count = self._simp_phrases.get(reading_key, {}).pop(phrase, None)
        if count is not None:
            day = self._simp_used.get(reading_key, {}).pop(phrase, None)
            self.simp_dropped.append((reading_key, phrase, count, day))
            self._simp_dirty = True

    def restore_simplified(self, dropped):
        """What _drop_simplified took (simp_dropped), put back: the pick that took it was taken back."""
        for reading_key, phrase, count, day in reversed(dropped):
            self._simp_phrases.setdefault(reading_key, {})[phrase] = count
            if day is not None:
                self._simp_used.setdefault(reading_key, {})[phrase] = day
            self._simp_dirty = True

    def _prune_simplified(self):
        """Simplified mode's own memory cut as the shared one (_prune, review 2026-11-14 #5): picks faded below one
        use (a half: below a half) go, then all but the KEEP_PHRASES most used; a forgetting (count 0) goes once the
        shared memory (self.phrases, pruned) has nothing of it; Mainland words faded below one pick go. In the
        order they were in (the C++ engine's too)."""
        entries = []
        for r, bucket in self._simp_phrases.items():
            for p, count in bucket.items():
                if count and self._faded(count, self._simp_used.get(r, {}).get(p)) >= (1 if count >= 1 else 0.5):
                    entries.append((self._faded(count, self._simp_used.get(r, {}).get(p)), r, p))
        keep = {(r, p) for _, r, p in sorted(entries, reverse=True)[:KEEP_PHRASES]}
        phrases, used = {}, {}
        for r, bucket in self._simp_phrases.items():
            for p, count in bucket.items():
                if ((r, p) in keep) if count else (p in self.phrases.get(r, {})):
                    phrases.setdefault(r, {})[p] = count
                    day = self._simp_used.get(r, {}).get(p)
                    if count and day is not None:
                        used.setdefault(r, {})[p] = day
        self._simp_phrases, self._simp_used = phrases, used
        reps, reps_used = {}, {}
        for phrase, terms in self.replacements.items():
            for term, count in terms.items():
                if self.replacement_count(phrase, term) >= 1:
                    reps.setdefault(phrase, {})[term] = count
                    day = self.replacement_used.get(phrase, {}).get(term)
                    if day is not None:
                        reps_used.setdefault(phrase, {})[term] = day
        self.replacements, self.replacement_used = reps, reps_used

    def set_simplified(self, on):
        """Simplified mode: phrases / phrase_used become the shared ones with Simplified mode's laid over them
        (a count of 0 there: forgotten in Simplified mode); learning changes that copy, and what differs from the
        shared ones is Simplified mode's (_keep_simplified). Back to Traditional: the shared ones as they were."""
        on = bool(on)
        if on == self.simplified:
            return
        if on:
            self._shared = (self.phrases, self.phrase_used)
            self.phrases, self.phrase_used = self._merged()
        else:
            self._keep_simplified()
            self.phrases, self.phrase_used = self._shared
            self._shared = None
        self.simplified = on

    def _merged(self):
        shared_p, shared_u = self._shared
        phrases = {k: dict(v) for k, v in shared_p.items()}
        used = {k: dict(v) for k, v in shared_u.items()}
        for key, picks in self._simp_phrases.items():
            for phrase, count in picks.items():
                if count:
                    phrases.setdefault(key, {})[phrase] = count
                    day = self._simp_used.get(key, {}).get(phrase)
                    if day is not None:
                        used.setdefault(key, {})[phrase] = day
                else:
                    phrases.get(key, {}).pop(phrase, None)
                    used.get(key, {}).pop(phrase, None)
        return {k: v for k, v in phrases.items() if v}, used

    def _keep_simplified(self):
        """Simplified mode's own: where the merged copy differs from the shared ones (removed: a count of 0)."""
        shared_p, shared_u = self._shared
        simp_p, simp_u = {}, {}
        # (in a fixed order, the C++ engine's too: the merged copy's, then what only the shared ones have)
        for key in list(self.phrases) + [k for k in shared_p if k not in self.phrases]:
            now, was = self.phrases.get(key, {}), shared_p.get(key, {})
            for phrase in list(now) + [p for p in was if p not in now]:
                count, day = now.get(phrase, 0), self.phrase_used.get(key, {}).get(phrase)
                if count != was.get(phrase, 0) or (count and day != shared_u.get(key, {}).get(phrase)):
                    simp_p.setdefault(key, {})[phrase] = count
                    if count and day is not None:
                        simp_u.setdefault(key, {})[phrase] = day
        self._simp_phrases, self._simp_used = simp_p, simp_u

    def replacement_count(self, phrase, term):
        count = self.replacements.get(phrase, {}).get(term, 0)
        return self._faded(count, self.replacement_used.get(phrase, {}).get(term)) if count else 0

    def touch_replacement(self, phrase, term):
        """term came by itself for phrase and was sent so: its count as it stands now, from today (no fading while
        it is used, review 2026-11-14)."""
        self.replacements.setdefault(phrase, {})[term] = self.replacement_count(phrase, term)
        self.replacement_used.setdefault(phrase, {})[term] = self.today()

    def learn_replacement(self, phrase, term):
        """term (a Mainland word, Traditional characters) picked for phrase in Simplified mode."""
        self.replacements.setdefault(phrase, {})[term] = self.replacement_count(phrase, term) + 1
        self.replacement_used.setdefault(phrase, {})[term] = self.today()

    def forget_replacement(self, phrase):
        """The Taiwan word picked back: its Mainland words no longer come by themselves."""
        self.replacements.pop(phrase, None)
        self.replacement_used.pop(phrase, None)

    def default_term(self, phrase):
        """The Mainland word Simplified mode writes for phrase by itself (picked REPLACE_MIN_USES times), or None."""
        if not self.simplified:
            return None
        best = max(((self.replacement_count(phrase, t), t) for t in self.replacements.get(phrase, {})), default=None)
        return best[1] if best and best[0] >= REPLACE_MIN_USES else None

    def phrases_changed(self, before):
        """[(reading key, phrase, (count, day used) as it was)] for what differs from before, a
        (phrases, phrase_used) copy: to put back with restore_phrases, and nothing else."""
        old_p, old_u = before
        out = []
        for key in list(old_p) + [k for k in self.phrases if k not in old_p]:
            was, now = old_p.get(key, {}), self.phrases.get(key, {})
            for phrase in list(was) + [p for p in now if p not in was]:
                state = (was.get(phrase), old_u.get(key, {}).get(phrase))
                if state != (now.get(phrase), self.phrase_used.get(key, {}).get(phrase)):
                    out.append((key, phrase, state))
        return out

    def touch_phrases(self, units):
        """#78: what was sent as the memory had it is used. units: [(reading, character)] of the syllables sent, None
        between runs (a mark, English, ...); each run of them whose readings and characters are a remembered phrase -
        a character inside a longer word too (字 of 補字) - gets today's day and its count as it stands (no more,
        nothing faded given back); under 1 (it no longer counts) or already today: nothing - but a half pick still
        kept (learn_half, at a half or more today: _prune keeps it so long) is renewed too (#105: 補字 sent every day
        went on fading, so the second pick that makes it a word came too late). Returns what it changed,
        as phrases_changed does, and whether it was the shared memory's in Simplified mode: for restore_touched."""
        if not self.phrases:
            return []
        longest = max((k.count("-") + 1 for k in self.phrases), default=0)
        today = self.today()
        changed = []
        for i in range(len(units)):
            for n in range(1, longest + 1):
                run = units[i:i + n]
                if len(run) < n or None in run:
                    break
                key = "-".join(r for r, _ in run)
                phrase = "".join(ch for _, ch in run)
                if phrase not in self.phrases.get(key, ()):
                    continue
                day = self.phrase_used.get(key, {}).get(phrase)
                count = self.phrase_count(key, phrase)
                half = self.phrases[key][phrase] < 1 and count >= 0.5
                if (count < 1 and not half) or day == today:
                    continue
                shared = self._shared_entry(key, phrase)
                changed.append((key, phrase, (self.phrases[key][phrase], day), shared))
                self.phrases[key][phrase] = count
                self.phrase_used.setdefault(key, {})[phrase] = today
                if shared:  # (Simplified mode: a shared pick stays shared - findings #185)
                    self._shared[0].setdefault(key, {})[phrase] = count
                    self._shared[1].setdefault(key, {})[phrase] = today
        return changed

    def _shared_entry(self, key, phrase):
        """In Simplified mode, phrase is the shared memory's (not Simplified mode's own): a renewal goes to both views."""
        return self.simplified and phrase not in self._simp_phrases.get(key, {})

    def restore_touched(self, changed):
        """touch_phrases' changes put back (Simplified mode: in the shared memory too, as it was when renewed - not as
        _simp_phrases has it by now: a save since may count the same send's pick as Simplified mode's, findings #188)."""
        for key, phrase, (count, used), shared in changed:
            shared = shared and self.simplified
            for table, value in ((self.phrases, count), (self.phrase_used, used)) + \
                    (((self._shared[0], count), (self._shared[1], used)) if shared else ()):
                if value is None:
                    table.get(key, {}).pop(phrase, None)
                else:
                    table.setdefault(key, {})[phrase] = value

    def restore_phrases(self, changed):
        for key, phrase, (count, used) in changed:
            for table, value in ((self.phrases, count), (self.phrase_used, used)):
                if value is None:
                    table.get(key, {}).pop(phrase, None)
                else:
                    table.setdefault(key, {})[phrase] = value

    def completion_words(self):
        """What Tab completes from (words_starting): 自訂詞彙's English words, the English words sent WORD_MIN_USES times
        (faded, ASCII), the e-mail addresses."""
        return (list(self.custom_words) + [w for w in self.words if w.isascii() and self.word_count(w) >= WORD_MIN_USES] +
                [w for w, n in self.emails.items() if n >= 1])

    def is_completion_start(self, keys):
        """keys, COMPLETION_START_KEYS at least, are the start of what Tab would complete, whatever the case (#54: a063 of
        a remembered address a06...@ is English, not 蠻3; mp3t of an English word mp3tag sent twice, not 允 + t)."""
        if len(keys) < COMPLETION_START_KEYS:
            return False
        p = keys.lower()
        return any(w.lower().startswith(p) for w in self.completion_words())

    def learn_word(self, word):
        """An English word or an e-mail address sent (a URL is not remembered)."""
        if is_url(word):
            return
        if is_email(word):
            self.emails[word] = self.emails.get(word, 0) + 1
            self.email_used[word] = self.today()
            return
        self.words[word] = self.word_count(word) + 1
        self.word_used[word] = self.today()

    def forget_words(self, counter):
        """全部清除 (the settings tool bumped counter): every kind of typing memory but the e-mails."""
        if counter > self.forgot:
            simplified = self.simplified
            self.set_simplified(False)  # (the shared memory and Simplified mode's both go, #32)
            self.phrases, self.phrase_used, self.english = {}, {}, set()
            self.words, self.word_used, self.forgot = {}, {}, counter
            self._simp_phrases, self._simp_used, self.replacements, self.replacement_used = {}, {}, {}, {}
            self.save()
            if self.simplified_path and os.path.exists(self.simplified_path):
                self._save_simplified()
            self.set_simplified(simplified)
            self.corrections.forget()  # (注音自動校正's habits and 代碼記憶, the setting on or off)
            self.custom_picks.forget()
            self.punct.forget()  # (標點記憶, #83)
            self.ja_phrases.forget()  # (日文's phrases, #36 plan 6)
            self.ja_picks.forget()  # (日文選字學習, #36 plan 7)
            self.zh_fragments.forget()  # (#80: the fragments Tab suggests)
            self.contexts.forget()  # (#98: the spellings learned with their neighbours)

    def forget_emails(self, counter):
        """全部清除 with 一併清除記住的 Email ticked (the settings tool bumped counter)."""
        if counter > self.forgot_emails:
            self.emails, self.email_used, self.forgot_emails = {}, {}, counter
            self.save()

    # ---- 記憶清單 (#65): the rows deleted in the settings, and what the list shows ---------------------------------
    FORGET_KINDS = ("pick", "word", "email", "correction", "english", "simp_pick", "simp_term", "punct", "ja_pick",
                    "ja_phrase", "zh_fragment", "context")

    def _forgot_path(self):
        return os.path.join(os.path.dirname(self.path), FORGOT_FILE) if self.path else None

    def _applied(self):
        """The id of the last deletion applied (forgot.json, a file of its own: an older engine rewriting user.json
        would drop a field it does not know); 0 when there is none or it cannot be read."""
        if self.forgot_applied is None:
            self.forgot_applied = 0
            try:
                with open(self._forgot_path(), encoding="utf-8") as f:
                    n = json.load(f).get("applied")
                if isinstance(n, int) and not isinstance(n, bool):
                    self.forgot_applied = n
            except (OSError, ValueError, AttributeError, TypeError):
                pass
        return self.forgot_applied

    def forget_items(self, items):
        """config.json's forget_list: the items with an id above the last applied are removed - each kind from where
        it is kept (english: user.json's and keys.json's AS_ENGLISH alike) - once; a malformed item is skipped. True
        when something was removed."""
        if not isinstance(items, list) or not self.path:
            return False
        applied = self._applied()
        ids = [it["id"] for it in items if isinstance(it, dict) and isinstance(it.get("id"), int)
               and not isinstance(it.get("id"), bool)]
        if not ids or max(ids) <= applied:
            return False
        simplified = self.simplified
        self.set_simplified(False)  # (the shared memory itself, not the view Simplified mode lays over it)
        changed = keys_changed = simp_changed = punct_changed = ja_picks_changed = ja_phrases_changed = False
        fragments_changed = contexts_changed = False
        for it in items:
            if not (isinstance(it, dict) and isinstance(it.get("id"), int) and not isinstance(it.get("id"), bool)
                    and it["id"] > applied and it.get("kind") in self.FORGET_KINDS
                    and isinstance(it.get("key"), str) and isinstance(it.get("value"), str)):
                continue
            kind, key, value = it["kind"], it["key"], it["value"]
            if kind == "pick":
                changed |= _drop(self.phrases, self.phrase_used, key, value)
            elif kind == "word":
                changed |= _drop_word(self.words, self.word_used, key)
            elif kind == "email":
                changed |= _drop_word(self.emails, self.email_used, key)
            elif kind == "correction":
                keys_changed |= self.corrections.forget_choice(key, value)
            elif kind == "english":
                if key in self.english:
                    self.english.discard(key)
                    changed = True
                keys_changed |= self.corrections.forget_choice(key, AS_ENGLISH)
            elif kind == "simp_pick":
                simp_changed |= _drop(self._simp_phrases, self._simp_used, key, value)
            elif kind == "simp_term":
                simp_changed |= _drop(self.replacements, self.replacement_used, key, value)
            elif kind == "punct":  # (標點記憶, #83: the mark types its default again)
                punct_changed |= self.punct.forget_choice(key, value)
            elif kind == "ja_pick":  # (日文選字學習, #36 plan 7: the reading converts as the dictionary has it again)
                ja_picks_changed |= self.ja_picks.forget_choice(key, value)
            elif kind == "ja_phrase":  # (日文's phrases, #36 plan 7: no longer predicted first)
                ja_phrases_changed |= self.ja_phrases.forget_choice(key, value)
            elif kind == "zh_fragment":  # (#80: no longer suggested by Tab)
                fragments_changed |= self.zh_fragments.forget_choice(key, value)
            elif kind == "context":  # (#98: no longer shown between its neighbours)
                contexts_changed |= self.contexts.forget_choice(key, value)
        if changed:
            self.save()
        if simp_changed and self.simplified_path:
            self._save_simplified()
        if keys_changed:
            self.corrections.save()
        if punct_changed:
            self.punct.save()
        if ja_picks_changed:
            self.ja_picks.save()
        if ja_phrases_changed:
            self.ja_phrases.save()
        if fragments_changed:
            self.zh_fragments.save()
        if contexts_changed:
            self.contexts.save()
        self.set_simplified(simplified)
        self.forgot_applied = max(ids)
        try:
            with open(self._forgot_path(), "w", encoding="utf-8") as f:
                json.dump({"format": 1, "applied": self.forgot_applied}, f)
        except OSError:
            pass
        return (changed or keys_changed or simp_changed or punct_changed or ja_picks_changed or ja_phrases_changed
                or fragments_changed or contexts_changed)

    def memory_list(self, autocorrect):
        """What the memory holds that affects typing, as the settings page lists it (#65; the settings tool lists the
        same - tests/data/memory_list/expected.json): {"picks", "words", "emails", "keys", "simplified" (None without
        user_simplified.json)}, each a list of rows {kind, key, value, shown, reading, count, day, note}, newest first.
        Counts faded and rounded (at least 1; e-mails never fade); with 注音自動校正 off only the codes read as English
        and the split keys act, so the other correction rows are left out."""
        def shown_count(x):
            return max(1, int(math.floor(x + 0.5)))

        def row(kind, key, value, shown, reading, count, day, note):
            return {"kind": kind, "key": key, "value": value, "shown": shown, "reading": reading,
                    "count": None if count is None else shown_count(count), "day": day, "note": note}

        def ordered(rows):
            return sorted(rows, key=lambda r: (r["day"] is None, -(r["day"] or 0), r["shown"]))

        simplified = self.simplified
        self.set_simplified(False)
        try:
            picks = [row("pick", r, p, p, r.replace("-", " "), self.phrase_count(r, p),
                         self.phrase_used.get(r, {}).get(p), "")
                     for r, bucket in self.phrases.items() for p, n in bucket.items() if n > 0]
            words = [row("word", w, "", w, "", self.word_count(w), self.word_used.get(w), "")
                     for w in self.words if self.word_count(w) >= WORD_MIN_USES]
            emails = [row("email", w, "", w, "", n, self.email_used.get(w), "") for w, n in self.emails.items() if n > 0]
            keys, english_done = [], set()
            self.corrections.enable(True)
            for k in self.corrections.picks:
                choice = self.corrections.choice(k)
                if choice is None:
                    continue
                split = SPLIT_MARK in k
                shown = k.replace(SPLIT_MARK, " ")
                count, day = self.corrections.count(k, choice), self.corrections.used.get(k, {}).get(choice)
                if choice == AS_ENGLISH:
                    keys.append(row("english", k, "", shown, "", count, day, "照打成英文"))
                    english_done.add(k)
                    continue
                if not autocorrect and not split:
                    continue
                note = "照打，不校正" if choice == "" else \
                    f"英文後面的 {k.split(SPLIT_MARK, 1)[1]} 讀成這個音" if split else "打錯時照這個改（注音自動校正）"
                keys.append(row("correction", k, choice, shown, choice.replace("-", " "), count, day, note))
            keys += [row("english", w, "", w, "", None, None, "照打成英文") for w in self.english if w not in english_done]
            simp = None
            if self.simplified_path and os.path.exists(self.simplified_path):
                simp = [row("simp_pick", r, p, p, r.replace("-", " "), self._faded(n, self._simp_used.get(r, {}).get(p)),
                            self._simp_used.get(r, {}).get(p), "簡體選字")
                        for r, bucket in self._simp_phrases.items() for p, n in bucket.items() if n > 0]
                for w, bucket in self.replacements.items():
                    for t, n in bucket.items():
                        day = self.replacement_used.get(w, {}).get(t)
                        if self._faded(n, day) >= REPLACE_MIN_USES:
                            simp.append(row("simp_term", w, t, w, t, self._faded(n, day), day, "大陸用詞"))
                simp = ordered(simp)
        finally:
            self.set_simplified(simplified)
        punct = []  # (標點記憶, #83: the marks whose choice is in effect - the default winning is no row)
        self.punct.enable(True)
        for k in self.punct.picks:
            choice = self.punct.choice(k)
            if choice is not None and choice != k:
                punct.append(row("punct", k, choice, k, choice, self.punct.count(k, choice),
                                 self.punct.used.get(k, {}).get(choice), ""))
        ja = []  # (日文 #36 plan 7: 常打的詞組 and 選字學習 in effect - the 日文 tab)
        for memory, kind, note in ((self.ja_phrases, "ja_phrase", "常打的詞組"), (self.ja_picks, "ja_pick", "選字")):
            memory.enable(True)
            for k in memory.picks:
                choice = memory.choice(k)
                if choice is not None:
                    ja.append(row(kind, k, choice, choice, k, memory.count(k, choice),
                                  memory.used.get(k, {}).get(choice), note))
        tab = []  # (#80: the fragments Tab suggests - sent MIN_USES times; the words picked are picks' rows)
        self.zh_fragments.enable(True)
        for k in self.zh_fragments.picks:
            choice = self.zh_fragments.choice(k)
            if choice is not None:
                tab.append(row("zh_fragment", k, choice, choice, k.replace("-", " "), self.zh_fragments.count(k, choice),
                               self.zh_fragments.used.get(k, {}).get(choice), ""))
        context = []  # (#98: the spellings learned across words in effect, 前後文 - the neighbours with one ＿ a character)
        self.contexts.enable(True)
        for k in self.contexts.picks:
            choice = self.contexts.choice(k)
            readings, _, around = k.rpartition("|")
            if choice is None or not readings or len(around) != 2:
                continue
            note = ("開頭" if around[0] == "^" else around[0]) + "＿" * len(choice) + ("結尾" if around[1] == "$" else around[1])
            context.append(row("context", k, choice, choice, readings.replace("-", " "), self.contexts.count(k, choice),
                               self.contexts.used.get(k, {}).get(choice), note))
        return {"picks": ordered(picks), "words": ordered(words), "emails": ordered(emails), "keys": ordered(keys),
                "punct": ordered(punct), "ja": ordered(ja), "tab": ordered(tab), "context": ordered(context),
                "simplified": simp}

    def import_memory(self, counter):
        """The settings tool restored a backup (counter bumped): merge import-memory.json, put next
        to user.json, into what is learned here, then remove it. A pick in both keeps the higher
        count and the later day, so restoring the same backup twice adds nothing."""
        if counter <= self.imported or not self.path:
            return
        simplified = self.simplified
        self.set_simplified(False)  # (merged into the shared memory, #32)
        try:
            self._import_memory(counter)
        finally:
            self.set_simplified(simplified)

    def _import_memory(self, counter):
        self.imported = counter
        path = os.path.join(os.path.dirname(self.path), "import-memory.json")
        try:
            with open(path, encoding="utf-8-sig") as f:
                data = json.load(f)
        except (OSError, ValueError):
            return
        try:
            os.remove(path)
        except OSError:
            pass
        if not isinstance(data, dict):
            return
        today = self.today()
        used = data.get("used") if isinstance(data.get("used"), dict) else {}
        their_used = used.get("phrases") if isinstance(used.get("phrases"), dict) else {}
        for r, bucket in (data.get("phrases") or {}).items():
            if not isinstance(bucket, dict):
                continue
            for p, n in bucket.items():
                if not isinstance(n, (int, float)) or isinstance(n, bool):
                    continue
                mine = self.phrases.setdefault(r, {})
                mine[p] = max(mine.get(p, 0), n)
                day = (their_used.get(r) or {}).get(p) if isinstance(their_used.get(r), dict) else None
                days = self.phrase_used.setdefault(r, {})
                days[p] = max(days.get(p, 0), day if isinstance(day, int) else today)
        for w in data.get("english") or []:
            if isinstance(w, str) and not is_one_key(w):
                self.english.add(w)
        for name, counts, days in (("words", self.words, self.word_used), ("emails", self.emails, self.email_used)):
            theirs = used.get(name) if isinstance(used.get(name), dict) else {}
            for w, n in (data.get(name) or {}).items():
                if not isinstance(n, (int, float)) or isinstance(n, bool):
                    continue
                counts[w] = max(counts.get(w, 0), n)
                day = theirs.get(w)
                days[w] = max(days.get(w, 0), day if isinstance(day, int) else today)
        self.save()
        if "keys" in data:  # 校正記憶 / 代碼記憶: their own file, the setting on or off
            self.corrections.merge(data["keys"])
        if "custom_picks" in data:  # 自訂詞彙 taken with Tab: its own file
            self.custom_picks.merge(data["custom_picks"])
        if "punct" in data:  # 標點記憶 (#83): its own file
            self.punct.merge(data["punct"])
        if "ja_phrases" in data:  # 日文's phrases (#36 plan 6): its own file
            self.ja_phrases.merge(data["ja_phrases"])
        if "ja_picks" in data:  # 日文選字學習 (#36 plan 7): its own file
            self.ja_picks.merge(data["ja_picks"])
        if "zh_fragments" in data:  # #80: the fragments Tab suggests, its own file
            self.zh_fragments.merge(data["zh_fragments"])
        if "context" in data:  # #98: the spellings learned with their neighbours, its own file
            self.contexts.merge(data["context"])
        simp = data.get("simplified")
        if isinstance(simp, dict):  # 簡體輸出's own memory (#32): the higher count and the later day, as above
            simp_used = simp.get("used") if isinstance(simp.get("used"), dict) else {}
            for counts, days, theirs, their_days in (
                    (self._simp_phrases, self._simp_used, simp.get("phrases"), simp_used.get("phrases")),
                    (self.replacements, self.replacement_used, simp.get("replacements"), simp.get("replacements_used"))):
                their_days = their_days if isinstance(their_days, dict) else {}
                for k, bucket in (theirs if isinstance(theirs, dict) else {}).items():
                    if not isinstance(bucket, dict):
                        continue
                    for p, n in bucket.items():
                        if not isinstance(n, (int, float)) or isinstance(n, bool):
                            continue
                        mine = counts.setdefault(k, {})
                        mine[p] = max(mine.get(p, 0), n)
                        day = (their_days.get(k) or {}).get(p) if isinstance(their_days.get(k), dict) else None
                        if mine[p]:
                            dd = days.setdefault(k, {})
                            dd[p] = max(dd.get(p, 0), day if isinstance(day, int) else today)
            self._save_simplified()

    def words_starting(self, prefix, limit=3):
        """Remembered words starting with prefix (case-insensitive), most used first."""
        p = prefix.lower()
        # 自訂詞彙's English words first, from the first time
        mine = [w for w in self.custom_words if w.lower().startswith(p) and len(w) > len(prefix)]
        # English words typed WORD_MIN_USES times (faded), e-mails typed once (never faded)
        # (ASCII only: what Tab writes from here goes into the keys typed)
        hits = [(self.word_count(w), w) for w in self.words
                if w.isascii() and w.lower().startswith(p) and len(w) > len(prefix)]
        hits = [h for h in hits if h[0] >= WORD_MIN_USES]
        emails = [(n, w) for w, n in self.emails.items() if w.lower().startswith(p) and len(w) > len(prefix) and n >= 1]
        # (#54, the user 2026-11-17: the addresses that start as typed, case and all, first - an address remembered in
        # another case only when none does; each one its own, as typed when sent)
        hits += [h for h in emails if h[1].startswith(prefix)] or emails
        hits.sort(key=lambda h: -h[0])
        mine += [w for _, w in hits if w.lower() not in self.custom_english]
        return mine[:limit]

    def learn_english(self, raw, wanted):
        if wanted:
            if not is_one_key(raw):
                self.english.add(raw)
        else:
            self.english.discard(raw)

    def _prune(self):
        """Drop picks that faded below one use (a half pick, learn_half: below a half, so it lasts
        FORGET_DAYS), then keep only the most used. Counts are stored as they were on the day last
        used, so they are kept as is; only the choice of what to keep looks at today's faded count."""
        today = self.today()
        entries = [(self.phrase_count(r, p), r, p) for r, bucket in self.phrases.items() for p in bucket]
        entries = sorted((e for e in entries if e[0] >= (1 if self.phrases[e[1]][e[2]] >= 1 else 0.5)),
                         reverse=True)[:KEEP_PHRASES]
        phrases, used = {}, {}
        for _, r, p in entries:
            phrases.setdefault(r, {})[p] = self.phrases[r][p]
            used.setdefault(r, {})[p] = self.phrase_used.get(r, {}).get(p, today)
        self.phrases, self.phrase_used = phrases, used
        # as often used: the most recently used first (a new word is not pushed out by older ones)
        words = sorted(((self.word_count(w), self.word_used.get(w, today), w) for w in self.words), reverse=True)
        keep = [w for count, _, w in words if count >= 1][:KEEP_ENGLISH_WORDS]
        self.words = {w: self.words[w] for w in keep}
        self.word_used = {w: self.word_used.get(w, today) for w in keep}
        # e-mails never fade: past KEEP_EMAILS, the longest unused go
        emails = sorted(((self.email_used.get(w, today), self.emails[w], w) for w in self.emails), reverse=True)
        keep = [w for _, count, w in emails if count >= 1][:KEEP_EMAILS]
        self.emails = {w: self.emails[w] for w in keep}
        self.email_used = {w: self.email_used.get(w, today) for w in keep}

    def save(self):
        if not self.path:
            return
        merged = None
        if self.simplified:  # (user.json gets the shared phrases; Simplified mode's go to their own file)
            self._keep_simplified()
            merged = (self.phrases, self.phrase_used)
            self.phrases, self.phrase_used = self._shared
        self._prune()
        self._prune_simplified()
        os.makedirs(os.path.dirname(self.path), exist_ok=True)
        tmp = self.path + ".tmp"
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump({"phrases": self.phrases, "english": sorted(w for w in self.english if not is_one_key(w)),
                       "words": self.words, "emails": self.emails,
                       "forgot": self.forgot, "forgot_emails": self.forgot_emails,
                       "used": {"phrases": self.phrase_used, "words": self.word_used, "emails": self.email_used}},
                      f, ensure_ascii=False)
        os.replace(tmp, self.path)
        if merged is not None:
            self._shared = (self.phrases, self.phrase_used)  # (pruned: the merged copy made again over them)
            self.phrases, self.phrase_used = self._merged()
        if merged is not None or self._simp_dirty:
            self._save_simplified()

    def _save_simplified(self):
        if not self.simplified_path:
            return
        self._simp_dirty = False
        tmp = self.simplified_path + ".tmp"
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump({"format": 1, "phrases": self._simp_phrases, "used": {"phrases": self._simp_used},
                       "replacements": self.replacements, "replacements_used": self.replacement_used},
                      f, ensure_ascii=False)
        os.replace(tmp, self.simplified_path)
