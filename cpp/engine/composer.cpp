#include "composer.h"

#include "ja_user.h"

#include "candlayout.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <array>
#include <functional>
#include <regex>
#include <tuple>
#include <unordered_set>

#include "nfkc_units.h"
#include "symbols.h"

namespace sz {

namespace {

// (#59) one action of the user counted once for the language model's caches (lm_next_key), however many entry points
// it passes (key_bar calls key again): each entry point holds one, only the outermost counts
struct LmAction {
    explicit LmAction(int& depth) : depth_(depth) {
        if (depth_++ == 0) lm_next_key();
    }
    ~LmAction() { --depth_; }
    LmAction(const LmAction&) = delete;
    LmAction& operator=(const LmAction&) = delete;
    int& depth_;
};

// keys that become full-width punctuation outside English words
const std::map<char, ustr>& PUNCT() {
    static const std::map<char, ustr> m = {
        {'<', U"，"}, {'>', U"。"}, {'?', U"？"}, {'!', U"！"}, {':', U"："}, {'"', U"；"},
        {'\'', U"、"}, {'[', U"「"}, {']', U"」"}, {'{', U"『"}, {'}', U"』"}, {'(', U"（"}, {')', U"）"},
        {'\\', U"＼"}, {'|', U"｜"}, {'_', U"——"}, {'^', U"……"},
    };
    return m;
}
// unshifted keys that are zhuyin finals (ㄝ ㄡ ㄤ) but also everyday punctuation
const std::map<char, ustr>& PUNCT_KEYS() {
    static const std::map<char, ustr> m = {{',', U"，"}, {'.', U"。"}, {';', U"；"}};
    return m;
}
// half-width setting: full-width marks that have a plain ASCII twin
const std::map<ustr, ustr>& HALF_WIDTH() {
    static const std::map<ustr, ustr> m = {
        {U"，", U","}, {U"。", U"."}, {U"？", U"?"}, {U"！", U"!"}, {U"：", U":"}, {U"；", U";"},
        {U"（", U"("}, {U"）", U")"}, {U"～", U"~"}, {U"＼", U"\\"}, {U"｜", U"|"},
    };
    return m;
}
const ustr FULL_SPACE = U"　";
// #53: a mark in the text being typed, the caret before it, ↓ lists its row (first the mark itself; the user's table,
// 2026-11-24, docs/superpowers/specs/2026-11-24-switch-punctuation-design.md); nothing is remembered
const std::map<ustr, std::vector<ustr>>& PUNCT_SWAPS() {
    static const std::map<ustr, std::vector<ustr>> m = {
        {U"，", {U"，", U"、", U"；", U"：", U","}}, {U"、", {U"、", U"，", U"；"}}, {U"。", {U"。", U"！", U"？", U"…", U"."}},
        {U"？", {U"？", U"！", U"。", U"⁇", U"?"}}, {U"！", {U"！", U"？", U"。", U"‼", U"!"}}, {U"：", {U"：", U"；", U"，", U":"}},
        {U"；", {U"；", U"：", U"，", U";"}}, {U"「", {U"「", U"『", U"（", U"【", U"《", U"〈", U"“"}},
        {U"」", {U"」", U"』", U"）", U"】", U"》", U"〉", U"”"}}, {U"『", {U"『", U"「", U"（", U"【", U"《", U"〈"}},
        {U"』", {U"』", U"」", U"）", U"】", U"》", U"〉"}}, {U"（", {U"（", U"〔", U"【", U"「", U"("}},
        {U"）", {U"）", U"〕", U"】", U"」", U")"}}, {U"……", {U"……", U"…", U"⋯⋯", U"‥", U"——"}},
        {U"——", {U"——", U"—", U"～", U"－"}}, {U"＼", {U"＼", U"／", U"\\"}}, {U"｜", {U"｜", U"︱", U"|"}},
    };
    return m;
}
const std::vector<std::pair<ustr, ustr>>& BRACKETS() {  // opening -> closing
    static const std::vector<std::pair<ustr, ustr>> v = {
        {U"「", U"」"}, {U"『", U"』"}, {U"（", U"）"}, {U"【", U"】"}, {U"《", U"》"}, {U"〈", U"〉"}, {U"“", U"”"}, {U"〔", U"〕"}, {U"(", U")"},
    };
    return v;
}
// the rows in the table's order (std::map sorts its keys): the first row holding a mark with no row of its own
const std::vector<ustr>& PUNCT_ROW_ORDER() {
    static const std::vector<ustr> v = {U"，", U"、", U"。", U"？", U"！", U"：", U"；", U"「", U"」", U"『", U"』", U"（", U"）",
                                        U"……", U"——", U"＼", U"｜"};
    return v;
}
ustr opener(const ustr& mark) {
    // the mark 標點記憶 keeps a mark under (#83): a closing bracket's opening one, any other mark itself
    for (auto& [o, c] : BRACKETS())
        if (c == mark) return o;
    return mark;
}
bool is_opening(const ustr& s) {
    for (auto& [o, c] : BRACKETS())
        if (o == s) return true;
    return false;
}
bool is_closing(const ustr& s) {
    for (auto& [o, c] : BRACKETS())
        if (c == s) return true;
    return false;
}

constexpr double COST_PARTIAL = 0.2;
constexpr double COST_SPACE = 0.3;
constexpr double SHORT_EN_WORD = -3.2;  // a 1-2 letter word after English is zhuyin if it starts a word this common (up 因為)
constexpr int SHORT_EN_COMMON = 100;  // ...for a letter (u 個) or one of the 100 most common words (up, no); a rarer 2-letter one, any word (co 黑色)
constexpr bool SHORT_EN_RARE_TONES = true;  // ...a rarer one's word read with one of the tones other too (Codex el vu/ is 高興, #62)
constexpr double COST_EN_CHAR = 1.0;
constexpr double COST_PUNCT_KEY = 0.5;
constexpr double COST_FORCED_TOKEN = -100.0;
constexpr double COST_DOUBLE_KEY = 1.0;
constexpr double COST_REORDERED = 0.4;
// 注音自動校正 (tuned with tools/autocorrect_eval.py; the same as engine/composer.py)
// #61: corrections guessing what keys that spell nothing meant (a key next to the right one, a punctuation key out of
// order): one never holds another up (v3.2 is no 史都); 校正記憶, a key typed twice, a tone left out or digits out of
// order do, as before (engine/composer.py GUESSES)
static bool is_guess(const std::string& corrected) {
    return corrected == "adjacent" || corrected == "punct" || corrected == "stray";
}
constexpr double COST_ADJACENT = 1.5;  // a syllable read with one key swapped for the one next to it (si3 = 你), only
                                       // with Chinese right before or after it (not gpt4 = 神4, pythong = 嗯thong)
constexpr double COST_NO_TONE = 1.0;  // a syllable typed without its tone key, another one right after it (5k1u0 = 這邊)
constexpr double COST_STRAY_KEY = 1.5;  // #115: a syllable read with a key next to one of its own left out (su3xcl3 =
                                        // 你好), as a key next to the right one: only next to a syllable
constexpr double SWAP_GAIN_NO_WORD = 3.5;  // log10: how much better the sentence must read to swap a syllable that
                                           // spells something, but makes no word, for its neighbour's (老嗎 -> 好嗎)
constexpr double SWAP_GAIN_NASAL = 2.0;  // ...and ㄣ/ㄥ or ㄢ/ㄤ the other way round (因該 -> 應該, #38)
constexpr double SWAP_GAIN_WORD = 3.0;     // ...and one that makes a word of the dictionary (你老嗎 -> 你好嗎)
constexpr size_t SENTENCE_POOL = 12;  // ...and this many characters of each syllable go in the sentence to order them (#51),
constexpr size_t SENTENCE_RIGHT = 2;  // ...the model reading this many after it (engine/composer.py: the time it takes)
constexpr size_t ORIG_FIRST = 3;  // 注音自動校正 swapped a syllable: this many of what the keys typed spell come second in ↓
constexpr int SWAP_WINDOW = 3;             // syllables on each side of it that count (run_score)
// ...with 長句選字加強's model, its say on the run read with the swap against as typed (#43; swap_lm_gain, Q10 natural
// log; 2358 is one in log10; the values: engine/composer.py): close to its gain, not made when the model finds it hardly
// likelier; ㄣ/ㄥ making no word further over it, not made when the model finds it far less likely (#60); ㄣ/ㄥ short of
// its gain made when the model finds it far likelier
constexpr double SWAP_LM_VETO_MARGIN = 0.5;
constexpr int64_t SWAP_LM_VETO_Q10 = 1179;
constexpr int64_t SWAP_LM_VETO_NASAL_Q10 = 0;
constexpr int64_t SWAP_LM_FAR_VETO_NASAL_Q10 = -3537;
constexpr int64_t SWAP_LM_FAR_VETO_NASAL_LIGHT_Q10 = -1886;  // light's (#60: its say on 因該 weaker, the user 2026-11-22)
constexpr double PICK_UNDO_MARGIN = 0.5;  // a swap judged again with the user's picks is undone only failing by more (#60)
constexpr double PICK_UNDO_DROP = 1.0;  // ...and only where the picks lowered its gain by more than this (你老嗎: 你好嗎 stays)
constexpr double SWAP_LM_SHORT_NASAL = 0.4;
constexpr int64_t SWAP_LM_BOOST_Q10 = 4716;
constexpr size_t SWAP_LM_CHARS = 10;
constexpr double NEIGHBOUR_LM_WEIGHT = 0.5;
constexpr double NEIGHBOUR_LM_MARGIN = 1.0;
constexpr size_t RUN_SCORES_KEPT = 50000;  // run_score results kept across keys (then all dropped and started again)
constexpr double ORDER_DIGITS_GAIN = 1.0;    // ...and for digits out of order to stay zhuyin (好吧, not 有813個 -> 有把個)
constexpr double COST_RARE = 3.0;
constexpr double UNCOMMON_AFTER_ENGLISH = -5.0;  // (findings #282 #286: see engine/composer.py)
constexpr double RARE_SCORE = -6.0;
constexpr int MAX_SYL_KEYS = 5;
constexpr size_t MAX_RAW = 100;  // keys in the buffer before the oldest phrase is sent (the ASUS IME: about 100)
constexpr int CONTEXT_SPREAD = 3;  // #98 (E3): a spelling picked in so many different neighbours is a word everywhere
constexpr size_t PASTE_MAX = 500;  // characters Ctrl+V puts into the text being typed (#107); more, or lines: sent
constexpr double USER_PHRASE_SCORE = -6.0;
constexpr double MAINLAND_BONUS = 0.5;  // 簡體輸出 (#32): a Mainland word (OpenCC TWPhrases) in Simplified mode; tuned by measuring
constexpr int SPAN_MAX = 4;  // characters from the first to the last pick learned as one word (Composer::learn_spans)
// what learn_spans, learn_beside_words and learn_what_learning_changed learn starts with one of these: the
// common family names (and the first character of the two-character ones). A name is what they are for; in
// an ordinary sentence the same picks taught pieces of it (鍵變慢, 語料裡常 - and with 鍵變慢 a word, 逐漸變慢
// read 築鍵變慢). The same list as engine/composer.py SURNAMES
static bool is_surname(char32_t c) {
    static const ustr names = U"陳林黃張李王吳劉蔡楊許鄭謝洪郭邱曾廖賴徐周葉蘇莊呂江何蕭羅高潘簡朱鍾游彭詹胡施沈余盧梁趙顏柯翁魏孫戴范方宋鄧杜傅侯曹薛丁卓阮馬董溫唐藍石蔣古紀姚連馮歐程湯田康姜白汪鄒尤巫鐘黎涂龔嚴韓袁金童陸夏柳邵錢伍倪于譚駱熊任甘秦顧毛章史萬俞雷饒闕凌崔尹孔辛武辜陶易段龍韋葛池孟褚殷麥賀賈莫文管關向包丘梅裴樊房佘左花魯安鮑郝穆翟常申岳齊喬祁談司諸上官令狐皇甫尉遲端木";
    return names.find(c) != ustr::npos;
}
// ...and what follows the family name is no word of the dictionary: a given name rarely is, and many
// family names are everyday characters with common homophones (鐘 中, 葉 業, 李 裡): 鐘變慢 learned from
// 每個鐘變慢 made 過程中變慢了 read 過程鐘變慢了
static bool like_a_name(const Lexicon& lexicon, const std::vector<ustr>& readings, const ustr& text) {
    if (text.empty() || !is_surname(text[0])) return false;
    // (a word the dictionary writes with other tones too: 一個 is ㄧ ㄍㄜ˙ there, typed ㄍㄜˋ - 齊一個 made
    // 星期一個 read 星齊一個)
    std::vector<ustr> rest(readings.begin() + 1, readings.end());
    return !lexicon.has(rest, text.substr(1)) && !lexicon.reads_with_other_tones(rest, text.substr(1));
}
// 自訂詞彙's words come whole as the Tab hint once this much of one is typed: a letter or digit 1, a Chinese
// character 2 (PQC, 大谷, AI功, 阿Q - the user's call, #13)
constexpr int CUSTOM_MIN_WEIGHT = 3;
constexpr double NAME_SCORE = -7.0;  // names.txt's score: a word above it typed is no name's start (#14)
constexpr size_t NAME_LIST_MAX = 30;  // names a start leads to at the end of the candidate list, at most

// where a name's units go on past its first `typed` characters (see engine/composer.py _after_typed)
static size_t after_typed(const std::vector<CustomUnit>& units, int typed) {
    int n = 0;
    for (size_t i = 0; i < units.size(); ++i) {
        if (n == typed) return i;
        if (units[i].zh) ++n;
    }
    return units.size();
}
constexpr char NAME_MARK_KEY = '=';  // the key a name written by Tab keeps for its · (shown as it: fixed_)
constexpr double BIGRAM_WEIGHT = 0.6;
const double UNSEEN_PAIR = std::log10(1 - BIGRAM_WEIGHT);
const double LOG_BIGRAM_WEIGHT = std::log10(BIGRAM_WEIGHT);
constexpr size_t BEAM = 12;
constexpr size_t PER_SPAN = 8;
constexpr double NO_CHAR_SCORE = -8.0;  // a syllable written as zhuyin: no character has it (convert)
// the character usually right after the English word before a run (data/after_english.txt, #42): the words of the run's
// first place starting with it get this much (log10; CP值, T恤 - see engine/composer.py)
constexpr double LEAD_BONUS = 2.0;
constexpr double LEAD_OVER_PICKS = 2;  // ...unless the user picked another character of the syllable this many times more
constexpr double DICT_FLOOR = 0.4;
constexpr size_t LM_CONTEXT_MAX = 64;  // ...kept for plus and max, which may read 64 (選字模型, #41)
constexpr size_t LM_CONTEXT = 32;  // 接續前文選字 (#37): the Chinese characters just sent that the model reads first, at most
// #55: where English ends, asked of a model that knows English (engine/composer.py SPLIT_KEYS ...)
constexpr int SPLIT_KEYS = 4;
constexpr size_t SPLIT_AFTER = 2;
constexpr int64_t SPLIT_UNIT_Q = 6 << 10;
constexpr int64_t SPLIT_MARGIN_Q = 3 << 10;
constexpr const char* SEAM_KEYS = " ,./;-";  // (zhuyin keys taken as punctuation right after English)
constexpr double LM_WEIGHT = 0.6;  // 長句選字加強: log10 of the model's probability counts this much against the engine's score
constexpr double WORD_BONUS = 0.4;  // ...and each character inside a cohesive word this much (engine/composer.py)
constexpr double WORD_COHESION = 1.0;  // cohesive: log10 count(word) - the sum of its characters' (engine/composer.py)
constexpr double LN10 = 2.302585092994046;  // (written out: engine/composer.py uses the same digits)
constexpr size_t NBEST_K = 5;   // n-best: paths kept per (position, last phrase)
constexpr size_t NBEST_N = 10;  // ...and distinct texts the model scores
// ...then each single-character place may take another character of its syllable (#58; engine/composer.py REFINE):
// w and m of the model's tier (none: not done), the characters tried, how far below d is not weighed, and the
// dictionary weight a character tried must be above (tools/build_lexicon.py UNK_SCORE)
static bool refine_of(const std::string& tier, double& w, double& m) {
    if (tier == "light") { w = 2.0; m = 4.0; return true; }
    if (tier == "plus") { w = 2.5; m = 4.0; return true; }
    if (tier == "max") { w = 5.0; m = 4.0; return true; }
    return false;
}
constexpr size_t REFINE_CHARS = 4;
constexpr double REFINE_D_MAX = 3.0;
constexpr double REFINE_MIN_WEIGHT = -8.0;
// 在 or 再 at a single-character place (#24, engine/composer.py REFINE_ZAI): w, θ and the first character's θ of the
// tier, 再 when d + w·u > θ
static bool zai_rule_of(const std::string& tier, double& w, double& theta, double& theta0) {
    if (tier == "light") { w = 2.0; theta = -2.4; theta0 = -1.3; return true; }
    if (tier == "plus") { w = 3.0; theta = -3.8; theta0 = -2.3; return true; }
    if (tier == "max") { w = 1.5; theta = -2.8; theta0 = -2.3; return true; }
    return false;
}

// punctuation keys that are zhuyin -> punctuation (, . ;)
std::map<char, ustr> zhuyin_punct(const SyllableTable& table) {
    std::map<char, ustr> out;
    for (char k : table.keys()) {
        auto a = PUNCT_KEYS().find(k);
        if (a != PUNCT_KEYS().end()) out[k] = a->second;
        else if (auto b = PUNCT().find(k); b != PUNCT().end()) out[k] = b->second;
    }
    return out;
}

bool contains(const std::set<int>& s, int v) { return s.count(v) > 0; }

// e-mails remembered for Tab completion when typed (ASCII only: 寄到abc@x.com is abc@x.com); URLs are not kept
const std::regex& word_to_remember() {
    static const std::regex re(R"([A-Za-z0-9_.+-]+@[A-Za-z0-9_-]+(?:\.[A-Za-z0-9_-]+)+)");
    return re;
}

}  // namespace

std::vector<std::string> english_words_in(const std::string& text) {
    // English words worth remembering in text sent: 4 letters or more, - or ' inside
    // (e-mail, user's); not with digits (gpt4), nothing from a piece of text with . / \ : @ inside
    // (an address, URL, path or file name: github.com/abc, C:\Users, code.py).
    // In order, each once (Claude and claude are two). UTF-8 in: other characters split pieces.
    auto printable = [](char c) { return c >= '!' && c <= '~'; };
    auto in_run = [](char c) { return is_alpha(c) || is_digit(c) || c == '_' || c == '\'' || c == '-'; };
    std::vector<std::string> out;
    for (size_t p = 0; p < text.size();) {
        if (!printable(text[p])) {
            ++p;
            continue;
        }
        size_t q = p;
        while (q < text.size() && printable(text[q])) ++q;
        std::string piece = rstrip(std::string_view(text).substr(p, q - p), ".,;:!?");  // (the end of a sentence: claude.)
        p = q;
        if (!piece.empty() && piece[0] == '/' && piece.find_first_of("./\\:@", 1) == std::string::npos)
            piece.erase(0, 1);  // a slash command (/continue), not a path
        if (piece.find_first_of("./\\:@") != std::string::npos) continue;
        for (size_t i = 0; i < piece.size();) {
            if (!in_run(piece[i])) {
                ++i;
                continue;
            }
            size_t j = i;
            while (j < piece.size() && in_run(piece[j])) ++j;
            size_t a = i, b = j;
            while (a < b && (piece[a] == '\'' || piece[a] == '-')) ++a;
            while (b > a && (piece[b - 1] == '\'' || piece[b - 1] == '-')) --b;
            std::string w = piece.substr(a, b - a);
            int letters = 0;
            bool ok = !w.empty();
            for (char c : w) {
                if (is_alpha(c)) ++letters;
                else if (c != '\'' && c != '-') ok = false;
            }
            if (ok && letters >= 4 && std::find(out.begin(), out.end(), w) == out.end()) out.push_back(w);
            i = j;
        }
    }
    return out;
}

namespace {

double syllable_cost(const SyllableTable& table, const ustr& reading, bool in_order) {
    double cost = in_order ? 0.0 : COST_REORDERED;
    if (table.score(reading) < RARE_SCORE) cost += COST_RARE;
    return cost;
}

std::optional<std::pair<ustr, bool>> without_double(const SyllableTable& table, std::string_view keys,
                                                    const English& english) {
    // a syllable typed with one key pressed twice by mistake (ssu3, suu3, su33)
    if (english.contains(lower(rstrip(keys)))) return std::nullopt;
    for (size_t k = 1; k < keys.size(); ++k) {
        if (keys[k] == keys[k - 1] && keys[k] != ' ') {
            std::string fixed = std::string(keys.substr(0, k)) + std::string(keys.substr(k + 1));
            auto parsed = table.parse_syllable(fixed);
            if (parsed) return parsed;
        }
    }
    return std::nullopt;
}

std::vector<std::pair<ustr, bool>> without_stray(const SyllableTable& table, std::string_view keys,
                                                 const English* english, bool front = true) {
    // #115 (the user 2026-12-02): a syllable typed with a key next to one of its own pressed with it (x by c of ㄏ: xcl3
    // or cxl3 for cl3 好, k by l in ckl3): the parses with either of two neighbouring keys left out, in key order, none
    // twice. Not the space bar, nor a digit key (a tone key is one: 有4個 typed u.34ek7 would lose its 4), nor an
    // English word (excel). Only what is left in zhuyin order (2026-12-03, consult #115, findings #443: 我lp你 read
    // l + su3 reordered as 鳥); front: the first key may be the one left out - engine/composer.py _without_stray
    std::vector<std::pair<ustr, bool>> out;
    if (english && english->contains(lower(rstrip(keys)))) return out;
    auto bare = [](char c) { return c == ' ' || (c >= '0' && c <= '9'); };
    for (size_t k = 1; k < keys.size(); ++k) {
        char a = keys[k - 1], b = keys[k];
        if (a == b || bare(a) || bare(b)) continue;
        auto it = adjacent_keys().find(a);
        if (it == adjacent_keys().end() || it->second.find(b) == std::string::npos) continue;
        for (size_t drop : {k - 1, k}) {
            if (drop == 0 && !front) continue;
            std::string rest = std::string(keys.substr(0, drop)) + std::string(keys.substr(drop + 1));
            auto parsed = table.parse_syllable(rest);
            if (parsed && parsed->second && std::find(out.begin(), out.end(), *parsed) == out.end())
                out.push_back(*parsed);
        }
    }
    return out;
}

constexpr double STRAY_WORD_MIN = -5.5;  // (#115 Type II: the word across the left-out key this common at least - 你好
                                         // -5.27, 大海 -5.12; not 試行 -5.89 of 我是b型 - engine/composer.py)

std::vector<std::pair<ustr, bool>> gated_strays(const SyllableTable& table, std::string_view raw, size_t i, size_t j,
                                                const English& english, const Token* last, const Lexicon* lexicon) {
    // #115 as the user chose 2026-12-03 (consult #115, Neon v4 1.2): the parses without_stray offers for raw[i:j] at
    // the split, gated - none right after English typed on (as the tone guess); none where the guess before is a key
    // next to the right one and its keys from any but the first on to j spell a syllable (我g學; 我ai學: aiv read ㄇㄛ,
    // then vm,6 - from its second key alone let 我ai學 through, consult #115 round five); Type I (the keys less the
    // first spell no syllable: ckl3) never with the first key left out; Type II (they do: xcl3) only where what is
    // left makes a word of STRAY_WORD_MIN or more with the syllable before it (你 + 好, not 看 + 面 of 看a片) -
    // engine/composer.py _gated_strays
    std::vector<std::pair<ustr, bool>> none;
    if (last && last->kind == Kind::En && !last->raw.empty() && last->raw.back() != ' ') return none;
    if (last && last->kind == Kind::Zh && last->corrected == "adjacent") {
        for (size_t k = static_cast<size_t>(last->start) + 1; k < i; ++k)
            if (table.parse_syllable(raw.substr(k, j - k))) return none;
    }
    std::string_view keys = raw.substr(i, j - i);
    bool type1 = !table.parse_syllable(keys.substr(1));
    // (two letters then a syllable - aiu3, uil4 - consult #115 rounds seven and eight, the user's choice 2026-12-03: letters
    // in the English list are an abbreviation typed on purpose, never guessed; other letters only with the word below -
    // engine/composer.py _gated_strays, _letters_then_syllable)
    bool letters = keys.size() >= 4 && is_alpha(keys[0]) && is_alpha(keys[1]) &&
                   table.parse_syllable(keys.substr(2));
    if (type1 && !letters) return without_stray(table, keys, &english, false);
    if (type1) {
        std::string pair{static_cast<char>(std::tolower(static_cast<unsigned char>(keys[0]))),
                         static_cast<char>(std::tolower(static_cast<unsigned char>(keys[1])))};
        if (english.contains(pair)) return none;
    }
    if (!last || last->kind != Kind::Zh || !lexicon) return none;
    std::vector<std::pair<ustr, bool>> out;
    for (auto& p : without_stray(table, keys, &english, !type1)) {
        double best = -99.0;
        for (auto& [w, s] : lexicon->lookup({last->value, p.first})) best = std::max(best, s);
        if (best >= STRAY_WORD_MIN) out.push_back(p);
    }
    return out;
}

std::vector<ustr> guess_readings(const SyllableTable& table, const Token& t) {
    // the syllables a guess's keys may be: with a key next to one of them (adjacent), or with a key pressed with one
    // of them left out (stray, #115: xcl3 is 好 or 老) - engine/composer.py _guess_readings
    if (t.corrected != "stray") return table.adjacent_parses(t.raw);
    std::vector<ustr> out;
    for (auto& p : without_stray(table, t.raw, nullptr)) out.push_back(p.first);
    return out;
}

bool known_word(std::string_view word, const English& english) {
    // a word from the English list, also hyphenated (e-mail, well-known) or with 's / 're... (user's)
    std::string w = lower(word);
    if (english.contains(w)) return true;
    size_t ap = w.find('\'');
    if (ap != std::string::npos) {
        std::string_view tail = std::string_view(w).substr(ap + 1);
        if (tail.size() < 1 || tail.size() > 2 || !all_alpha(tail)) return false;
        w.resize(ap);
        if (english.contains(w)) return true;
    }
    // hyphenated: two parts or more, each a word (#114: the parts looked up one by one, no list of them made - one
    // part, no hyphen, is no such word)
    if (w.find('-') == std::string::npos) return false;
    std::string part;
    for (size_t a = 0;;) {
        size_t b = w.find('-', a);
        part.assign(w, a, b == std::string::npos ? std::string::npos : b - a);
        if (part.empty() || !english.contains(part)) return false;
        if (b == std::string::npos) return true;
        a = b + 1;
    }
}

// initials with dots, two pairs or more (a.b.c., e.g.): English for sure to 注音自動校正 (findings #361;
// engine/composer.py _INITIALS)
static bool initials(const std::string& run) {
    if (run.size() < 4 || run.size() % 2) return false;
    for (size_t i = 0; i < run.size(); i += 2)
        if (!std::isalpha(static_cast<unsigned char>(run[i])) || run[i + 1] != '.') return false;
    return true;
}

std::set<int> protected_offsets(const std::string& raw, const English& english,
                                const std::unordered_set<std::string>& learned,
                                const std::unordered_set<std::string>& mine,
                                const std::unordered_set<std::string>& codes) {
    // the keys 注音自動校正 leaves alone: each run up to a space that is English for sure. A known
    // word (look, google, learned or in 個人詞庫), a capital in it (Python), an address or path
    // (abc@example.com, d:) or a name with a word in it (setup.exe). (. , / ; - are zhuyin keys, so
    // a dot alone says nothing: x.3 is 漏.)
    std::set<int> out;
    for (size_t p = 0; p < raw.size();) {
        if (raw[p] == ' ') {
            ++p;
            continue;
        }
        size_t q = raw.find(' ', p);
        if (q == std::string::npos) q = raw.size();
        std::string run = raw.substr(p, q - p);
        std::string low = lower(run);
        bool sure = learned.count(run) || codes.count(run) || mine.count(low) || known_word(run, english) || run != low ||
                    run.find_first_of("@:\\") != std::string::npos || initials(run);
        for (size_t a = 0; !sure && a <= run.size();) {
            size_t b = run.find_first_of("./_-", a);
            if (b == std::string::npos) b = run.size();
            std::string part = run.substr(a, b - a);
            if (part.size() >= 3 && all_alpha(part) &&
                (known_word(part, english) || learned.count(part) || codes.count(part) || mine.count(lower(part))))
                sure = true;
            a = b + 1;
        }
        if (sure) {
            for (size_t k = p; k < q; ++k) out.insert(static_cast<int>(k));
        } else {  // (initials typed right after a syllable's tone key, no space: 我a.b.c. - findings #363;
                  // engine/composer.py _INITIALS_AFTER_TONE)
            size_t e = run.size(), pairs = 0;
            while (e >= 2 && run[e - 1] == '.' && std::isalpha(static_cast<unsigned char>(run[e - 2]))) {
                e -= 2;
                ++pairs;
            }
            if (pairs >= 2 && e > 0 && std::string("3467").find(run[e - 1]) != std::string::npos)
                for (size_t k = p + e; k < q; ++k) out.insert(static_cast<int>(k));
        }
        p = q;
    }
    return out;
}

// Scoring English pieces (tuned with tools/tune_english.py; the same as EN in engine/composer.py).
// A piece is split into letter runs (with - or ' inside: e-mail, user's), digit runs and symbols.
constexpr double EN_KNOWN_LONG = -0.6;  // a dictionary word of 3+ letters (python, look, exe)
constexpr double EN_KNOWN_SHORT = 0.6;  // a 1-2 letter one (up, pm): zhuyin wins unless...
constexpr double EN_KNOWN_AFTER = -0.6; // ...it follows an English word (look up)
constexpr double EN_CAPITAL = 0.3;      // each letter of a run with a capital in it, no word: surely English
constexpr double EN_UNKNOWN = 1.0;      // each letter of a run that is no word (asdf, pime)
constexpr double EN_DIGIT = 1.4;        // each digit (python3, h264)
constexpr double EN_DIGIT_SYLLABLE = 3.0;  // English holding a digit key that starts a syllable after a letter (#75)
constexpr double EN_SYMBOL = 1.0;       // each other key inside (setup.exe, abc@example.com)
constexpr double EN_LEARNED = -1.0;     // the user picked these keys as English before
constexpr double EN_SWITCH = 2.8;       // zhuyin right after English with no space (python是)
constexpr double EN_CASE_SWITCH = 2.8;  // ...none after a capital, when the zhuyin starts with a lower-case key
                                        // (PQC功能, AMI新功能) or a digit key with a letter after it (API包括)
constexpr double EN_CASE_LETTER = 1.5;  // ...as it was (3.2.4) when the syllable is one letter: RNAi, USDt, dBu
constexpr size_t CASE_WORD_MAX = 4;     // syllables of the word a digit-key syllable after capitals may start
// a syllable of one letter after capitals is zhuyin if it starts a word this common with the next one (一個 -3.1,
// 一樣 -3.6, 資料, 醫院, 失去 -4.4; not 一是 -5.0 for dBu 是, 失事 -5.4 for mmHg 是)
constexpr double CASE_LETTER_WORD = -4.4;
constexpr double EN_RARITY = 0.7;       // ...times how rare its syllable is
constexpr double EN_PHRASE = 1.0;       // ...less if it starts a word with the next syllable (sugata頁面)
constexpr double EN_DIGIT_SYMBOL = 2.0; // a symbol next to digits (the 2; of youtube2; is 當, the ,4 of sugatau,4 頁)

double english_piece_cost(const std::string& piece, const English& english,
                          const std::unordered_set<std::string>& learned, bool after_word,
                          const std::unordered_set<std::string>& mine,
                          const std::unordered_set<std::string>& codes) {
    // how unlikely it is that the keys `piece` (no space) were meant as typed
    if (learned.count(piece) || codes.count(piece) || (!mine.empty() && mine.count(lower(piece)))) return EN_LEARNED;
    // (#114: the runs read in place, one after the other - this runs for every piece of every tokenization, and a list
    // of them made for each was a fifth of a key's time with 長句選字加強 off)
    const size_t n = piece.size();
    auto run_end = [&](size_t p) {
        size_t q = p + 1;
        if (is_alpha(piece[p])) {
            while (q < n && is_alpha(piece[q])) ++q;
            while (q + 1 < n && (piece[q] == '\'' || piece[q] == '-') && is_alpha(piece[q + 1])) {
                ++q;
                while (q < n && is_alpha(piece[q])) ++q;
            }
        } else if (is_digit(piece[p])) {
            while (q < n && is_digit(piece[q])) ++q;
        }
        return q;
    };
    const bool one_run = n > 0 && run_end(0) == n;
    double cost = 0.0;
    bool after_digits = false;  // (the run before starts with a digit)
    for (size_t p = 0; p < n;) {
        const size_t q = run_end(p);
        const std::string_view run(piece.data() + p, q - p);
        if (is_digit(run[0])) {
            cost += EN_DIGIT * run.size();
        } else if (!is_alpha(run[0])) {
            cost += EN_SYMBOL + (after_digits ? EN_DIGIT_SYMBOL : 0.0);
        } else if ((run.size() >= 3 || one_run) && known_word(run, english)) {
            // (a 1-2 letter word only on its own: the j of 5j/ is no word)
            cost += run.size() >= 3 ? EN_KNOWN_LONG : after_word ? EN_KNOWN_AFTER : EN_KNOWN_SHORT;
        } else if (std::any_of(run.begin(), run.end(), [](char c) { return c >= 'A' && c <= 'Z'; })) {
            cost += EN_CAPITAL * run.size();  // (no zhuyin key is a capital: surely English)
        } else {
            cost += EN_UNKNOWN * run.size();
        }
        after_digits = is_digit(run[0]);
        p = q;
    }
    return cost;
}

bool is_digit_syllable(const Token& t) {
    return (t.kind == Kind::Zh || t.kind == Kind::Partial) && all_digit(rstrip(t.raw));
}

std::vector<Token> digits_to_numbers(const std::vector<Token>& tokens, bool after_english,
                                     const std::set<int>& chinese) {
    // Top-row digits double as zhuyin keys (1=ㄅ, 8=ㄚ, 4=ˋ...): digit-only
    // syllables stay zhuyin when toned the zhuyin way or touching Chinese, else
    // they are a number (see engine/composer.py)
    std::vector<Token> out;
    size_t i = 0;
    while (i < tokens.size()) {
        if (!is_digit_syllable(tokens[i])) {
            out.push_back(tokens[i]);
            ++i;
            continue;
        }
        size_t j = i;
        while (j < tokens.size() && is_digit_syllable(tokens[j])) ++j;
        const Token* before = out.empty() ? nullptr : &out.back();
        const Token* after = j < tokens.size() ? &tokens[j] : nullptr;
        bool touches = false;
        for (const Token* t : {before, after})
            if (t && (t->kind == Kind::Zh || t->kind == Kind::Partial)) touches = true;
        bool follows_english = before ? before->kind == Kind::En && all_alpha(strip(before->raw)) : after_english;
        bool toned = false;
        for (size_t k = i; k < j; ++k)
            if (tokens[k].kind == Kind::Zh) toned = true;
        bool chinese_earlier = false;  // (安裝pime103 is 安裝pime版)
        for (auto& t : out)
            if (t.kind == Kind::Zh) chinese_earlier = true;
        // three keys or more ending in a digit tone is a whole syllable (pime103 = pime版), not python3
        std::string keys;
        for (size_t k = i; k < j; ++k) keys += tokens[k].raw;
        bool whole = keys.size() >= 3 && is_digit(keys.back());
        if (touches || (toned && (!follows_english || chinese_earlier || whole)) || contains(chinese, tokens[i].start)) {
            out.insert(out.end(), tokens.begin() + i, tokens.begin() + j);
        } else {
            std::string text;
            for (size_t k = i; k < j; ++k) text += tokens[k].raw;
            out.push_back(Token{Kind::En, text, U(text), tokens[i].start});
        }
        i = j;
    }
    return out;
}

bool whole_keys(const std::string& raw, size_t i, size_t j, const SyllableTable& table) {
    // raw[i:j] is all of a key string, not part of a longer one: no letter right before a letter
    // (python + si3), and no number cut (1817, 8173; a tone key before is fine)
    if (i > 0 && ((is_alpha(raw[i - 1]) && is_alpha(raw[i])) ||
                  (is_digit(raw[i - 1]) && !table.is_tone_key(raw[i - 1]) && is_digit(raw[i]))))
        return false;
    return !(j < raw.size() && is_digit(raw[j]) && is_digit(raw[j - 1]));
}

std::vector<Token> tokenize_run(const std::string& raw, const SyllableTable& table, const UserModel* user,
                                const English& english, const std::set<int>& forced, bool after_english,
                                bool digits_as_zhuyin, const std::set<int>& chinese, const Lexicon* lexicon,
                                const std::set<int>& breaks, const std::set<int>& exact, bool text_start = true,
                                bool starts = false, const JaMixed* ja = nullptr) {
    // exact: raw offsets where a syllable is not autocorrected; text_start: the run is the text's start (not after a cut);
    // starts: 補字提示 is on (#54)
    const size_t n = raw.size();
    // (#75) digit keys right after a lower-case letter (capitals are codes: MP5k) that start, with the keys after them,
    // a whole syllable with its tone (the 1 of tab1j3, the 5 of google5l3): English holding one pays EN_DIGIT_SYLLABLE
    // (engine/composer.py syllable_digits); syllable_digits_before[x]: how many of them before x
    // (keys with no digit, most of them: no array made - tokenize runs many times a key)
    const bool any_digit = raw.find_first_of("0123456789") != std::string::npos;
    std::vector<int> syllable_digits_before(any_digit ? n + 1 : 0, 0);
    for (size_t p = 0; any_digit && p < n; ++p) {
        bool is = false;
        if (p > 0 && raw[p] >= '0' && raw[p] <= '9' && !table.is_tone_key(raw[p]) && raw[p - 1] >= 'a' && raw[p - 1] <= 'z')
            for (size_t k = p + 3; k <= std::min(n, p + 5) && !is; ++k) {
                // (a key after the digit that is no digit, a tone that is no space: ps5 + space, a54 stay codes)
                if (raw[k - 1] == ' ') continue;
                bool body_digits = true;
                for (size_t q = p + 1; q < k - 1; ++q) body_digits = body_digits && raw[q] >= '0' && raw[q] <= '9';
                if (body_digits) continue;
                auto s = table.parse_syllable(std::string_view(raw).substr(p, k - p));
                is = s && s->second;
            }
        syllable_digits_before[p + 1] = syllable_digits_before[p] + (is ? 1 : 0);
    }
    // The cheapest split of raw[:j] whose last token is zhuyin right after English with no space - English cut short
    // there, not English the user asked for (state 1) - and the cheapest of all the others (state 0), in the order
    // first reached: as one they lost to a longer English token whose switch was still to come (Session + 能, #42;
    // engine/composer.py _tokenize_run's best, also why only that one).
    // nodes[0] is the start; place[j].node[state] the node of a split, place[j].ord the states in the order first
    // reached (fixed arrays: tokenize runs many times a key, no allocation per place)
    struct Best {
        double cost = 0;
        size_t prev = 0;
        Token tok;
    };
    struct Place {
        int node[2] = {-1, -1};
        int ord[2] = {0, 0};
        int count = 0;
    };
    std::vector<Best> nodes(1);
    nodes.reserve(2 * n + 2);  // (two states a place at most: no move while offering)
    std::vector<Place> place(n + 1);
    place[0].node[0] = 0;
    place[0].count = 1;
    size_t cur = 0;        // the split the tokens offered now come after
    bool cur_open = false;  // ...and it ends in English with no space after it (set with cur)
    static const std::unordered_set<std::string> none;
    // (中日混打, #36: no English typed in that mode - the user's English and codes, completion's starts, #75's rule off)
    const auto& learned = user && !ja ? user->english : none;
    const auto& mine = user && !ja ? user->sure_english() : none;  // 自訂詞彙's English words, and the ones sent twice
    // 代碼記憶: codes the user put back as typed twice are English too (mp3, not 允), the setting on or off
    const auto& codes = user && !ja ? user->corrections.codes() : none;
    if (ja) starts = false;
    auto zh_punct = zhuyin_punct(table);
    // 注音自動校正 leaves English alone (see protected_offsets)
    const std::set<int> guarded =
        table.autocorrect ? protected_offsets(raw, english, learned, mine, codes) : std::set<int>();
    // ...and does with a key string what the user picked for it twice (校正記憶; off, only 代碼記憶)
    const CorrectionMemory* memory = user ? &user->corrections : nullptr;

    std::string_view rv0(raw);
    // the syllable ending at j and the next one make a known word (sugatau,4au04: 頁面,
    // so sugata + 頁, not sugat + 滅)
    // common: only a word scored at least this, also one the dictionary reads with one of the tones
    // other (因為 is ㄧㄣ ㄨㄟˋ there; typed ㄨㄟˊ)
    // tones (no common): any word, one read with one of the tones other too (#62)
    auto starts_phrase = [&](size_t j, const ustr& reading, std::optional<double> common = std::nullopt,
                             bool tones = false) {
        if (!lexicon) return false;
        for (size_t k = j + 2; k <= std::min(j + MAX_SYL_KEYS, n); ++k) {
            auto nxt = table.parse_syllable(rv0.substr(j, k - j));
            if (!nxt) continue;
            if (!common) {
                if (!lexicon->lookup({reading, nxt->first}).empty() ||
                    (tones && !lexicon->other_tones_words({reading, nxt->first}).empty()))
                    return true;
                continue;
            }
            for (auto& [p, s] : lexicon->lookup({reading, nxt->first}))
                if (s >= *common) return true;
            for (auto& [r, w] : lexicon->other_tones_words({reading, nxt->first}))
                for (auto& [p, s] : lexicon->entries().at(*r))
                    if (p == w && s >= *common) return true;
        }
        return false;
    };
    // these syllables and the ones the keys from j spell make a word of the dictionary, of up to
    // CASE_WORD_MAX syllables (包 + 括, 中 + 文 + 字: longer than starts_phrase looks)
    // (one vector, a syllable pushed and popped at each level: not copied at every branch - /code-review)
    std::function<bool(size_t, std::vector<ustr>&)> starts_word = [&](size_t j, std::vector<ustr>& syllables) {
        if (!lexicon) return false;
        for (size_t k = j + 2; k <= std::min(j + MAX_SYL_KEYS, n); ++k) {
            auto nxt = table.parse_syllable(rv0.substr(j, k - j));
            if (!nxt) continue;
            syllables.push_back(nxt->first);
            bool found = false;
            for (auto& [p, s] : lexicon->lookup(syllables))
                if (s >= CASE_LETTER_WORD) found = true;  // (not 遮住 for MP5k 住)
            if (!found && syllables.size() < CASE_WORD_MAX) found = starts_word(k, syllables);
            syllables.pop_back();
            if (found) return true;
        }
        return false;
    };
    const bool splits = memory && memory->has_splits();  // (none learned: nothing to look up)
    // tok, a syllable right after the English token before (no space), is what the user picked there from the bar twice
    // (校正記憶's split keys, #42: CP→56 read ㄓˊ), the setting on or off. Not inside a longer term: a digit, a capital,
    // @ : \\ right after it, or . / followed by a letter (CP567, CP56X, CP56.com: as ㄡ, ㄥ they end a syllable); nor an
    // address's symbol in a token joined to the English on its left, the English too (www.CP56, a@CP56) - not a
    // syllable's keys: . / are ㄡ ㄥ (又CP56). each_left(f) calls f on the English, then the tokens before it, until f
    // says stop (engine/composer.py split_learned)
    auto split_learned = [&](const Token& before, const Token& tok, auto&& each_left) {
        if (!splits || before.kind != Kind::En || ends_with(before.raw, std::string(" "))) return false;
        const std::string typed = rstrip(tok.raw);
        const size_t end = static_cast<size_t>(tok.start) + typed.size();
        const char after = end < n ? raw[end] : ' ';
        if (is_digit(after) || (after >= 'A' && after <= 'Z') || after == '@' || after == ':' || after == '\\' ||
            ((after == '.' || after == '/') && end + 1 < n && is_alpha(raw[end + 1])))
            return false;
        bool symbol = false, first = true;
        each_left([&](const Token& t) {
            if (!first && ends_with(t.raw, std::string(" "))) return true;
            first = false;
            symbol = t.kind != Kind::Zh && t.raw.find_first_of("./@:\\") != std::string::npos;
            return symbol;
        });
        if (symbol) return false;
        auto c = memory->choice(split_keys(before.raw, typed));
        return c && *c == tok.value;
    };
    auto offer = [&](size_t i, size_t j, double cost, Token tok) {
        (void)i;
        if (tok.kind == Kind::En && is_digit(tok.raw[0]) && cur != 0 && nodes[cur].tok.kind == Kind::Lit &&
            nodes[cur].tok.raw.size() == 1 && zh_punct.count(nodes[cur].tok.raw[0]))
            // digits right after a zhuyin key read as punctuation: the u,4 of sugatau,4 is 頁,
            // not sugatau + ， + 4 (the same as the 2; of youtube2;, the other way round)
            cost += EN_DIGIT_SYMBOL;
        if (tok.kind == Kind::Zh || tok.kind == Kind::Partial)
            for (int f : forced)
                if (tok.start < f && f < static_cast<int>(j)) {
                    // (a syllable swallowing a key the user asked to be English: u,4 picked as typed in sugatau,4 -
                    // not 滅 from the a before it, #42)
                    cost -= COST_FORCED_TOKEN;
                    break;
                }
        if (tok.kind == Kind::En && std::isalpha(static_cast<unsigned char>(tok.raw[0])) && cur != 0 &&
            nodes[cur].tok.kind == Kind::Zh && !nodes[cur].tok.corrected.empty() &&
            !ends_with(nodes[cur].tok.raw, std::string(" ")))
            // letters right after a syllable 注音自動校正 made of keys typed otherwise: likelier one English word
            // (tmux, bella: not 吃 + ux, 日 + lla - #42)
            cost += EN_SWITCH;
        if (cur_open) {
            if (tok.kind == Kind::En) return;  // (two pieces side by side are one piece, scored as such)
            if (tok.kind == Kind::Zh || tok.kind == Kind::Partial)
                // zhuyin right after English, no space between: the switch, and the more
                // common the syllable the likelier (python是, not pytho + 裸 for pythoxji3)
            {
                cost += EN_SWITCH + EN_RARITY * std::max(0.0, -table.score(tok.value) - 2.0);
                char last = nodes[cur].tok.raw.back(), first = tok.raw[0];
                // ...twice for a syllable of digit keys alone right after digits, or one that starts with a symbol
                // key: likelier more of the number or the term (1994年, not 19 + 愛 + 年; IL-6在, not IL + 而; 85大樓
                // stays, 大樓 a word), and one 注音自動校正 made, a digit key first, right after digits (65歲, not
                // 6 + 之為). What the switch weighed before each place kept its cheapest split alone (#42).
                if ((is_digit(last) && (all_digit(rstrip(tok.raw)) || (!tok.corrected.empty() && is_digit(first)))) ||
                    !std::isalnum(static_cast<unsigned char>(first)))
                    cost += EN_SWITCH;
                // - but a syllable of one letter is as likely the end of a term (RNAi, USDt, dBu, mmHg), so
                // it gets what it got before; a digit key first only where it starts a word with the next
                // syllable (API包括; alone it is as likely a model: MP5k, D2l); digits alone never (PS5, V8)
                // (those two only after an acronym, capitals alone and two at least: after NumPy, dBu, Xu,
                // My the y, u with the space are the word's last letter - NumPy 本身 read NumP資本身)
                if (last >= 'A' && last <= 'Z') {
                    const std::string typed = rstrip(tok.raw);
                    const std::string& before = nodes[cur].tok.raw;
                    bool acronym = before.size() >= 2;
                    for (char c : before)
                        if (c < 'A' || c > 'Z') acronym = false;
                    // a capital right after an operator is a name of its own like an acronym (A+B一樣, #30); not a
                    // hyphen (Pei-Yu 起床: see engine/composer.py _AFTER_OPERATOR)
                    if (before.size() >= 2 && std::string("+=/*<>&|^%").find(before[before.size() - 2]) != std::string::npos)
                        acronym = true;
                    if (first >= 'a' && first <= 'z')
                        // (unless it starts a common word with the next syllable: API一樣, not mmHg 是)
                        cost -= typed.size() == 1 &&
                                        !(acronym && tok.kind == Kind::Zh && starts_phrase(j, tok.value, CASE_LETTER_WORD))
                                    ? EN_CASE_LETTER
                                    : EN_CASE_SWITCH;
                    else if (acronym && is_digit(first) && !all_digit(typed) && tok.kind == Kind::Zh &&
                             [&] { std::vector<ustr> one{tok.value}; return starts_word(j, one); }())
                        cost -= EN_CASE_SWITCH;
                }
                if (tok.kind == Kind::Zh && starts_phrase(j, tok.value)) cost -= EN_PHRASE;
                // picked from the bar twice right after this English (#42): CP56 is CP值 from then on, the setting on
                // or off
                if (tok.kind == Kind::Zh && split_learned(nodes[cur].tok, tok, [&](auto&& f) {
                        for (size_t p = cur; p != 0; p = nodes[p].prev)
                            if (f(nodes[p].tok)) break;
                    }))
                    cost += COST_FORCED_TOKEN;
            } else if (tok.kind == Kind::Lit && tok.raw.size() == 1 && zh_punct.count(tok.raw[0]) &&
                     is_digit(nodes[cur].tok.raw.back()))
                // a zhuyin key as punctuation right after digits: youtube2; is youtube當,
                // not youtube2 + ； (the same as the 2; inside a piece)
                cost += EN_DIGIT_SYMBOL;
        }
        double c = nodes[cur].cost + cost;
        int state = (tok.kind == Kind::Zh || tok.kind == Kind::Partial) && cur_open &&
                            !contains(forced, nodes[cur].tok.start)
                        ? 1
                        : 0;
        Place& pl = place[j];
        int slot = pl.node[state];
        if (slot < 0) {  // (a node is never read by another before every offer into its place is made: j > i)
            pl.node[state] = static_cast<int>(nodes.size());
            pl.ord[pl.count++] = state;
            nodes.push_back(Best{c, cur, std::move(tok)});
        } else if (c < nodes[static_cast<size_t>(slot)].cost) {
            Best& b = nodes[static_cast<size_t>(slot)];
            b.cost = c;
            b.prev = cur;
            b.tok = std::move(tok);
        }
    };
    // a token over raw[i:j] would swallow a place where the user asked for zhuyin
    // to start (1 + 03 = 1俺, not 103 or 版), or a syllable picked to end
    auto crosses = [&](size_t i, size_t j) {
        for (const std::set<int>* cuts : {&chinese, &breaks})
            for (int c : *cuts)
                if (static_cast<int>(i) < c && c < static_cast<int>(j)) return -COST_FORCED_TOKEN;
        return 0.0;
    };
    std::string_view rv(raw);
    // the readings of the syllables at the end of the split of node p0, nothing between them
    auto zh_before = [&](size_t p0) {
        std::vector<ustr> out;
        for (size_t p = p0; p != 0 && nodes[p].tok.kind == Kind::Zh; p = nodes[p].prev) out.push_back(nodes[p].tok.value);
        std::reverse(out.begin(), out.end());
        return out;
    };
    // the syllables at the end of the split of node p0 are all digits, right after an English word
    auto number_after_english = [&](size_t p0) {
        size_t p = p0;
        while (p != 0 && nodes[p].tok.kind == Kind::Zh && all_digit(rstrip(nodes[p].tok.raw))) p = nodes[p].prev;
        if (p == p0) return false;
        if (p == 0) return after_english;
        return nodes[p].tok.kind == Kind::En && all_alpha(strip(nodes[p].tok.raw));
    };
    // the keys from j spell this syllable
    auto spells = [&](size_t j, const ustr& reading) {
        for (size_t k = j + 2; k <= std::min(j + MAX_SYL_KEYS, n); ++k) {
            auto nxt = table.parse_syllable(rv.substr(j, k - j));
            if ((nxt && nxt->first == reading) || table.parse_in_word(rv.substr(j, k - j)) == reading) return true;
        }
        return false;
    };
    for (size_t i = 0; i < n; ++i) {
      // (each split reached up to i in turn: by then every token ending at i has been offered)
      // (the splits to go on from: both kinds only while the other one ends in English with no space, its switch still
      // to come; else the cheaper alone, a tie the first reached - engine/composer.py going_on)
      size_t go[2];
      int n_go = 0;
      {
          const Place& pl = place[i];
          for (int si = 0; si < pl.count; ++si) go[n_go++] = static_cast<size_t>(pl.node[pl.ord[si]]);
          if (n_go == 2) {
              const Token& last = nodes[static_cast<size_t>(pl.node[0])].tok;
              if (!(last.kind == Kind::En && !ends_with(last.raw, std::string(" ")))) {
                  if (nodes[go[1]].cost < nodes[go[0]].cost) go[0] = go[1];
                  n_go = 1;
              }
          }
      }
      for (int si = 0; si < n_go; ++si) {
        cur = go[si];
        cur_open = cur != 0 && nodes[cur].tok.kind == Kind::En && !nodes[cur].tok.raw.empty() &&
                   nodes[cur].tok.raw.back() != ' ';
        char ch = raw[i];
        int ii = static_cast<int>(i);
        double bonus = contains(forced, ii) ? COST_FORCED_TOKEN : contains(chinese, ii) ? -COST_FORCED_TOKEN : 0.0;
        // complete syllable
        if (!contains(forced, ii)) {
            // a punctuation key may start a syllable only in the normal order
            bool ordered_only = zh_punct.count(ch) > 0;
            // (not from inside a number: the 4 of 404 is no ㄓ typed as 4; a tone key before is fine)
            bool correct = table.autocorrect && !contains(guarded, ii) && !contains(exact, ii) &&
                           !(i > 0 && is_digit(raw[i - 1]) && !table.is_tone_key(raw[i - 1]) && is_digit(ch));
            for (size_t j = i + 2; j <= std::min(i + MAX_SYL_KEYS, n); ++j) {
                auto parsed = table.parse_syllable(rv.substr(i, j - i));
                if (!parsed && table.has_in_words()) {
                    // a syllable only a longer word of 個人詞庫 has (the ㄅㄞ˙ of 掰掰: 197): one right after
                    // the word's syllables before it, or before its next one - nowhere else
                    // (not digits after English with the word's digits before them: you are 19 197)
                    ustr own = table.parse_in_word(rv.substr(i, j - i));
                    if (!own.empty() && !(all_digit(rstrip(rv.substr(i, j - i))) && number_after_english(cur)) &&
                        table.in_its_word(own, zh_before(cur), [&](const ustr& nxt) { return spells(j, nxt); })) {
                        offer(i, j, syllable_cost(table, own, true) + crosses(i, j),
                              Token{Kind::Zh, raw.substr(i, j - i), own, ii});
                        continue;
                    }
                }
                // (digit keys read as zhuyin only in the normal order: 2024 is a number)
                bool as_typed = parsed && (parsed->second || !(ordered_only || all_digit(rv.substr(i, j - 1 - i))));
                // #61: the syllables before (the path ending at node cur) hold up a guess at i: they lean on something -
                // the last no guess (is_guess), or a guess right after syllables that do (我你.2 is 我你都; v3 of v3.2,
                // at the start, leans on nothing) - and keys from a punctuation key never lean on digits out of order,
                // which may turn back into a number (817.2 is no 817都 nor 817偶) (engine/composer.py holds)
                // (a punctuation key out of order with no digit among its keys stands on its own - ;e is 剛 anywhere -
                // no guess here: ;e du3 is 剛你, findings #86)
                auto holds = [&](size_t at) {
                    if (cur == 0 || (nodes[cur].tok.corrected == "order" && zh_punct.count(raw[at]) > 0)) return false;
                    for (size_t p = cur; p != 0; p = nodes[p].prev) {
                        const Token& t = nodes[p].tok;
                        if (t.kind != Kind::Zh) return false;
                        if (!is_guess(t.corrected)) return true;
                        if (t.corrected == "punct") {
                            bool digit = false;
                            for (size_t x = 1; x + 1 < t.raw.size(); ++x)
                                if (is_digit(t.raw[x])) digit = true;
                            if (!digit) return true;
                        }
                    }
                    return false;
                };
                // 注音自動校正: a punctuation key out of order after all when the keys after it spell
                // nothing (;e is ㄍㄤ: 剛; ,u3 stays ,以) - and with digits among them, only after
                // Chinese that holds it up (你.2 is 你都; no.2 stays, and v3.2 too, #61)
                bool punct_order = parsed && !as_typed && ordered_only && correct &&
                                   !table.parse_syllable(rv.substr(i + 1, j - i - 1));
                bool after_zh = holds(i);
                for (size_t k = i + 1; punct_order && !after_zh && k + 1 < j; ++k)
                    if (is_digit(raw[k])) punct_order = false;
                if (as_typed) {
                    // findings #282 #286 (the user 2026-11-29): an uncommon first-tone syllable typed with a punctuation
                    // key, set apart right after English, costs as an obscure one - see engine/composer.py
                    // punct_after_english
                    double after_en = 0.0;
                    bool has_punct = false;
                    for (size_t k = i; k < j; ++k)
                        if (zh_punct.count(raw[k])) has_punct = true;
                    if (has_punct && i > 0 && raw[j - 1] == ' ' && !std::isalnum(static_cast<unsigned char>(raw[i - 1])) &&
                        table.score(parsed->first) < UNCOMMON_AFTER_ENGLISH) {
                        size_t p = cur;
                        while (p != 0 && nodes[p].tok.kind == Kind::Lit) p = nodes[p].prev;
                        bool english = p != 0 ? nodes[p].tok.kind == Kind::En : after_english;
                        if (english && !starts_phrase(j, parsed->first)) after_en = COST_RARE;
                    }
                    offer(i, j, syllable_cost(table, parsed->first, parsed->second) + crosses(i, j) + after_en,
                          Token{Kind::Zh, raw.substr(i, j - i), parsed->first, ii});
                }
                std::optional<ustr> picked;
                if (memory && !contains(exact, ii)) picked = memory->choice(raw.substr(i, j - i));
                if (!table.autocorrect && picked && *picked != AS_ENGLISH) picked.reset();  // (off: no correction)
                if (picked && (picked->empty() || *picked == AS_ENGLISH)) continue;  // (as typed, or English)
                if (picked && !contains(guarded, ii) && whole_keys(raw, i, j, table) &&
                    !(as_typed && parsed->first == *picked)) {
                    // picked as this syllable: read so, wherever (si3 = 你 on its own too)
                    offer(i, j, syllable_cost(table, *picked, true) + crosses(i, j),
                          Token{Kind::Zh, raw.substr(i, j - i), *picked, ii, "learned"});
                    continue;
                }
                if (punct_order) {
                    // (a correction like the others: ↓ offers the keys as typed, picked twice they stay)
                    offer(i, j, syllable_cost(table, parsed->first, parsed->second) + crosses(i, j),
                          Token{Kind::Zh, raw.substr(i, j - i), parsed->first, ii, "punct"});
                    continue;
                }
                if (as_typed || !correct) {
                    continue;
                } else if (parsed && !ordered_only) {
                    // digits out of order (817 for 187 吧): kept on their own or in a word
                    // (check_corrections); not the head of a longer number (8173)
                    if (j < n && is_digit(raw[j])) continue;
                    offer(i, j, syllable_cost(table, parsed->first, parsed->second) + crosses(i, j),
                          Token{Kind::Zh, raw.substr(i, j - i), parsed->first, ii, "order"});
                } else if (!parsed && !all_digit(rstrip(rv.substr(i, j - i)))) {
                    // (digits only are a number: 533 is not 53 只)
                    // (a tone key typed twice, not before a digit: 漏450 is not 漏 + 4 twice + 50)
                    std::optional<std::pair<ustr, bool>> fixed;
                    if (!(j < n && is_digit(raw[j]) && is_digit(raw[j - 1])))
                        fixed = without_double(table, rv.substr(i, j - i), english);
                    if (fixed) {
                        offer(i, j, syllable_cost(table, fixed->first, fixed->second) + COST_DOUBLE_KEY + crosses(i, j),
                              Token{Kind::Zh, raw.substr(i, j - i), fixed->first, ii, "double"});
                        continue;
                    }
                    // (a key becomes a tone key only with no digit after it: gpt4 is not 神4, h264 not 此64)
                    auto near = table.adjacent_parses(rv.substr(i, j - i), j < n && !is_digit(raw[j]));
                    // (next to a syllable: Chinese before it that holds it up, or one after it that stands on its own -
                    // never two guesses at the start holding each other up: v3.2 is no 史都 nor 使偶, #61)
                    // stands: not keys from a punctuation key out of order with digits (.2 of v3.2: it would lean on
                    // this guess itself), unless picked as a syllable (校正記憶) (engine/composer.py stands)
                    auto stands = [&](size_t k) {
                        auto p = table.parse_syllable(rv.substr(j, k - j));
                        if (!p) return false;
                        bool digit = false;
                        for (size_t x = j + 1; x + 1 < k; ++x)
                            if (is_digit(raw[x])) digit = true;
                        if (p->second || zh_punct.count(raw[j]) == 0 || !digit) return true;
                        if (!memory || contains(exact, static_cast<int>(j))) return false;
                        auto got = memory->choice(raw.substr(j, k - j));
                        return got && !got->empty() && *got != AS_ENGLISH;
                    };
                    bool context = holds(i);
                    for (size_t k = j + 2; !near.empty() && !context && k <= std::min(j + MAX_SYL_KEYS, n); ++k)
                        if (stands(k)) context = true;
                    if (!near.empty() && context) {
                        double cost = COST_ADJACENT + crosses(i, j);
                        // the most common of the syllables it may be (si3: 你, not 抹); the words
                        // around it may choose another one (check_corrections)
                        const ustr* reading = &near[0];
                        for (auto& r : near)
                            if (table.score(r) > table.score(*reading)) reading = &r;
                        offer(i, j, syllable_cost(table, *reading, true) + cost,
                              Token{Kind::Zh, raw.substr(i, j - i), *reading, ii, "adjacent"});
                    }
                    // #115: a key next to one of its own pressed with it (su3xcl3 is 你好, the x by c of ㄏ; not before a
                    // digit, as a key typed twice): a guess like a key next to the right one - only next to a syllable
                    // that holds it up or stands on its own; the most common of what it may be, the words around it
                    // choose (check_corrections)
                    std::vector<std::pair<ustr, bool>> strays;
                    if (!(j < n && is_digit(raw[j]) && is_digit(raw[j - 1])))
                        strays = gated_strays(table, rv, i, j, english, cur != 0 ? &nodes[cur].tok : nullptr,
                                              lexicon);
                    bool stray_context = !strays.empty() && holds(i);
                    for (size_t k = j + 2; !strays.empty() && !stray_context && k <= std::min(j + MAX_SYL_KEYS, n); ++k)
                        if (stands(k)) stray_context = true;
                    if (stray_context) {
                        const auto* best = &strays[0];
                        for (auto& p : strays)
                            if (table.score(p.first) > table.score(best->first)) best = &p;
                        offer(i, j, syllable_cost(table, best->first, best->second) + COST_STRAY_KEY + crosses(i, j),
                              Token{Kind::Zh, raw.substr(i, j - i), best->first, ii, "stray"});
                    }
                    // the tone key (or the space of a first tone) left out, a syllable right after
                    // it (5k1u0 = 這邊): the most common tone for now; the words around it choose
                    // (check_corrections). Not before a final on its own (2u + .4 ㄡˋ is the
                    // 2u.4 掉 with a key next to the right one)
                    // Nor right after English (su5k1u0 stays su5k邊: keys of a word, more likely)
                    bool after_en = cur != 0 && nodes[cur].tok.kind == Kind::En && !nodes[cur].tok.raw.empty() &&
                                    nodes[cur].tok.raw.back() != ' ';
                    std::vector<ustr> forms;
                    if (j < n && raw[j] != ' ' && !after_en && !is_final(table.symbol(raw[j])))
                        forms = table.toned_forms(rv.substr(i, j - i));
                    bool next = false;
                    for (size_t k = j + 2; !forms.empty() && !next && k <= std::min(j + MAX_SYL_KEYS, n); ++k)
                        if (table.parse_syllable(rv.substr(j, k - j))) next = true;
                    if (next) {
                        const ustr* reading = &forms[0];
                        for (auto& r : forms)
                            if (table.score(r) > table.score(*reading)) reading = &r;
                        offer(i, j, syllable_cost(table, *reading, true) + COST_NO_TONE + crosses(i, j),
                              Token{Kind::Zh, raw.substr(i, j - i), *reading, ii, "tone"});
                    }
                }
            }
            // incomplete syllable at the very end
            auto parsed = table.parse_partial(rv.substr(i));
            if (parsed && (parsed->second || !(ordered_only || all_digit(rv.substr(i))))) {
                double cost = COST_PARTIAL + (parsed->second ? 0.0 : COST_REORDERED);
                offer(i, n, cost + crosses(i, n), Token{Kind::Partial, raw.substr(i), parsed->first, ii});
            } else if (!parsed && table.has_in_word_parts()) {
                // (...and not finished yet, after the word's syllables before it: 電 + 1u; is 電ㄅㄧㄤ)
                ustr own = table.partial_in_word(rv.substr(i));
                if (!own.empty() && table.in_its_word(own, zh_before(cur), nullptr, true))
                    offer(i, n, COST_PARTIAL + crosses(i, n), Token{Kind::Partial, raw.substr(i), own, ii});
            }
        }
        if (ch == ' ') {
            offer(i, i + 1, COST_SPACE, Token{Kind::Lit, " ", U" ", ii});
            continue;
        }
        if (auto p = PUNCT().find(ch); p != PUNCT().end() && !zh_punct.count(ch))
            offer(i, i + 1, 0.0, Token{Kind::Lit, std::string(1, ch), p->second, ii});
        if (auto p = zh_punct.find(ch); p != zh_punct.end())
            // (not where the user asked for zhuyin to start: the , of u + ,4 is ㄝ of 誒)
            offer(i, i + 1, COST_PUNCT_KEY + (contains(chinese, ii) ? -COST_FORCED_TOKEN : 0.0),
                  Token{Kind::Lit, std::string(1, ch), p->second, ii});
        // run of digits may end anywhere (e.g. 我有3個); "3.14" keeps its point
        {
            size_t j = i;
            double cost = 0.0;
            while (j < n && (is_digit(raw[j]) || (raw[j] == '.' && j > i && j + 1 < n && is_digit(raw[j + 1])))) {
                cost += is_digit(raw[j]) ? COST_EN_CHAR : 0.0;
                ++j;
                if (is_digit(raw[j - 1]))
                    offer(i, j, cost + bonus * (1 + 0.01 * (j - i)) + crosses(i, j),
                          Token{Kind::En, raw.substr(i, j - i), U(raw.substr(i, j - i)), ii});
            }
        }
        // English (and the numbers / symbols inside it): every piece from here up to the
        // next space is a candidate, scored by english_piece_cost; the space after a piece
        // that reaches it belongs to it. Which pieces win is left to the costs.
        size_t sp = raw.find(' ', i);
        size_t end = sp == std::string::npos ? n : sp;
        bool after_word = (after_english && i == 0) ||
                          (cur != 0 && nodes[cur].tok.kind == Kind::En && ends_with(nodes[cur].tok.raw, std::string(" ")) &&
                           all_alpha(strip(nodes[cur].tok.raw)));
        // (#54) the start of what Tab would complete (a remembered address, an English word sent twice) typed at a
        // word's start - the text's, or after a space between words, not the first tone of a syllable (居 + a06 stays
        // 居蠻) - all the keys of the word so far, is English as the word is (a063, not 蠻3; a063ek7 stays 蠻3個), so its
        // completion is offered; only with 補字提示 on (engine/composer.py)
        // (the text's start, not a run's after a cut: 我 + numpad 1 + a063 stays 我1蠻3 - code-reviewer); after a mark
        // typed after Chinese too (我， + a063: #52)
        bool mark_after_chinese = false;
        if (starts && i > 0 && cur != 0 && nodes[cur].tok.kind == Kind::Lit && nodes[cur].tok.raw != " ") {
            size_t p = cur;
            while (p != 0 && nodes[p].tok.kind == Kind::Lit && nodes[p].tok.raw != " ") p = nodes[p].prev;
            mark_after_chinese = p != 0 && nodes[p].tok.kind == Kind::Zh;
        }
        const bool word_start = (i == 0 && text_start) ||
                                (i > 0 && raw[i - 1] == ' ' && !(cur != 0 && nodes[cur].tok.kind == Kind::Zh)) ||
                                mark_after_chinese;
        for (size_t j = i + 1; j <= end; ++j) {
            std::string piece = raw.substr(i, j - i);
            bool word_after = after_word;
            if (after_word && j == end && sp != std::string::npos && j - i <= 2) {
                // (a 1-2 letter word after English that, read as zhuyin with its space, starts a
                // word with the next syllable: B up jo6 is B 因為, not B up 為; look up 還是 stays;
                // a rare 2-letter one any word: Codex co nk4 is Codex 黑色, et al 的 stays; a letter
                // never (see u 下次, chat English the measured texts lack)
                auto zh = table.parse_syllable(rv0.substr(i, j + 1 - i));
                auto r = english.rank.find(lower(piece));
                bool common = j - i == 1 || (r != english.rank.end() && r->second < SHORT_EN_COMMON);
                if (zh && zh->second &&
                    starts_phrase(j + 1, zh->first, common ? std::optional<double>(SHORT_EN_WORD) : std::nullopt,
                                  SHORT_EN_RARE_TONES))
                    word_after = false;
            }
            // (中日混打, #36: the piece as romaji - still being typed if it reaches the end)
            double cost = ja ? ja->piece_cost(piece, j == n)
                             : english_piece_cost(piece, english, learned, word_after, mine, contains(exact, ii) ? none : codes);
            if (starts && word_start && j == end && user && user->is_completion_start(piece)) cost = std::min(cost, EN_LEARNED);
            // (#75: a digit inside that starts a syllable; not for keys picked or remembered as English)
            if (!ja && any_digit && cost > EN_LEARNED && syllable_digits_before[j] - syllable_digits_before[i + 1] > 0)
                cost += EN_DIGIT_SYLLABLE;
            cost += bonus + crosses(i, j);
            if (j == end && sp != std::string::npos) {
                if (ja) cost += ja->space_cost;  // (中日混打: a space after it is likelier a first tone)
                offer(i, j + 1, cost, Token{Kind::En, piece + " ", U(piece + " "), ii});
            }
            else
                offer(i, j, cost, Token{Kind::En, piece, U(piece), ii});
        }
      }
    }
    std::vector<Token> tokens;
    if (place[n].count > 0 && n > 0) {
        size_t pick = 0;  // (the cheapest; a tie: the first reached)
        for (int si = 0; si < place[n].count; ++si) {
            size_t node = static_cast<size_t>(place[n].node[place[n].ord[si]]);
            if (pick == 0 || nodes[node].cost < nodes[pick].cost) pick = node;
        }
        for (size_t p = pick; p != 0; p = nodes[p].prev) tokens.push_back(nodes[p].tok);
        std::reverse(tokens.begin(), tokens.end());
    }
    if (digits_as_zhuyin) return tokens;
    // (a syllable picked twice right after this English stays one, digits too: CP56 is CP值, as the pick made it - #42)
    std::set<int> keep = chinese;
    for (size_t k = 1; k < tokens.size(); ++k)
        if (tokens[k].kind == Kind::Zh && split_learned(tokens[k - 1], tokens[k], [&](auto&& f) {
                for (size_t p = k; p-- > 0;)
                    if (f(tokens[p])) break;
            }))
            keep.insert(tokens[k].start);
    return digits_to_numbers(tokens, after_english, keep);
}

std::optional<double> corpus_unigram_opt(const BigramModel* bigram, const ustr& phrase) {
    return bigram ? bigram->unigram(phrase) : std::nullopt;
}

double corpus_unigram(const BigramModel* bigram, const Lexicon& lexicon, const ustr& phrase, double score) {
    // use the corpus frequency the bigram was trained with (see engine/composer.py)
    auto u = corpus_unigram_opt(bigram, phrase);
    if (!u) return score;
    auto it = lexicon.reading_mass().find(phrase);
    double share = score - (it == lexicon.reading_mass().end() ? score : it->second);
    double a = *u + share, b = score - DICT_FLOOR;
    return a >= b ? a : b;
}

// reading_share (log10, <= 0): what the pair counts of the phrase is only the reading typed (#106, edge)
double transition(const BigramModel* bigram, const std::optional<ustr>& prev, const ustr& phrase, double unigram,
                  double reading_share = 0) {
    if (!bigram || !prev || prev->empty()) return unigram;
    auto b = bigram->logp(*prev, phrase);
    if (!b) return UNSEEN_PAIR + unigram;
    return log10_add(LOG_BIGRAM_WEIGHT + (*b + reading_share), UNSEEN_PAIR + unigram);
}

// transition() from the phrase sent last (prev_word) to the first phrase of the run: a pair that
// makes a word of the dictionary was never counted as a pair (the corpus was cut into words), so
// it counts as count(怎麼辦) / count(怎麼) when that is more (see engine/composer.py). Not after a
// phrase of one character: it ends what was sent far more often than it starts a word (改 sent,
// then 已經選: 改以 is a word, and its share wrote 以｜精選)
double context_transition(const BigramModel* bigram, const std::optional<ustr>& prev, const ustr& phrase,
                          double unigram, double reading_share = 0) {
    if (!bigram || !prev || prev->empty()) return unigram;
    if (prev->size() < 2) return transition(bigram, prev, phrase, unigram, reading_share);
    auto b = bigram->logp(*prev, phrase);
    if (b) *b += reading_share;  // (#106: the pair's own count only, not the word's share below)
    if (static_cast<int>(prev->size() + phrase.size()) <= MAX_PHRASE_LEN) {
        auto whole = bigram->unigram(*prev + phrase);
        auto part = bigram->unigram(*prev);
        if (whole && part) {
            double share = std::min(0.0, *whole - *part);
            if (!b || share > *b) b = share;
        }
    }
    if (!b) return UNSEEN_PAIR + unigram;
    return log10_add(LOG_BIGRAM_WEIGHT + *b, UNSEEN_PAIR + unigram);
}

// (context_)transition of phrase at (i, l) after prev. A (reading, phrase) the dictionary shares out in pairs carries the
// reading's share in the pair term - its unigram here less the corpus's (#106: 是 + ㄋㄚˇ was all of 是那), whether the
// search listed it or the model tries it beyond the list (refine), as the evaluations measured it (engine/composer.py _edge)
double edge_share(const Lexicon& lexicon, const std::vector<ustr>& readings, const BigramModel* bigram, int i, int l,
                  const ustr& phrase, double unigram) {
    // (the candidate's part of edge: the same after every previous word - search and nbest work it out once a candidate)
    if (bigram && lexicon.shared_at(phrase, readings, i, l))
        if (auto u = bigram->unigram(phrase)) return std::min(0.0, unigram - *u);
    return 0;
}

double edge_with(bool first, const BigramModel* bigram, const std::optional<ustr>& prev, const ustr& phrase, double unigram,
                 double share) {
    // (transition reads no share without a previous word: as edge)
    return first ? context_transition(bigram, prev, phrase, unigram, share)
                 : transition(bigram, prev, phrase, unigram, share);
}

double edge(const Lexicon& lexicon, const std::vector<ustr>& readings, bool first, const BigramModel* bigram,
            const std::optional<ustr>& prev, int i, int l, const ustr& phrase, double unigram) {
    double share = prev && !prev->empty() ? edge_share(lexicon, readings, bigram, i, l, phrase, unigram) : 0;
    return edge_with(first, bigram, prev, phrase, unigram, share);
}

}  // namespace

ustr to_full_width(const ustr& text) {
    ustr out;
    for (char32_t ch : text) {
        if (ch == ' ') out += FULL_SPACE;
        else if (ch >= '!' && ch <= '~') out.push_back(ch + 0xFEE0);
        else out.push_back(ch);
    }
    return out;
}

double log10_add(double x, double y) {
    double hi = x >= y ? x : y, lo = x >= y ? y : x;
    return hi + std::log10(1.0 + std::pow(10.0, lo - hi));
}

namespace {

std::optional<double> word_score(const std::vector<ustr>& readings, size_t k, const Lexicon& lexicon,
                                 const UserModel* user) {
    // the best word (2-3 syllables) syllable k makes with the ones around it (log10)
    std::optional<double> best;
    for (size_t l = 2; l <= 3; ++l) {
        if (readings.size() < l) continue;
        size_t a0 = k + 1 >= l ? k + 1 - l : 0, a1 = std::min(k, readings.size() - l);
        for (size_t a = a0; a <= a1; ++a) {
            std::vector<ustr> w(readings.begin() + a, readings.begin() + a + l);
            auto cands = phrase_candidates(w, lexicon, user);
            if (!cands.empty() && (!best || cands[0].second > *best)) best = cands[0].second;
        }
    }
    return best;
}

std::optional<double> apart_score(const std::vector<ustr>& readings, size_t k, const Lexicon& lexicon) {
    // the same for the characters on their own: the best two side by side around syllable k,
    // each its most common character (log10). What a word must beat.
    auto single = [&](const ustr& r) {
        const auto& cands = lexicon.lookup({r});
        return cands.empty() ? -99.0 : cands[0].second;
    };
    std::optional<double> best;
    for (size_t a = k == 0 ? 0 : k - 1; a <= k; ++a) {
        if (a + 1 < readings.size()) {
            double score = single(readings[a]) + single(readings[a + 1]);
            if (!best || score > *best) best = score;
        }
    }
    return best;
}

std::optional<double> better_word(const std::vector<ustr>& readings, size_t k, const Lexicon& lexicon,
                                  const UserModel* user) {
    // how much better syllable k does in a word with the ones around it than on its own
    auto word = word_score(readings, k, lexicon, user);
    if (!word) return std::nullopt;
    return *word - *apart_score(readings, k, lexicon);
}

// the runs of syllables side by side (indexes into tokens)
std::vector<std::vector<size_t>> zh_runs(const std::vector<Token>& tokens) {
    std::vector<std::vector<size_t>> out;
    std::vector<size_t> run;
    for (size_t i = 0; i < tokens.size(); ++i) {
        if (tokens[i].kind == Kind::Zh) {
            run.push_back(i);
        } else if (!run.empty()) {
            out.push_back(run);
            run.clear();
        }
    }
    if (!run.empty()) out.push_back(run);
    return out;
}

std::optional<std::vector<ustr>> other_tones_reading(const std::vector<ustr>& readings, size_t k,
                                                     const Lexicon& lexicon) {
    // the syllables with the first word around k that the dictionary reads with other tones
    // written its way (ㄕㄠˋ ㄕㄨˋ: ㄕㄠˇ ㄕㄨˋ for 少數), shortest and leftmost first
    for (size_t l = 2; l <= static_cast<size_t>(MAX_PHRASE_LEN); ++l) {
        if (readings.size() < l) continue;
        size_t a0 = k + 1 >= l ? k + 1 - l : 0, a1 = std::min(k, readings.size() - l);
        for (size_t a = a0; a <= a1; ++a) {
            auto found = lexicon.other_tones_words(std::vector<ustr>(readings.begin() + a, readings.begin() + a + l));
            if (found.empty()) continue;
            std::vector<ustr> out(readings.begin(), readings.begin() + a);
            for (auto& s : split(*found[0].first, U'-')) out.push_back(s);
            out.insert(out.end(), readings.begin() + a + l, readings.end());
            return out;
        }
    }
    return std::nullopt;
}

bool makes_other_tones_word(const std::vector<ustr>& readings, size_t k, const Lexicon& lexicon) {
    // syllable k makes, with the ones around it, a word the dictionary reads with other tones - in
    // some other syllable (匹配: ㄆㄧ for ㄆㄧˇ, ㄆㄟˋ as there). Not where k itself differs: a slip
    // there that happens to spell another tone of a word (部分 typed 必份: 比分) is still a slip.
    for (size_t l = 2; l <= static_cast<size_t>(MAX_PHRASE_LEN); ++l) {
        if (readings.size() < l) continue;
        size_t a0 = k + 1 >= l ? k + 1 - l : 0, a1 = std::min(k, readings.size() - l);
        for (size_t a = a0; a <= a1; ++a)
            if (lexicon.has_other_tones_word(std::vector<ustr>(readings.begin() + a, readings.begin() + a + l), k - a))
                return true;
    }
    return false;
}

bool makes_user_word(const std::vector<ustr>& readings, size_t k, const UserModel* user) {
    // syllable k makes, with the ones around it, a word of the personal dictionary or one the
    // user picked (learned), of any length (市現役區 too)
    if (!user) return false;
    for (size_t l = 2; l <= static_cast<size_t>(MAX_PHRASE_LEN); ++l) {
        if (readings.size() < l) continue;
        size_t a0 = k + 1 >= l ? k + 1 - l : 0, a1 = std::min(k, readings.size() - l);
        for (size_t a = a0; a <= a1; ++a) {
            ustr key = join(std::vector<ustr>(readings.begin() + a, readings.begin() + a + l), U'-');
            if (auto it = user->custom.find(key); it != user->custom.end() && !it->second.empty()) return true;
            if (auto* ps = user->phrases.find(key))
                for (auto& [p, _] : *ps)
                    if (user->learned(key, p)) return true;
        }
    }
    return false;
}

// run_score results kept across keys (the dictionary's and the context model's alone, so the
// same syllables always score the same)
std::unordered_map<ustr, double>& run_scores() {
    static std::unordered_map<ustr, double> kept;
    return kept;
}

// 長句選字加強 on: digits out of order at the end of a run of Chinese stay the syllable when the
// model's probability that the next character is one of the syllable's (Q16) is at least this
// (engine/composer.py ORDER_LM_THRESHOLDS_Q16; a test compares the two tables)
const std::unordered_map<ustr, int64_t> ORDER_LM_THRESHOLDS_Q16 = {
    {U"ㄅㄢˇ", 1857},
    {U"ㄅㄢˋ", 4294},
    {U"ㄉㄢˇ", 1311},
    {U"ㄉㄢˋ", 1447},
    {U"ㄓㄢˇ", 1311},
    {U"ㄓㄢˋ", 6196},
    {U"ㄅㄚˇ", 1311},
    {U"ㄅㄚˋ", 1311},
    {U"ㄅㄚˊ", 1311},
    {U"ㄅㄚ˙", 1651},
    {U"ㄉㄚˇ", 1311},
    {U"ㄉㄚˋ", 5739},
    {U"ㄉㄚˊ", 12191},
    {U"ㄉㄚ˙", 1311},
    {U"ㄓㄚˇ", 1311},
    {U"ㄓㄚˋ", 1311},
    {U"ㄓㄚˊ", 1311},
    {U"ㄅㄞˇ", 9418},
    {U"ㄅㄞˋ", 1311},
    {U"ㄅㄞˊ", 9423},
    {U"ㄉㄞˇ", 1311},
    {U"ㄉㄞˋ", 7100},
    {U"ㄓㄞˇ", 1311},
    {U"ㄓㄞˋ", 1311},
    {U"ㄓㄞˊ", 1311},
};

// digits out of order tokens[run[k]], about to become a number: the model expects the syllable after
// the Chinese before it enough to keep it (我們走817 -> 我們走吧). Only the last syllable of a run with
// Chinese before it and nothing being typed right after; the text before is the engine's own choice
// for the syllables as read so far, from the start of the run or from after the last of its tokens
// already made a number (engine/composer.py _model_reads_it). From the start of the run, the model reads context()
// first: what was just sent and the Chinese of the runs before (the same as convert_all, #42)
bool model_reads_it(const std::vector<Token>& tokens, const std::vector<size_t>& run, size_t k,
                    const std::vector<ustr>& rds, const Lexicon* lexicon, const UserModel* user,
                    const BigramModel* bigram, const LmScorer* lm, const std::set<size_t>& numbers,
                    const std::function<ustr()>& context) {
    const Token& t = tokens[run[k]];
    if (!lm || !lexicon || k + 1 != run.size()) return false;
    // (a version 2 model's own table, #41; else the engine's)
    const auto* own = lm->model().order_thresholds();
    const auto& table = own ? *own : ORDER_LM_THRESHOLDS_Q16;
    auto threshold = table.find(t.value);
    if (threshold == table.end()) return false;
    size_t first = 0;
    for (size_t j = 0; j < k; ++j)
        if (numbers.count(run[j])) first = j + 1;
    if (first == k) return false;  // (no Chinese before it)
    size_t i = run[k];
    if (i + 1 < tokens.size() && (tokens[i + 1].kind == Kind::Zh || tokens[i + 1].kind == Kind::Partial)) return false;
    ustr before;
    for (auto& seg : convert(std::vector<ustr>(rds.begin() + static_cast<std::ptrdiff_t>(first),
                                               rds.begin() + static_cast<std::ptrdiff_t>(k)),
                             *lexicon, user, {}, bigram, std::nullopt))
        before += seg.phrase;
    if (before.size() != k - first) return false;
    if (first == 0)
        if (ustr ctx = context(); !ctx.empty()) lm = lm->view(ctx);
    return lm->syllable_mass_q16(before, t.value) >= threshold->second;
}

// #43: how much likelier the model (scorer, after its context) finds the run read with alt at k than with base there
// (Q10 natural log): each the text convert writes (no model, no user), at k the character of that syllable the model
// finds the run likeliest with, of convert's and the SWAP_LM_CHARS likeliest after the text before it; nullopt when
// convert writes either with other than one character a syllable. Kept across keys (engine/composer.py _swap_lm_gain)
// fixed: {syllable: character} the user picked in the run (never k), written so in both texts (#60)
static std::optional<int64_t> swap_lm_gain(const std::vector<ustr>& rds, size_t k, const ustr& alt, const ustr& base,
                                           const Lexicon& lexicon, const BigramModel* bigram, const LmScorer& scorer,
                                           const std::map<size_t, char32_t>* fixed = nullptr) {
    static std::unordered_map<ustr, std::optional<int64_t>> kept;
    ustr key = U(std::to_string(reinterpret_cast<std::uintptr_t>(&scorer.model())));
    for (const ustr* part : {&scorer.context(), &alt, &base}) {
        key.push_back(U'\x01');
        key += *part;
    }
    key.push_back(U'\x01');
    key += U(std::to_string(k));
    key.push_back(U'\x01');
    key += join(rds, U'-');
    std::map<std::pair<int, int>, ustr> overrides;
    if (fixed)
        for (auto& [i, ch] : *fixed) {
            overrides[{static_cast<int>(i), 1}] = ustr(1, ch);
            key.push_back(U'\x02');
            key += U(std::to_string(i));
            key.push_back(ch);
        }
    if (auto it = kept.find(key); it != kept.end()) return it->second;
    // (the texts of each reading, then all read together by units_logp_many: the same numbers as one by one)
    auto texts_of = [&](const ustr& reading, std::vector<ustr>& out) -> bool {
        auto trial = rds;
        trial[k] = reading;
        ustr text;
        for (auto& seg : convert(trial, lexicon, nullptr, overrides, bigram, std::nullopt)) text += seg.phrase;
        if (text.size() != trial.size()) return false;
        std::vector<char32_t> chars{text[k]};
        for (char32_t ch : scorer.top_chars(text.substr(0, k), reading, SWAP_LM_CHARS)) chars.push_back(ch);
        for (char32_t ch : chars) {
            ustr x = text;
            x[k] = ch;
            out.push_back(std::move(x));
        }
        return true;
    };
    std::vector<ustr> ta, tb;
    const bool ok_a = texts_of(alt, ta);
    const bool ok_b = texts_of(base, tb);
    std::optional<int64_t> gain;
    if (ok_a && ok_b) {
        std::vector<ustr> all = ta;
        all.insert(all.end(), tb.begin(), tb.end());
        std::vector<int64_t> lp = scorer.units_logp_many(all);
        const int64_t a = *std::max_element(lp.begin(), lp.begin() + static_cast<std::ptrdiff_t>(ta.size()));
        const int64_t b = *std::max_element(lp.begin() + static_cast<std::ptrdiff_t>(ta.size()), lp.end());
        gain = a - b;
    }
    if (kept.size() >= RUN_SCORES_KEPT) kept.clear();
    return kept[key] = gain;
}

// (after NFKC: full-width letters and digits are ASCII by then)
static bool unit_char(char32_t ch) {
    return (ch >= U'0' && ch <= U'9') || (ch >= U'A' && ch <= U'Z') || (ch >= U'a' && ch <= U'z');
}

// #41: what a model that knows English reads of a text (engine/composer.py context_units): each character as its NFKC
// first (the training text's, tools/lm/next/text.py: １．５ one run, ⼀ is 一; nfkc_units.h), then each Chinese
// character, and one EN_MARK for each run of letters and digits (single - . _ between them in the run); everything
// else dropped, not cutting the text
ustr context_units(const ustr& raw) {
    ustr text;
    for (char32_t ch : raw) {
        if (ch < 0x80) {
            text.push_back(ch);
            continue;
        }
        auto it = std::lower_bound(std::begin(NFKC_UNITS), std::end(NFKC_UNITS), ch,
                                   [](const NfkcUnit& u, char32_t c) { return u.cp < c; });
        if (it != std::end(NFKC_UNITS) && it->cp == ch)
            text += it->to;
        else
            text.push_back(ch);
    }
    ustr out;
    size_t i = 0;
    const size_t n = text.size();
    while (i < n) {
        char32_t ch = text[i];
        if (is_han(ch)) {
            out.push_back(ch);
            ++i;
        } else if (unit_char(ch)) {
            size_t j = i;
            while (j < n && unit_char(text[j])) ++j;
            while (j + 1 < n && (text[j] == U'-' || text[j] == U'.' || text[j] == U'_') && unit_char(text[j + 1])) {
                ++j;
                while (j < n && unit_char(text[j])) ++j;
            }
            out.push_back(EN_MARK);
            i = j;
        } else {
            ++i;
        }
    }
    return out;
}

// a token that is no syllable as text for context_units, as it is sent: a mark its mark, a key string picked from the
// bar what it shows, English and digits as typed (engine/composer.py _gap_text)
// (lit_keys: punctuation is sent as the key typed, half width - abc.def one run then)
static ustr gap_text(const Token& t, bool lit_keys) {
    if (t.kind == Kind::Lit && lit_keys) return U(t.raw);
    return t.kind == Kind::Fix || t.kind == Kind::Lit ? t.value : U(t.raw);
}

// each run of syllables' first token (index) -> the text of the tokens between the run before it (or the buffer's
// start) and it, as sent (engine/composer.py _gap_texts)
static std::map<size_t, ustr> gap_texts(const std::vector<Token>& tokens, bool lit_keys) {
    std::map<size_t, ustr> texts;
    ustr between;
    bool prev_zh = false;
    for (size_t i = 0; i < tokens.size(); ++i) {
        if (tokens[i].kind == Kind::Zh) {
            if (!prev_zh) texts[i] = between;
            between.clear();
            prev_zh = true;
        } else {
            between += gap_text(tokens[i], lit_keys);
            prev_zh = false;
        }
    }
    return texts;
}

std::vector<Token> check_corrections(std::vector<Token> tokens, const SyllableTable& table, const Lexicon* lexicon,
                                     const UserModel* user, const std::set<int>& exact, const BigramModel* bigram,
                                     const LmScorer* lm, const ustr& sent, size_t context_len, bool marks,
                                     bool lit_keys, const Picks* picks = nullptr) {
    // the 注音自動校正 that needs the words around a syllable (see engine/composer.py): digits
    // out of order stay zhuyin on their own (吧) or in a word likelier than the characters apart
    // (好吧), or at the end of a run when 長句選字加強's model expects the syllable there
    // (model_reads_it: 我們走吧), else they are a number (有813個, you are 817); a syllable read with a key next to the one typed takes the
    // one that makes the best word; a syllable typed without its tone takes the tone that reads
    // best in the sentence (5k邊: 這邊); a syllable that spells something is swapped for its
    // neighbour's (one that makes a word around it) when the sentence around it reads better by
    // SWAP_GAIN_NO_WORD (老嗎 -> 好嗎), or by SWAP_GAIN_WORD if the keys typed make a word of the
    // dictionary (你老嗎 -> 你好嘛; tuned, not larger) - never if they make one of the user's own.
    // Settled before conversion, so picks (by reading) keep. The sentence scores never use the
    // language model of 長句選字加強: it cost most of its time per key, for no measurable gain. picks: the user's (#60):
    // a swap made with one of them within SWAP_WINDOW is judged again with them, undone if it no longer passes - picks
    // only undo swaps, every other decision is the one without them.
    const CorrectionMemory* memory = user ? &user->corrections : nullptr;
    auto picked = [&](const Token& t) -> std::optional<ustr> {
        if (!memory || contains(exact, t.start)) return std::nullopt;
        return memory->choice(t.raw);
    };
    // (on its own, with no English next to it, 817 is 吧, like 187: the number is one ↓ away)
    std::set<size_t> alone;
    for (size_t i = 0; i < tokens.size(); ++i) {
        if (tokens[i].corrected != "order") continue;
        bool by_itself = true;
        for (size_t x : {i - 1, i + 1})
            if (x < tokens.size() && (tokens[x].kind == Kind::Zh || tokens[x].kind == Kind::Partial ||
                                      tokens[x].kind == Kind::En))
                by_itself = false;
        if (by_itself) alone.insert(i);
    }
    std::set<size_t> numbers;
    // (the readings of the runs before: model_reads_it's context is what was sent, then the engine's own choice for
    // them, as its text before - worked out only when asked for)
    std::vector<std::pair<ustr, std::vector<ustr>>> earlier;  // (each the EN_MARKs before it - marks only, #41)
    std::map<size_t, ustr> gaps;
    if (marks) gaps = gap_texts(tokens, lit_keys);
    ustr current;  // (the marks before the run being checked: read last, as convert reads them before the run)
    // (the text sent since the last syllable that stays Chinese: digits that became a number at the end of a run, then
    // what lies before the next run; its marks are worked out together, as convert sees the number next to it - 824ok
    // is one run of letters and digits)
    ustr pending;
    std::map<int, size_t> starts;  // start of the first token of each part of earlier -> its index (the swaps' runs)
    auto units = [&](const ustr& text) { return marks ? context_units(text) : ustr(); };
    auto context = [&]() {
        ustr ctx = sent;
        for (auto& [m, e] : earlier) {
            ctx += m;
            for (auto& seg : convert(e, *lexicon, user, {}, bigram, std::nullopt))
                for (char32_t ch : seg.phrase)
                    if (is_han(ch)) ctx.push_back(ch);
        }
        ctx += current;
        size_t keep = context_len ? context_len : LM_CONTEXT;
        if (ctx.size() > keep) ctx.erase(0, ctx.size() - keep);
        return ctx;
    };
    for (auto& run : zh_runs(tokens)) {
        std::vector<ustr> rds;
        for (size_t i : run) rds.push_back(tokens[i].value);
        if (auto g = gaps.find(run[0]); g != gaps.end()) pending += g->second;
        current = units(pending);
        for (size_t k = 0; k < run.size(); ++k) {
            if (tokens[run[k]].corrected != "order") continue;
            if (auto c = picked(tokens[run[k]]); c && (c->empty() || *c == AS_ENGLISH)) {
                numbers.insert(run[k]);  // (picked as a number twice)
                continue;
            }
            if (alone.count(run[k])) continue;
            std::optional<double> gain;
            if (lexicon) gain = better_word(rds, k, *lexicon, user);
            if ((!gain || *gain <= ORDER_DIGITS_GAIN) && !model_reads_it(tokens, run, k, rds, lexicon, user, bigram, lm, numbers,
                                                                       context))
                numbers.insert(run[k]);
        }
        // (the run as convert will see it: cut where its digits became a number, which reads no Chinese)
        std::vector<ustr> part;
        for (size_t k = 0; k < run.size(); ++k) {
            if (numbers.count(run[k])) {
                if (!part.empty()) {
                    earlier.emplace_back(units(pending), part);
                    part.clear();
                    pending.clear();
                }
                pending += U(tokens[run[k]].raw);  // (the number: digits before what follows it)
            } else {
                if (part.empty()) starts[tokens[run[k]].start] = earlier.size();
                part.push_back(rds[k]);
            }
        }
        if (!part.empty()) {
            earlier.emplace_back(units(pending), part);
            pending.clear();
        }
    }
    if (!numbers.empty()) {
        std::vector<Token> out;
        for (size_t i = 0; i < tokens.size(); ++i) {
            const Token& t = tokens[i];
            if (!numbers.count(i)) {
                out.push_back(t);
            } else if (!out.empty() && out.back().kind == Kind::En && all_digit(out.back().raw) &&
                       out.back().start + static_cast<int>(out.back().raw.size()) == t.start) {
                std::string text = out.back().raw + t.raw;
                out.back() = Token{Kind::En, text, U(text), out.back().start};
            } else {
                out.push_back(Token{Kind::En, t.raw, U(t.raw), t.start});
            }
        }
        tokens = std::move(out);
    }
    if (!lexicon) return tokens;
    // the user's picks in a run (#60): {syllable: (reading, character)}
    using Fx = std::map<size_t, std::pair<ustr, char32_t>>;
    // run_score of the syllables around k (SWAP_WINDOW on each side) with k read so; fx written so in the window where
    // the syllable still reads so (never k)
    auto in_sentence = [&](const std::vector<ustr>& rds, size_t k, const ustr& reading, const Fx* fx = nullptr) {
        size_t a = k >= static_cast<size_t>(SWAP_WINDOW) ? k - SWAP_WINDOW : 0;
        size_t b = std::min(rds.size(), k + SWAP_WINDOW + 1);
        std::vector<ustr> window(rds.begin() + a, rds.begin() + b);
        window[k - a] = reading;
        // (a character of a word picked whose other half lies outside the window, and the dictionary has not alone: not
        // written - no path would write the window either way, code-reviewer: 徬徨 picked as 彷徨)
        std::map<std::pair<int, int>, ustr> ov;
        if (fx)
            for (auto& [i, rc] : *fx)
                if (i >= a && i < b && i != k && rds[i] == rc.first && lexicon->has({rc.first}, ustr(1, rc.second)))
                    ov[{static_cast<int>(i - a), 1}] = ustr(1, rc.second);
        // (the syllables alone are the key: the dictionary and the context model are the same files; and the picks)
        ustr key = join(window, U'-');
        for (auto& [span, ch] : ov) {
            key.push_back(U'\x02');
            key += U(std::to_string(span.first));
            key += ch;
        }
        auto& kept = run_scores();
        if (auto it = kept.find(key); it != kept.end()) return it->second;
        if (kept.size() >= RUN_SCORES_KEPT) kept.clear();
        auto score = run_score(window, *lexicon, nullptr, bigram, ov);
        return kept[key] = score ? *score : -99.0 * static_cast<double>(window.size());
    };
    // 長句選字加強's model: its say too (#43, the SWAP_LM_ constants; the neighbour keys for plus and max), the run
    // read after what model_reads_it reads before it (what was sent, the runs before it as the engine reads them, the
    // marks before it)
    bool strong = lm && lm->model().knows_english();
    for (auto& run : zh_runs(tokens)) {
        std::vector<ustr> rds;
        for (size_t i : run) rds.push_back(tokens[i].value);
        bool swapped = false;  // (two syllables side by side are not both swapped)
        const LmScorer* view = nullptr;
        // (#60: the swaps made below, judged again with the picks around them after the run, on the readings each was
        // decided on)
        struct Made {
            size_t k;
            std::vector<ustr> rds;
            ustr base, alt;
            bool nasal;
            double gain;
            bool typed_word;
            ustr orig;
            std::string corrected;
        };
        std::vector<Made> made;
        auto chars = [&](const Fx* fx, size_t k, const std::vector<ustr>* at = nullptr) {
            const std::vector<ustr>& r = at ? *at : rds;
            std::map<size_t, char32_t> out;
            if (fx)
                for (auto& [i, rc] : *fx)
                    if (i != k && r[i] == rc.first && lexicon->has({rc.first}, ustr(1, rc.second))) out[i] = rc.second;
            return out;
        };
        auto model_gain = [&](size_t k, const ustr& alt, const ustr& base, const Fx* fx = nullptr,
                              const std::vector<ustr>* at = nullptr) {
            if (!view) {
                auto at = starts.find(tokens[run[0]].start);
                size_t n = at != starts.end() ? at->second : earlier.size();
                ustr ctx = sent;
                for (size_t j = 0; j < n; ++j) {
                    ctx += earlier[j].first;
                    for (auto& seg : convert(earlier[j].second, *lexicon, user, {}, bigram, std::nullopt))
                        for (char32_t ch : seg.phrase)
                            if (is_han(ch)) ctx.push_back(ch);
                }
                if (n < earlier.size()) ctx += earlier[n].first;
                size_t keep = context_len ? context_len : LM_CONTEXT;
                if (ctx.size() > keep) ctx.erase(0, ctx.size() - keep);
                view = ctx.empty() ? lm : lm->view(ctx);
            }
            auto ch = chars(fx, k, at);
            return swap_lm_gain(at ? *at : rds, k, alt, base, *lexicon, bigram, *view, &ch);
        };
        // (a swap: model_gain and the same with nothing before, the lower - the rules were picked on runs typed alone,
        // and what was sent tipped a 因該 meant; engine/composer.py swap_gain)
        auto swap_gain = [&](size_t k, const ustr& alt, const ustr& base, const Fx* fx,
                             const std::vector<ustr>* at = nullptr) -> std::optional<int64_t> {
            auto g = model_gain(k, alt, base, fx, at);
            if (!g || view == lm) return g;
            auto ch = chars(fx, k, at);
            auto alone = swap_lm_gain(at ? *at : rds, k, alt, base, *lexicon, bigram, *lm, &ch);
            if (!alone) return std::nullopt;
            return std::min(*g, *alone);
        };
        // base swapped for alt at k, the run reading best with it and typed as typed: past its gain, unless the model
        // finds it unlikely close to the gain (or, ㄣ/ㄥ making no word, far less likely further over it, #60; light's
        // model at its own bar); or short of it, the model finding it far likelier (engine/composer.py passes)
        auto passes = [&](size_t k, const ustr& alt, const ustr& base, double best, double typed, double gain, bool nasal,
                          bool typed_word, const Fx* fx, const std::vector<ustr>* at = nullptr) {
            if (best - typed > gain) {
                std::optional<int64_t> veto;
                if (!lm)
                    ;
                else if (best - typed <= gain + SWAP_LM_VETO_MARGIN)
                    veto = nasal ? SWAP_LM_VETO_NASAL_Q10 : SWAP_LM_VETO_Q10;
                else if (nasal && !typed_word)
                    veto = strong ? SWAP_LM_FAR_VETO_NASAL_Q10 : SWAP_LM_FAR_VETO_NASAL_LIGHT_Q10;
                if (!veto) return true;
                auto g = swap_gain(k, alt, base, fx, at);
                return !g || *g > *veto;
            }
            if (lm && nasal && !typed_word && best - typed > gain - SWAP_LM_SHORT_NASAL) {
                auto g = swap_gain(k, alt, base, fx, at);  // (short of its gain: made when the model finds it far likelier)
                return g && *g >= SWAP_LM_BOOST_Q10;
            }
            return false;
        };
        for (size_t k = 0; k < run.size(); ++k) {
            Token& t = tokens[run[k]];
            if (t.corrected == "adjacent" || t.corrected == "stray") {
                // (each neighbour's word score once, kept for the model's turn below - /code-review high 2026-11-21;
                // #115: what the keys may be without a key pressed with them too)
                std::vector<std::pair<ustr, double>> scored;
                std::optional<ustr> best_alt;
                double best = 0;
                for (auto& alt : guess_readings(table, t)) {
                    auto trial = rds;
                    trial[k] = alt;
                    auto score = word_score(trial, k, *lexicon, user);
                    if (!score) continue;
                    scored.emplace_back(alt, *score);
                    if (!best_alt || *score > best) {
                        best_alt = alt;
                        best = *score;
                    }
                }
                if (best_alt && strong) {
                    // (the best word score with the model's gain over the best word's, when that beats it clearly)
                    double top = best + NEIGHBOUR_LM_MARGIN;
                    std::optional<ustr> top_alt;
                    for (auto& [alt, word] : scored) {
                        if (alt == *best_alt) continue;
                        auto g = model_gain(k, alt, *best_alt);
                        if (!g) continue;
                        double total = word + NEIGHBOUR_LM_WEIGHT * (static_cast<double>(*g) / (1024 * LN10));
                        if (total > top) {
                            top = total;
                            top_alt = alt;
                        }
                    }
                    if (top_alt) best_alt = top_alt;
                }
                if (best_alt) t.value = rds[k] = *best_alt;
                swapped = false;
                continue;
            }
            if (t.corrected == "tone") {
                auto forms = table.toned_forms(t.raw);
                // (a tone that makes a word the user taught first: 5km3 is 哲宇 with 哲宇 in the
                // personal dictionary, whatever reads best otherwise)
                std::vector<ustr> mine;
                for (auto& r : forms) {
                    auto trial = rds;
                    trial[k] = r;
                    if (makes_user_word(trial, k, user)) mine.push_back(r);
                }
                if (!mine.empty()) forms = mine;
                const ustr* best_form = nullptr;
                double best = 0;
                for (auto& r : forms) {
                    double score = in_sentence(rds, k, r);
                    if (!best_form || score > best) {
                        best_form = &r;
                        best = score;
                    }
                }
                if (best_form) t.value = rds[k] = *best_form;
                swapped = false;
                continue;
            }
            std::optional<ustr> choice = t.corrected.empty() ? picked(t) : std::nullopt;
            if (choice && !choice->empty() && *choice != AS_ENGLISH) {
                if (*choice != t.value) {  // (picked twice as another syllable: xl3 as ㄏㄠˇ)
                    t.orig = t.value;
                    t.value = *choice;
                    t.corrected = "learned";
                    rds[k] = *choice;
                }
                swapped = false;
                continue;
            }
            if (swapped || !t.corrected.empty() || contains(exact, t.start) || all_digit(rstrip(t.raw)) || choice) {
                swapped = false;
                continue;
            }
            // the keys typed make a word the user taught (a name in the personal dictionary, a
            // learned word), or a syllable only the personal dictionary has (蹦 ㄅㄧㄤˋ, typed so on
            // purpose: 是蹦了 came out 是病了): left alone, whatever else is likelier
            if (table.custom_only(t.value) || makes_user_word(rds, k, user)) {
                swapped = false;
                continue;
            }
            if (!apart_score(rds, k, *lexicon)) continue;  // (a syllable on its own: nothing to make a word with)
            // of the syllables keys next to the ones typed make, those that make a word around it
            // (most syllables have none: no sentence to score), the one the sentence reads best with
            // (and the syllable with ㄣ/ㄥ or ㄢ/ㄤ the other way round: 因該 -> 應該, #38) - each kind against its
            // own gain: one kind's best failing its gain does not keep the other's from passing
            auto near = table.adjacent_parses(t.raw);
            std::vector<ustr> nasal;
            for (auto& a : table.nasal_swaps(t.value))
                if (std::find(near.begin(), near.end(), a) == near.end()) nasal.push_back(a);
            struct Found { double score; ustr alt; bool nasal; };
            std::vector<Found> found;  // each kind's best that makes a word around it
            for (int kind = 0; kind < 2; ++kind) {
                std::optional<ustr> best_alt;
                double best = 0;
                for (auto& alt : kind == 0 ? near : nasal) {
                    auto trial = rds;
                    trial[k] = alt;
                    if (!word_score(trial, k, *lexicon, user)) continue;
                    double score = in_sentence(rds, k, alt);
                    if (!best_alt || score > best) {
                        best_alt = alt;
                        best = score;
                    }
                }
                if (best_alt) found.push_back(Found{best, *best_alt, kind == 1});
            }
            if (found.empty()) {
                swapped = false;
                continue;
            }
            double typed = in_sentence(rds, k, t.value);
            // the keys typed may spell a word with other tones (少數 typed ㄕㄠˋ ㄕㄨˋ, 教育部; ㄕㄠˇ in
            // the dictionary): they read as well as that word does, else 上述 (a for l) always wins
            if (auto variant = other_tones_reading(rds, k, *lexicon))
                typed = std::max(typed, in_sentence(*variant, k, (*variant)[k]));
            bool typed_word = word_score(rds, k, *lexicon, nullptr).has_value();
            std::optional<ustr> best_alt;
            double best = 0, best_gain = 0;
            bool best_nasal = false;
            for (auto& f : found) {  // (the best of those passing their gain; the first of equals, as Python's max)
                double gain = typed_word ? SWAP_GAIN_WORD : f.nasal ? SWAP_GAIN_NASAL : SWAP_GAIN_NO_WORD;
                if (passes(k, f.alt, t.value, f.score, typed, gain, f.nasal, typed_word, nullptr) &&
                    (!best_alt || f.score > best)) {
                    best_alt = f.alt;
                    best = f.score;
                    best_gain = gain;
                    best_nasal = f.nasal;
                }
            }
            // ...and where the tones differ in another syllable (匹配 for ㄆㄧ ㄆㄟˋ: ㄆㄟˋ as there),
            // this one is no slip at all: left alone (not 批判, o next to 0); a pick makes it the
            // word (learn_tone_variant_words)
            if (best_alt && !makes_other_tones_word(rds, k, *lexicon)) {
                made.push_back(Made{k, rds, t.value, *best_alt, best_nasal, best_gain, typed_word, t.orig, t.corrected});
                t.orig = t.value;
                t.value = *best_alt;
                t.corrected = "valid";
                rds[k] = *best_alt;
                swapped = true;
            } else {
                swapped = false;
            }
        }
        // #60: a swap with a pick of the user's within SWAP_WINDOW is judged again with the picked characters written,
        // and undone if it no longer passes (因該項事件, 項 picked: 因 back). Picks only undo: every decision above is
        // the one without them, and a syllable picked itself keeps its swap (engine/composer.py)
        // (the picks as the run reads after its loop: a pick on a syllable a tone, a key next to it or 校正記憶 read
        // counts too, and one on the swapped syllable itself makes it picked; engine/composer.py)
        Fx fixed;
        if (picks)
            for (size_t i = 0; i < run.size(); ++i) {
                const Token& t = tokens[run[i]];
                auto p = picks->find(t.start);
                if (p != picks->end() && p->second.keys == t.raw && p->second.reading == t.value)
                    fixed[i] = {p->second.reading, p->second.ch};
            }
        // (after k, the readings as settled - a tone, a key next to it - and a later swap at what was typed)
        std::map<size_t, ustr> bases;
        for (auto& m : made) bases[m.k] = m.base;
        for (auto& m : made) {
            std::vector<ustr> trial(m.rds.begin(), m.rds.begin() + static_cast<std::ptrdiff_t>(m.k + 1));
            for (size_t i = m.k + 1; i < rds.size(); ++i) {
                auto b = bases.find(i);
                trial.push_back(b != bases.end() ? b->second : rds[i]);
            }
            Fx fx;
            for (auto& [i, rc] : fixed)
                if (i != m.k && (i > m.k ? i - m.k : m.k - i) <= static_cast<size_t>(SWAP_WINDOW)) fx[i] = rc;
            if (fixed.count(m.k) || chars(&fx, m.k, &trial).empty()) continue;
            auto gain = [&](const Fx* f) {
                double typed = in_sentence(trial, m.k, m.base, f);
                if (auto variant = other_tones_reading(trial, m.k, *lexicon))
                    typed = std::max(typed, in_sentence(*variant, m.k, (*variant)[m.k], f));
                return std::make_pair(typed, in_sentence(trial, m.k, m.alt, f));
            };
            auto [typed, best] = gain(&fx);
            size_t lo = m.k >= static_cast<size_t>(SWAP_WINDOW) ? m.k - SWAP_WINDOW : 0;
            double nothing = -99.0 * static_cast<double>(std::min(trial.size(), m.k + SWAP_WINDOW + 1) - lo);
            if (typed == nothing || best == nothing) continue;  // (no path writes the window with the picks one way)
            auto [typed0, best0] = gain(nullptr);
            if ((best0 - typed0) - (best - typed) <= PICK_UNDO_DROP) continue;  // (the picks hardly tip it)
            if (!passes(m.k, m.alt, m.base, best + PICK_UNDO_MARGIN, typed, m.gain, m.nasal, m.typed_word, &fx,
                        &trial)) {
                Token& t = tokens[run[m.k]];
                t.value = m.base;
                t.orig = m.orig;
                t.corrected = m.corrected;
                t.undone = true;
                rds[m.k] = m.base;
            }
        }
    }
    return tokens;
}

// what tells two splits apart (#55; engine/composer.py _token_key)
static std::vector<std::tuple<int, std::string, ustr>> token_key(const std::vector<Token>& tokens) {
    std::vector<std::tuple<int, std::string, ustr>> out;
    for (auto& t : tokens) out.emplace_back(static_cast<int>(t.kind), t.raw, t.value);
    return out;
}

// a space joined from the symbol keyboard (#52): one between words, a word starts after it (the tokenizer, the
// completions; engine/composer.py _joined_space)
static bool joined_space(const Token& t) { return t.kind == Kind::Fix && (t.value == U" " || t.value == FULL_SPACE); }
// a word starts after this joined token: a space from the symbol keyboard, or a mark or symbol joined into the text that
// is no ASCII (Ctrl + a punctuation key, the symbol keyboard: #52); what is before it is not looked at (α, abc， too);
// not a name's ·, nor the symbol keyboard's ASCII (engine/composer.py _word_starts_after)
static bool word_starts_after(const Token& t) {
    return joined_space(t) ||
           (t.kind == Kind::Fix && t.raw == std::string(1, NAME_MARK_KEY) && t.value != U"\u00B7" &&
            !std::all_of(t.value.begin(), t.value.end(), [](char32_t ch) { return ch < 0x80; }));
}
// the run of one syllable at tokens[k] is set apart, so it is typed as alone - a pick counting in full (#108): on each
// side, past spaces, the buffer's edge, a mark (not a name's ·) or Chinese with only spaces between; English or digits
// with a space between are passed over, Chinese beyond them makes it a sentence (讀 python 書); English with no space
// between keeps it in a sentence (CP值) - engine/composer.py _set_apart
static bool set_apart(const std::vector<Token>& tokens, size_t k) {
    auto ascii_alnum = [](const ustr& v) {
        return !v.empty() && std::all_of(v.begin(), v.end(), [](char32_t ch) {
            return ch < 0x80 && std::isalnum(static_cast<unsigned char>(ch));
        });
    };
    const long n = static_cast<long>(tokens.size());
    for (int step : {-1, 1}) {
        long j = static_cast<long>(k) + step;
        bool english = false;
        if (j >= 0 && j < n && tokens[j].kind == Kind::En &&
            (step > 0 || tokens[j].raw.empty() || tokens[j].raw.back() != ' '))
            return false;  // (English right beside it, no space between)
        for (; j >= 0 && j < n; j += step) {
            const Token& t = tokens[j];
            bool mark = t.kind == Kind::Lit || t.kind == Kind::Fix;
            if (mark && (t.value == U" " || t.value == FULL_SPACE)) continue;
            if (t.kind == Kind::En || (mark && ascii_alnum(t.value))) {
                english = true;
                continue;
            }
            if (mark && t.value != U"\u00B7") break;  // (a mark)
            if (t.kind == Kind::Zh || t.kind == Kind::Partial) {
                if (english) return false;
                break;
            }
            return false;  // (a name's ·)
        }
    }
    return true;
}
// tokens [0, end) end in punctuation keys read as marks right after Chinese: a word starts after them (#52;
// engine/composer.py _after_chinese_mark)
static bool after_chinese_mark(const std::vector<Token>& toks, size_t end) {
    size_t k = end;
    while (k && toks[k - 1].kind == Kind::Lit && toks[k - 1].raw != " ") --k;
    return k > 0 && k < end && toks[k - 1].kind == Kind::Zh;
}
}  // namespace

std::vector<Token> tokenize(const std::string& raw, const SyllableTable& table, const UserModel* user,
                            const English& english, const std::set<int>& forced, bool after_english,
                            bool digits_as_zhuyin, const std::set<int>& literal, const std::set<int>& chinese,
                            const Fixed* fixed, const Lexicon* lexicon, const std::set<int>* breaks,
                            const std::set<int>* exact, const Fixed* taken, const BigramModel* bigram,
                            const LmScorer* lm, const ustr* sent, size_t context_len, bool marks, bool lit_keys,
                            bool starts, const Picks* picks, const JaMixed* ja) {
    // literal: raw offsets of keys that are always themselves (numpad); fixed: keys shown
    // as picked from the replacement bar (ㄏㄠˇ, clˇ); taken: keys read as a syllable picked
    // from the list (注音自動校正: si3 as ㄋㄧˇ). They cut the text in two.
    struct Cut {
        int a, b;
        const ustr* text;
        const ustr* reading = nullptr;  // (taken)
        int rank = 0;                   // literal, fixed, taken: Python's order
    };
    std::vector<Cut> cuts;
    const int len = static_cast<int>(raw.size());
    for (int p : literal)
        if (p < len) cuts.push_back(Cut{p, p + 1, nullptr});
    if (fixed)
        for (auto& [a, v] : *fixed)
            if (v.first <= len) cuts.push_back(Cut{a, v.first, &v.second, nullptr, 1});
    if (taken)
        for (auto& [a, v] : *taken)
            if (v.first <= len) cuts.push_back(Cut{a, v.first, nullptr, &v.second, 2});
    static const std::set<int> no_breaks;
    const std::set<int>& brk = breaks ? *breaks : no_breaks;
    const std::set<int>& ex = exact ? *exact : no_breaks;
    auto checked = [&](std::vector<Token> toks) {
        return table.autocorrect ? check_corrections(std::move(toks), table, lexicon, user, ex, bigram, lm, sent ? *sent : ustr(),
                                                     context_len, marks, lit_keys, picks)
                                 : toks;
    };
    if (cuts.empty())
        return checked(tokenize_run(raw, table, user, english, forced, after_english, digits_as_zhuyin, chinese,
                                    lexicon, brk, ex, true, starts, ja));
    // sorted like Python's: by (a, b), then in the order given
    std::sort(cuts.begin(), cuts.end(), [](const Cut& x, const Cut& y) {
        if (x.a != y.a) return x.a < y.a;
        if (x.b != y.b) return x.b < y.b;
        return x.rank < y.rank;
    });
    cuts.push_back(Cut{len, len, nullptr});
    std::vector<Token> tokens;
    int start = 0;
    bool spaced = false;
    for (auto& cut : cuts) {
        if (cut.a < start) continue;  // (overlapping cuts: the first one wins)
        if (cut.a > start) {
            std::set<int> f, c, b, e;
            for (int x : forced)
                if (start <= x && x < cut.a) f.insert(x - start);
            for (int x : chinese)
                if (start <= x && x < cut.a) c.insert(x - start);
            for (int x : brk)
                if (start <= x && x < cut.a) b.insert(x - start);
            for (int x : ex)
                if (start <= x && x < cut.a) e.insert(x - start);
            auto part = tokenize_run(raw.substr(start, cut.a - start), table, user, english, f,
                                     after_english && start == 0, digits_as_zhuyin, c, lexicon, b, e, start == 0 || spaced,
                                     starts, ja);
            for (auto& t : part) {
                t.start += start;
                tokens.push_back(std::move(t));
            }
        }
        spaced = false;
        if (cut.a < len) {
            if (cut.reading)
                tokens.push_back(Token{Kind::Zh, raw.substr(cut.a, cut.b - cut.a), *cut.reading, cut.a, "taken"});
            else if (!cut.text)
                tokens.push_back(Token{Kind::En, std::string(1, raw[cut.a]), U(std::string(1, raw[cut.a])), cut.a});
            else {
                tokens.push_back(Token{Kind::Fix, raw.substr(cut.a, cut.b - cut.a), *cut.text, cut.a});
                spaced = word_starts_after(tokens.back());
            }
        }
        start = cut.b;
    }
    return checked(std::move(tokens));
}

// #114: the dictionary's part of phrase_candidates for a reading key, in its order (lookup, then sandhi_lookup's words
// it lacks), the same for a Lexicon all its life: worked out once each - a key's every span of every conversion asked
// again on every key. Kept up to DICTIONARY_CACHE_MAX keys (every span of every sentence typed would pile up), then
// emptied: only phrase_candidates reads it, copying what it gets at once.
constexpr size_t DICTIONARY_CACHE_MAX = 20000;

static const std::vector<Scored>& dictionary_part(const std::vector<ustr>& readings, const ustr& key,
                                                  const Lexicon& lexicon) {
    auto& cache = lexicon.dictionary_cache();
    if (auto it = cache.find(key); it != cache.end()) return it->second;
    if (cache.size() >= DICTIONARY_CACHE_MAX) cache.clear();
    OrderedMap<ustr, double> scored;
    for (auto& [p, s] : lexicon.lookup(readings)) scored.set(p, s);
    // (#47: 不 and 一 change their tone before others - the dictionary writes the changed one (不對 ㄅㄨˊ ㄉㄨㄟˋ), people
    // type the dictionary's own (ㄅㄨˋ, ㄧ): the words with 不 / 一 there are found that way too)
    for (auto& [p, sc] : lexicon.sandhi_lookup(readings)) {
        double* have = scored.find(p);
        scored.set(p, have ? std::max(*have, sc) : sc);
    }
    return cache.emplace(key, std::vector<Scored>(scored.begin(), scored.end())).first->second;
}

std::vector<Scored> phrase_candidates(const std::vector<ustr>& readings, const Lexicon& lexicon, const UserModel* user,
                                      bool names) {
    ustr key = join(readings, U'-');
    std::vector<Scored> out = dictionary_part(readings, key, lexicon);
    // (an OrderedMap's setdefault: the few words added after the dictionary's go at the end, unless already there - found
    // by looking along, no index of the dictionary's words made for them)
    auto setdefault = [&out](const ustr& p, double s) {
        for (auto& [q, _] : out)
            if (q == p) return;
        out.emplace_back(p, s);
    };
    if (user) {
        if (auto* bucket = user->phrases.find(key))
            for (auto& [p, _] : *bucket)
                if (user->phrase_count(key, p) >= 1) setdefault(p, USER_PHRASE_SCORE);
        if (auto it = user->custom.find(key); it != user->custom.end())
            for (auto& p : it->second) setdefault(p, USER_PHRASE_SCORE);
    }
    // well-known people's names, below the dictionary's word of the same sound; after the user's words:
    // a name learned or in 個人詞庫 keeps USER_PHRASE_SCORE (review 2026-11-09)
    if (names)
        if (auto* v = lexicon.names_find(key))
            for (auto& [p, s] : *v) setdefault(p, s);
    bool simplified = user && user->simplified;
    if (simplified)  // 簡體輸出 (#32): the Mainland words the dictionary lacks, Simplified mode only
        for (auto& p : lexicon.script().mainland_for_reading(key)) setdefault(p, USER_PHRASE_SCORE);
    if (user)
        for (auto& [p, s] : out)
            s = s + user->bonus(key, p) + (simplified && lexicon.script().is_mainland(p) ? MAINLAND_BONUS : 0.0);
    std::stable_sort(out.begin(), out.end(), [](const Scored& a, const Scored& b) { return -a.second < -b.second; });
    return out;
}

// #114: phrase_candidates({reading}, lexicon, nullptr) - the dictionary's own candidates for one syllable, the same for
// a Lexicon all its life (nothing of the user's in them, and the dictionary changes only while it is loaded); usual_char,
// single_scores and refine asked for them again on every key, worked out anew each time
static const std::vector<Scored>& plain_candidates(const ustr& reading, const Lexicon& lexicon) {
    auto& cache = lexicon.plain_cache();
    auto it = cache.find(reading);
    if (it == cache.end()) it = cache.emplace(reading, phrase_candidates({reading}, lexicon, nullptr)).first;
    return it->second;  // (a reference into an unordered_map stays good as it grows)
}

constexpr double SINGLE_EDGE = 2.0;  // a learned single character's bonus, less this, halved: its edge over its homophones
constexpr double STRONG_PICKS = 5;   // picked this often (or in the personal dictionary), a homophone goes into words too (3: 記 into 國際)
constexpr double VARIANT_PAIR = -2.0;  // ...into a cohesive word only beside a neighbour it precedes or follows this often in
                                      // the corpus (log10: 她說 -1.63; not 字由 -2.88 for 自由, 現像 -2.35, 其她 -3.88)

// (char, unigram) for one syllable, with what the user taught counted only against its homophones.
// The order among them stays (線 picked for ㄒㄧㄢˋ still comes first), but the place as a whole
// stays a little above its most common character, not the whole learned bonus above it: several
// such places together would otherwise outvote a word (線 + 在 over 現在, 務 + 會 over 誤會). The
// usual character picked often (不 for ㄅㄨˋ) gets no edge at all: 不 + 治 is not 佈置.
static ustr usual_char(const ustr& reading, const Lexicon& lexicon);

static void single_scores(const ustr& reading, std::vector<std::pair<ustr, double>>& scored, const Lexicon& lexicon,
                          const UserModel& user, const BigramModel* bigram) {
    if (scored.empty()) return;
    const auto& plain = plain_candidates(reading, lexicon);
    double best = USER_PHRASE_SCORE;
    for (size_t k = 0; k < plain.size() && k < PER_SPAN; ++k) {
        double u = corpus_unigram(bigram, lexicon, plain[k].first, plain[k].second);
        if (k == 0 || u > best) best = u;
    }
    size_t top = 0;
    for (size_t k = 1; k < scored.size(); ++k)
        if (scored[k].second > scored[top].second) top = k;
    // (only for the personal dictionary: a pick counts picked_weight in the scores already, and the
    // whole learned bonus here let 話 + 出 outvote 畫出 again)
    auto mine = user.custom.find(reading);
    bool custom = mine != user.custom.end() &&
                  std::find(mine->second.begin(), mine->second.end(), scored[top].first) != mine->second.end();
    double edge = scored[top].first == usual_char(reading, lexicon) || !custom
                      ? 0.0
                      : std::max(0.0, user.bonus(reading, scored[top].first) - SINGLE_EDGE) / 2;
    double shift = std::max(0.0, scored[top].second - (best + edge));
    for (auto& [p, u] : scored) u -= shift;
}

using Options = std::map<std::pair<int, int>, std::vector<std::pair<ustr, double>>>;

// the dictionary's first character for this syllable (不 for ㄅㄨˋ, 他 for ㄊㄚ)
static ustr usual_char(const ustr& reading, const Lexicon& lexicon) {
    const auto& cands = plain_candidates(reading, lexicon);
    return cands.empty() ? ustr() : cands[0].first;
}

static bool in_custom(const ustr& reading, const ustr& ch, const UserModel& user) {
    auto it = user.custom.find(reading);
    return it != user.custom.end() && std::find(it->second.begin(), it->second.end(), ch) != it->second.end();
}

// The user writes ch for this syllable for good: in the personal dictionary, or picked
// STRONG_PICKS times and at least twice as often as the syllable's usual character (妳 10 times,
// 你 never: yes; 妳 5 times, 你 4: no - one pick more must not turn every 你 into 妳).
static bool strongly_picked(const ustr& reading, const ustr& ch, const UserModel& user, const Lexicon& lexicon) {
    if (in_custom(reading, ch, user)) return true;
    double n = user.phrase_count(reading, ch);
    if (n < STRONG_PICKS) return false;
    ustr usual = usual_char(reading, lexicon);
    return ch == usual || n >= 2 * user.phrase_count(reading, usual);
}

// log10(1 + times picked): a character picked counts this, more the more often
static double picked_weight(const ustr& reading, const ustr& ch, const UserModel& user) {
    double n = user.phrase_count(reading, ch);
    return n >= 1 ? std::log10(1 + n) : 0.0;  // (one faded below a whole pick: nothing, as in bonus)
}

// What the user taught of a character for a place left to it in a sentence: the personal
// dictionary in full, a pick picked_weight however often - 輸 picked once would take every ㄕㄨ on
// its own (書) whatever the words around; picks pile up where something would not stay (載 23 times
// before 下載 was learned, 繪 36 for 重繪), and in full they took every 在 and 會 (a user's picks:
// 73% of sentences right without them, 48% with, 70% so, 66.7% with strongly_picked in full). A
// place is the user's for good through the personal dictionary; a pick beside a character, through
// learn_pairs.
static double place_weight(const ustr& reading, const ustr& ch, const UserModel& user) {
    return in_custom(reading, ch, user) ? user.bonus(reading, ch) : picked_weight(reading, ch, user);
}

// What the user taught of a character for a syllable, as it counts in a word: in full if the user
// writes it for good (strongly_picked: 謝謝妳), else picked_weight - not the whole learned bonus,
// which made a character picked a few times take its syllable in every word around (國際 written
// 國記, 旗艦 歧見). A place left to one character: place_weight.
static double single_weight(const ustr& reading, const ustr& ch, const UserModel& user, const Lexicon& lexicon) {
    return strongly_picked(reading, ch, user, lexicon) ? user.bonus(reading, ch) : picked_weight(reading, ch, user);
}

// How much more the user picks ch than the syllable's usual character: what of a learned character
// goes into words. 妳 picked, 你 not: all of it (謝謝妳); the usual character itself, or one picked
// no more than it (舊 and 就 once each): none (全部 stays, not 全不; 就是, not 舊式).
static double preference(const ustr& reading, const ustr& ch, const Lexicon& lexicon, const UserModel& user) {
    ustr usual = usual_char(reading, lexicon);
    if (ch == usual) return 0.0;
    return std::max(0.0, single_weight(reading, ch, user, lexicon) -
                             (usual.empty() ? 0.0 : single_weight(reading, usual, user, lexicon)));
}

// The character the user writes for this syllable for good: first among its homophones, and in
// the personal dictionary or picked STRONG_PICKS times (one pick of 線 is not), and preferred to
// the syllable's usual character (not 不 for ㄅㄨˋ: picking it says nothing about 部).
static std::optional<char32_t> strong_homophone(const ustr& reading, const Lexicon& lexicon, const UserModel& user) {
    auto cands = phrase_candidates({reading}, lexicon, &user);
    if (cands.empty() || cands[0].first.size() != 1) return std::nullopt;
    const ustr& p = cands[0].first;
    if (strongly_picked(reading, p, user, lexicon) && preference(reading, p, lexicon, user) > 0) return p[0];
    return std::nullopt;
}

// Whether repick may offer variant, the word with the user's strong homophones put in: it takes
// the word's own score and the homophones' bonus on top, so whatever it is it wins (字己 for 自己
// with 字 picked 6 times). Only one the user picked (repick then keeps the one picked more), or,
// the word not picked either, one whose characters put in are each next to a neighbour in the
// corpus (她 before 說: 她說; never 字 before 己, 方 before 像) - and, in a cohesive word (自由, 現象,
// 其他: cohesive), often enough (VARIANT_PAIR): 字 before 由 and 現 before 像 are in the corpus,
// across words (文字由, 出現像), and made 字由 of every 自由.
namespace { bool cohesive(const BigramModel& bigram, const ustr& phrase); }
constexpr double VARIANT_SHARE = 0.2;  // (#47) of the words with a character, written with its homophone too: a variant

static bool variant_is_written(const ustr& key, const ustr& phrase, const ustr& variant, const UserModel& user,
                               const BigramModel* bigram, const Lexicon& lexicon) {
    if (user.bonus(key, variant)) return true;
    if (user.bonus(key, phrase) || !bigram) return false;
    // (#47: a written form the dictionary does not have is made only with a homophone that is the other's variant - in
    // the dictionary, words with one have the other written too (你/妳: 你們 妳們, 謝謝你 謝謝妳: 31%; 他/她 32%) - or
    // one of the personal dictionary; 頁 picked 5 times for 網頁 made 專業 專頁 (業/頁: 0%; 時/實 2%, 是/事 4%))
    {
        std::vector<ustr> rds = split(key, U'-');
        for (size_t j = 0; j < variant.size(); ++j) {
            if (variant[j] == phrase[j]) continue;
            auto it = user.custom.find(rds[j]);
            bool mine = it != user.custom.end() &&
                        std::find(it->second.begin(), it->second.end(), ustr(1, variant[j])) != it->second.end();
            if (!mine && lexicon.variant_share(phrase[j], variant[j]) < VARIANT_SHARE) return false;
        }
    }
    int word = -1;  // (whether phrase is cohesive, worked out once if needed)
    for (size_t j = 0; j < variant.size(); ++j) {
        if (variant[j] == phrase[j]) continue;
        ustr ch(1, variant[j]);
        std::optional<double> best;
        if (j > 0) best = bigram->logp(ustr(1, variant[j - 1]), ch);
        if (j + 1 < variant.size()) {
            auto r = bigram->logp(ch, ustr(1, variant[j + 1]));
            if (r && (!best || *r > *best)) best = r;
        }
        if (!best) return false;
        if (*best < VARIANT_PAIR) {
            // (a word the corpus never counted is held to it too: one pair across words let 像 into
            // 逆向公車, 字 into 撫躬自問 - review 2026-11-09)
            if (word < 0) word = !bigram->unigram(phrase) || cohesive(*bigram, phrase) ? 1 : 0;
            if (word) return false;
        }
    }
    return true;
}

// The words are where single_scores let them be; now each takes, among the ways the dictionary
// writes the same syllables, the one with the homophones the user picked and the words on either
// side: 妳 for someone who writes 妳, alone or inside 謝謝妳 (the dictionary has both 謝謝你 and
// 謝謝妳). Only written forms the dictionary or the user has: 線在 is never made. A place left to
// one character takes its homophone with what the user taught of it (in a sentence a pick counts
// little: picked_weight; on its own the whole learned bonus); inside a word, a homophone the
// user prefers for good (strong_homophone) takes the place of the dictionary's (她說 for someone
// with 她 in the personal dictionary, though it has only 他說), unless the user picks the
// dictionary's one for good too (始 in 開始, with 使 picked as often). A word the user picked from
// the list stays as picked (開駛).
// keep: a path of the n-best (長句選字加強): each place keeps its phrase unless the user prefers
// another one (its characters, or the single character, carry more of what the user taught).
// (Else the context model's own choice would come back each time: 肌肉 for 雞肉 in 炸雞的雞肉,
// and the language model would never see the other.)
// What repick looks up of each syllable, kept while the user's data stays the same (the paths
// of one convert share their syllables)
struct RepickMemo {
    std::unordered_map<ustr, ustr> usual;                          // usual_char
    std::unordered_map<ustr, std::optional<char32_t>> strong;      // strong_homophone
};

static void repick(std::vector<Segment>& path, const std::vector<ustr>& readings, const Lexicon& lexicon,
                   const Options& options, const Options& full, const UserModel& user, const BigramModel* bigram,
                   const std::optional<ustr>& prev_word, const std::map<std::pair<int, int>, ustr>& overrides,
                   bool keep = false, RepickMemo* memo = nullptr) {
    RepickMemo own_memo;
    RepickMemo& m = memo ? *memo : own_memo;
    auto& strong = m.strong;
    // what the user prefers of each character: 謝謝妳 over 謝謝你; not 全不 for 全部 (preference)
    auto pref = [&](int at, char32_t c) {
        const ustr& reading = readings[at];
        auto u = m.usual.find(reading);
        if (u == m.usual.end()) u = m.usual.emplace(reading, usual_char(reading, lexicon)).first;
        ustr ch(1, c);
        if (ch == u->second) return 0.0;
        return std::max(0.0, single_weight(reading, ch, user, lexicon) -
                                 (u->second.empty() ? 0.0 : single_weight(reading, u->second, user, lexicon)));
    };
    // (#113, the user 2026-12-01: given the phrase, a homophone word gets the preference only when every character it
    // writes otherwise is one the user prefers - 謝謝妳 for 謝謝你; not 加里 for 家裡 with 加 picked: 里 - engine/composer.py)
    auto char_bonus = [&](int i, const ustr& p, const ustr* phrase = nullptr) {
        if (phrase && p != *phrase && phrase->size() == p.size())
            for (size_t j = 0; j < p.size(); ++j)
                if (p[j] != (*phrase)[j] &&
                    !(pref(i + static_cast<int>(j), p[j]) > pref(i + static_cast<int>(j), (*phrase)[j])))
                    return 0.0;
        double b = 0;
        for (size_t j = 0; j < p.size(); ++j) b += pref(i + static_cast<int>(j), p[j]);
        return b;
    };
    for (size_t k = 0; k < path.size(); ++k) {
        int i = path[k].start, l = path[k].length;
        const ustr phrase = path[k].phrase;
        bool picked = false;  // (what the user picked stays)
        for (auto& [span, _] : overrides)
            if (span.first < i + l && i < span.first + span.second) picked = true;
        if (picked) continue;
        std::vector<std::pair<ustr, double>> cands;
        if (auto f = full.find({i, l}); f != full.end()) {
            cands = f->second;
        } else if (auto o = options.find({i, l}); l > 1 && o != options.end()) {
            ustr key = join(std::vector<ustr>(readings.begin() + i, readings.begin() + i + l), U'-');
            for (auto& [p, u] : o->second)
                cands.emplace_back(p, static_cast<int>(p.size()) == l ? u + char_bonus(i, p, &phrase) : u);
            // (a name of data/names.txt is written as listed: 像 picked for good made 日向雛田 日像雛田,
            // 相馬直樹 像馬直樹 - reported 2026-11-09)
            bool name = false;
            if (auto* v = lexicon.names_find(key))
                for (auto& [p, _] : *v)
                    if (p == phrase) name = true;
            if (static_cast<int>(phrase.size()) == l && !name) {
                ustr variant = phrase;
                for (int j = 0; j < l; ++j) {
                    auto s = strong.find(readings[i + j]);
                    if (s == strong.end()) s = strong.emplace(readings[i + j], strong_homophone(readings[i + j], lexicon, user)).first;
                    if (s->second && !strongly_picked(readings[i + j], ustr(1, phrase[j]), user, lexicon))
                        variant[j] = *s->second;
                }
                bool known = false;
                for (auto& [p, _] : cands)
                    if (p == variant) known = true;
                if (variant != phrase && !known && variant_is_written(key, phrase, variant, user, bigram, lexicon)) {
                    double u = 0;
                    for (auto& [p, pu] : o->second)
                        if (p == phrase) {
                            u = pu;
                            break;
                        }
                    cands.emplace_back(variant, u + char_bonus(i, variant, &phrase));
                }
            }
            // of two words the user picked, the one picked more, not the homophones' bonus: 他說 and
            // 她說 picked as often stay 他說; a word not picked competes as before (我再 for a 我在
            // picked once in 我再來; one in the personal dictionary always)
            double own = user.bonus(key, phrase);
            std::vector<std::pair<ustr, double>> kept;
            for (auto& c : cands) {
                double b = c.first == phrase || in_custom(key, c.first, user) ? 0 : user.bonus(key, c.first);
                if (!(b > 0 && b <= own)) kept.push_back(c);
            }
            cands = std::move(kept);
        } else {
            continue;
        }
        if (keep) {
            // how much of what the user taught p carries
            bool single = full.count({i, l}) > 0;
            auto taught = [&](const ustr& p) {
                if (single) return user.bonus(readings[i], p);
                return static_cast<int>(p.size()) == l ? char_bonus(i, p) : 0.0;
            };
            double own = taught(phrase);
            std::vector<std::pair<ustr, double>> kept;
            for (auto& c : cands)
                if (c.first == phrase || taught(c.first) > own) kept.push_back(c);
            cands = std::move(kept);
        }
        std::optional<ustr> prev = k ? std::optional<ustr>(path[k - 1].phrase) : prev_word;
        const ustr* after = nullptr;
        double after_u = 0;
        if (k + 1 < path.size()) {
            after = &path[k + 1].phrase;
            for (auto& [p, u] : options.at({path[k + 1].start, path[k + 1].length}))
                if (p == *after) {
                    after_u = u;
                    break;
                }
        }
        ustr best = phrase;
        std::optional<double> best_score;
        for (auto& [p, u] : cands) {
            double score = edge(lexicon, readings, k == 0, bigram, prev, i, l, p, u);
            if (after)
                score += edge(lexicon, readings, false, bigram, p, path[k + 1].start, path[k + 1].length, *after, after_u);
            if (!best_score || score > *best_score) {
                best = p;
                best_score = score;
            }
        }
        path[k].phrase = best;
    }
}

namespace {

struct Node {
    int i, l;
    ustr phrase;
    std::shared_ptr<Node> parent;
};
struct PathState {
    double score;
    std::shared_ptr<Node> path;
};
using Key = std::optional<ustr>;
struct KeyHash {
    size_t operator()(const Key& k) const { return k ? UstrHash()(*k) + 1 : 0; }  // (#114: UstrHash, only finds)
};
// convert's beam search: {last phrase: (score, path)} at the end, and the options it chose from
struct Search {
    OrderedMap<Key, PathState, KeyHash> ends;
    Options options;
    Options full;  // (i, 1) -> (char, unigram) before single_scores: to choose among homophones
};

std::vector<Segment> segments_of(std::shared_ptr<Node> node) {
    std::vector<Segment> out;
    for (; node; node = node->parent) out.push_back(Segment{node->i, node->l, node->phrase});
    std::reverse(out.begin(), out.end());
    return out;
}

ustr text_of(const std::vector<Segment>& path) {
    ustr text;
    for (auto& seg : path) text += seg.phrase;
    return text;
}

// the weight (the model's own, a version 2 file, #41; else LM_WEIGHT) * the model's log10 probability of the text
// the weight of the model's log10 probability: the model's own (a version 2 file, #41), else LM_WEIGHT (engine/composer.py
// _lm_weight)
static double lm_weight(const LmScorer& lm) {
    const double own = lm.model().lm_weight();
    return own >= 0 ? own : LM_WEIGHT;
}

double lm_term(const LmScorer& lm, const ustr& text, const std::vector<ustr>& readings) {
    return lm_weight(lm) * (static_cast<double>(lm.text_score(text, readings)) / (1024 * LN10));
}

// phrase occurs in the corpus far more often than its characters would meet by chance
// (WORD_COHESION); a phrase or character the corpus never counted is not
bool cohesive(const BigramModel& bigram, const ustr& phrase) {
    auto whole = bigram.unigram(phrase);
    if (!whole) return false;
    double chars = 0.0;
    for (char32_t ch : phrase) {
        auto u = bigram.unigram(ustr(1, ch));
        if (!u) return false;
        chars += *u;
    }
    return *whole - chars >= WORD_COHESION;
}

// WORD_BONUS * the characters of the path inside cohesive phrases of 2+ syllables
double word_term(const std::vector<Segment>& path, const BigramModel* bigram) {
    if (!bigram) return 0.0;
    int chars = 0;
    for (auto& seg : path)
        if (seg.length > 1 && cohesive(*bigram, seg.phrase)) chars += seg.length;
    return WORD_BONUS * chars;
}

}  // namespace

// What the user taught of the words inside phrase (起來 learned, inside 講起來): the best sum of the
// bonuses of shorter words of 2+ characters in it, at their own readings and not overlapping, less
// what phrase carries itself. Split, those words carry their bonus; whole, the word did not, so a
// word learned once cut every longer one around it (講｜起來), and the character left alone was
// chosen without the word (獎 picked once: 獎起來).
// inherited_bonus before what phrase carries itself is taken off (len(phrase) == len(rds) >= 3)
static double inherited_best(const std::vector<ustr>& rds, const ustr& phrase, const UserModel& user) {
    const int n = static_cast<int>(phrase.size());
    std::vector<double> best(n + 1, 0.0);
    for (int b = 1; b <= n; ++b) {
        best[b] = best[b - 1];
        for (int a = 0; a < b - 1; ++a) {
            if (b - a < n) {
                double w = user.bonus(join(std::vector<ustr>(rds.begin() + a, rds.begin() + b), U'-'), phrase.substr(a, b - a));
                if (w != 0.0 && best[a] + w > best[b]) best[b] = best[a] + w;
            }
        }
    }
    return best[n];
}

static double inherited_bonus(const std::vector<ustr>& rds, const ustr& phrase, const UserModel& user) {
    const int n = static_cast<int>(phrase.size());
    if (n < 3 || n != static_cast<int>(rds.size())) return 0.0;
    return std::max(0.0, inherited_best(rds, phrase, user) - user.bonus(join(rds, U'-'), phrase));
}

// pick_bonus: what a phrase gets for each pick it writes (run_score: none, #60; engine/composer.py _search)
// how many writings of reading_key the user learned (a whole pick at least, UserModel::learned)
static int learned_writings(const UserModel& user, const ustr& key) {
    int count = 0;
    if (auto* bucket = user.phrases.find(key))
        for (auto& [_, c] : *bucket)
            if (c >= 1) ++count;
    return count;
}

// some reading of two syllables or more, starting after the first syllable, has two writings or more learned (再做 4,
// 在做 1): convert's E'' (#99) can apply only there (engine/composer.py _split_memory)
static bool split_memory(const std::vector<ustr>& readings, const UserModel& user) {
    // (the key grown a syllable at a time, as join would make it: every convert asks, and copying and joining the
    // syllables afresh for each length was about a third of the time 3.3.2 added to a key with 長句選字加強 off - #106,
    // measured 2026-12-02)
    const int n = static_cast<int>(readings.size());
    ustr key;
    for (int i = 1; i < n - 1; ++i) {
        key = readings[i];
        for (int l = 2; l <= std::min(MAX_PHRASE_LEN, n - i); ++l) {
            key.push_back(U'-');
            key += readings[i + l - 1];
            if (learned_writings(user, key) > 1) return true;
        }
    }
    return false;
}

// convert's cut (#99 E''): the run without the memory - inside: 1 for a syllable inside one of its words; chars: its
// character at each syllable (0 where its word is not one character a syllable); amb: 1 for a syllable of inside where a
// reading with two writings learned starts (findings #412) - engine/composer.py _Cut
struct Cut {
    std::vector<char> inside;
    std::vector<char32_t> chars;
    std::vector<char> amb;
};

static Search search(const std::vector<ustr>& readings, const Lexicon& lexicon, const UserModel* user,
                     const std::map<std::pair<int, int>, ustr>& overrides, const BigramModel* bigram,
                     const std::optional<ustr>& prev_word, std::optional<bool> alone_ = std::nullopt, bool bare = false,
                     std::optional<char32_t> lead = std::nullopt, double pick_bonus = 1000.0, bool apart = false,
                     const Cut* cut = nullptr) {
    // beam search over (position, previous phrase) so that context counts; alone: the syllable is
    // all that is typed (none: a run of one syllable). bare: a syllable with no character is
    // written as its zhuyin (NO_CHAR_SCORE) instead of ending every path there. cut: the run without the memory
    // (convert's E'', #99)
    const int n = static_cast<int>(readings.size());
    const bool alone = alone_ ? *alone_ : n == 1;
    std::vector<std::optional<std::pair<int, int>>> locked(n);
    for (auto& [span, _] : overrides)
        for (int k = span.first; k < span.first + span.second; ++k)
            if (0 <= k && k < n) locked[k] = span;

    Search out;
    Options& options = out.options;
    Options& full = out.full;
    for (int i = 0; i < n; ++i) {
        for (int l = 1; l <= std::min(MAX_PHRASE_LEN, n - i); ++l) {
            std::pair<int, int> span{i, l};
            auto ov = overrides.find(span);
            // a phrase may not cut through a user-picked span; one around it must have what was
            // picked (天 picked again in 今天: still 今天, not 金 + 天; 不 in 部隊: 不 + 對)
            std::set<std::pair<int, int>> inside;
            for (int k = i; k < i + l; ++k)
                if (locked[k]) inside.insert(*locked[k]);
            if (ov == overrides.end()) {
                bool crosses = false;
                for (auto [a, b] : inside)
                    if (a < i || a + b > i + l) crosses = true;
                if (crosses) continue;
            }
            auto cands = phrase_candidates(std::vector<ustr>(readings.begin() + i, readings.begin() + i + l), lexicon, user,
                                           true);
            if (ov != overrides.end()) {
                std::vector<Scored> kept;
                for (auto& [p, s] : cands)
                    if (p == ov->second) kept.emplace_back(p, s + pick_bonus);
                cands = std::move(kept);
            } else if (!inside.empty()) {
                std::vector<Scored> kept;
                for (auto& [p, s] : cands) {
                    bool has = static_cast<int>(p.size()) == l;
                    for (auto [a, b] : inside)
                        if (has && p.substr(a - i, b) != overrides.at({a, b})) has = false;
                    if (has) kept.emplace_back(p, s + pick_bonus * static_cast<double>(inside.size()));
                }
                cands = std::move(kept);
            } else if (l >= 3 && user) {
                std::vector<ustr> rds(readings.begin() + i, readings.begin() + i + l);
                for (auto& [p, s] : cands) s = s + inherited_bonus(rds, p, *user);
                std::stable_sort(cands.begin(), cands.end(), [](const Scored& a, const Scored& b) { return -a.second < -b.second; });
            }
            if (!cands.empty() && l == 1 && user && ov == overrides.end()) {
                // a place left to one character: the corpus's score of each, then what the user
                // taught of it - typed on its own the whole bonus, in a sentence place_weight
                const ustr& r = readings[i];
                auto& opt = options[span];
                for (size_t k = 0; k < cands.size() && k < PER_SPAN; ++k) {
                    const ustr& p = cands[k].first;
                    double b = user->bonus(r, p);
                    opt.emplace_back(p, corpus_unigram(bigram, lexicon, p, cands[k].second - b) +
                                            (alone || (apart && user->phrase_count(r, p) >= STRONG_PICKS)
                                                 ? b
                                                 : place_weight(r, p, *user)));
                }
                full[span] = opt;
                single_scores(r, opt, lexicon, *user, bigram);
            } else if (!cands.empty()) {
                auto& opt = options[span];
                for (size_t k = 0; k < cands.size() && k < PER_SPAN; ++k)
                    opt.emplace_back(cands[k].first, corpus_unigram(bigram, lexicon, cands[k].first, cands[k].second));
                if (user && l >= 2) {
                    // (#47: of two words of these syllables the user picked, the one picked clearly less - half as often
                    // and two picks fewer (部隊 1, 不對 4) - goes below the other when its own picks put it ahead: held
                    // down, never under its score before its picks, so picking a word never makes it lose, alone or in a
                    // sentence (代表 after 戴錶 3 times; 我們的關注 after 關住 3 times); picks close together leave it to
                    // the corpus and the sentence (試用 5, 是用 3); a word never picked keeps its place - engine/composer.py)
                    ustr key = join(std::vector<ustr>(readings.begin() + i, readings.begin() + i + l), U'-');
                    struct Picked {
                        ustr p;
                        double u, cnt, before;
                    };
                    std::vector<Picked> picked;
                    for (auto& [p, u] : opt)
                        if (user->learned(key, p)) picked.push_back({p, u, user->phrase_count(key, p), 0.0});
                    if (picked.size() >= 2) {
                        // each one's unigram had it never been picked, made as it was: its picks out of the bonus
                        // (個人詞庫 kept), the inherited bonus as it would be then, the corpus again (engine/composer.py)
                        bool inherits = l >= 3 && ov == overrides.end() && inside.empty();
                        std::vector<ustr> rds(readings.begin() + i, readings.begin() + i + l);
                        for (auto& b : picked) {
                            double s = 0.0;
                            for (size_t k = 0; k < cands.size() && k < PER_SPAN; ++k)
                                if (cands[k].first == b.p) {
                                    s = cands[k].second;
                                    break;
                                }
                            double own = user->pick_bonus(key, b.p), bonus = user->bonus(key, b.p);
                            if (inherits && static_cast<int>(b.p.size()) == l) {  // (inherited_bonus: the others get nothing)
                                double best = inherited_best(rds, b.p, *user);
                                s = s - own - std::max(0.0, best - bonus) + std::max(0.0, best - (bonus - own));
                            } else {
                                s = s - own;
                            }
                            b.before = corpus_unigram(bigram, lexicon, b.p, s);
                        }
                        // (most picked first: a word over this one is held already - 適用 5 over 是用 2 over 試用 1
                        // keeps them in that order)
                        std::vector<const Picked*> order;
                        for (auto& b : picked) order.push_back(&b);
                        std::stable_sort(order.begin(), order.end(),
                                         [](const Picked* x, const Picked* y) { return x->cnt > y->cnt; });
                        std::unordered_map<ustr, double> held;
                        auto now = [&](const Picked& a) {
                            auto it = held.find(a.p);
                            return it != held.end() ? it->second : a.u;
                        };
                        for (const Picked* b : order) {
                            std::optional<double> over;
                            for (auto& a : picked) {
                                double au = now(a);
                                if (a.cnt >= 2 * b->cnt && a.cnt - b->cnt >= 2 && au > b->before && (!over || au < *over))
                                    over = au;
                            }
                            if (over) held[b->p] = std::max(b->before, std::min(b->u, *over - 0.01));
                        }
                        for (auto& [p, u] : opt)
                            if (auto it = held.find(p); it != held.end()) u = it->second;
                    }
                }
                // (the picks' part of a word taken off: its own picks and, for 3 syllables or more, what it inherits of
                // the learned words inside it (inherited_bonus, in its candidate score: findings #415); a word of 個人詞庫
                // keeps its own; keep: a writing left as is - engine/composer.py _picked_part)
                auto unpick = [&](const ustr& key, const ustr* keep) {
                    std::vector<ustr> rds(readings.begin() + i, readings.begin() + i + l);
                    for (auto& [p, u] : opt) {
                        if (user->pick_bonus(key, p) <= 0 || (keep && p == *keep)) continue;  // (a learned word only)
                        double own = user->pick_bonus(key, p) + (l >= 3 ? inherited_bonus(rds, p, *user) : 0.0);
                        for (size_t k = 0; k < cands.size() && k < PER_SPAN; ++k)
                            if (cands[k].first == p) {
                                u = corpus_unigram(bigram, lexicon, p, cands[k].second - own);
                                break;
                            }
                    }
                };
                if (user && l >= 2 && cut && cut->inside[i] && ov == overrides.end() && inside.empty()) {
                    // (#99 E'': it starts inside a word the run has without the memory and the memory holds two writings
                    // of the reading or more (再做 4, 在做 1) - no pick bonus here, the context decides - engine/composer.py)
                    ustr key = join(std::vector<ustr>(readings.begin() + i, readings.begin() + i + l), U'-');
                    if (learned_writings(*user, key) > 1) unpick(key, nullptr);
                }
                if (user && l >= 2 && cut && ov == overrides.end() && inside.empty()) {
                    // (findings #412: a learned word reaching such a place from the left - 你再 over 你在｜做什麼 with
                    // 再做／在做 learned - gets no pick bonus either, unless it is what the run without the memory writes
                    // there, between that run's word boundaries (findings #414: 現在 of 現在｜做事 keeps its own; 現在做,
                    // ending inside 做事, does not) - engine/composer.py)
                    bool reaches = false;
                    for (int q = i + 1; q < i + l; ++q)
                        if (cut->amb[q]) reaches = true;
                    if (reaches) {
                        ustr key = join(std::vector<ustr>(readings.begin() + i, readings.begin() + i + l), U'-');
                        bool same = !cut->inside[i] && (i + l >= n || !cut->inside[i + l]);
                        // (0 where that run's word is not one character a syllable: no writing matches it, findings #418)
                        ustr written(cut->chars.begin() + i, cut->chars.begin() + i + l);
                        unpick(key, same ? &written : nullptr);
                    }
                }
            } else if (bare && l == 1 && ov == overrides.end() && inside.empty()) {
                options[span].emplace_back(readings[i], NO_CHAR_SCORE);
            }
            if (lead && i == 0 && ov == overrides.end() && inside.empty())
                // (right after an English word: the character usually there, alone or starting a word - CP值, T恤)
                for (Options* o : {&options, &full})
                    if (auto it = o->find(span); it != o->end())
                        for (auto& [p, u] : it->second)
                            if (!p.empty() && p[0] == *lead) u += LEAD_BONUS;
        }
    }
    std::vector<OrderedMap<Key, PathState, KeyHash>> states(n + 1);
    states[0].set(prev_word, PathState{0.0, nullptr});
    for (int i = 0; i < n; ++i) {
        if (states[i].empty()) continue;
        std::vector<std::pair<Key, PathState>> beam(states[i].begin(), states[i].end());
        std::stable_sort(beam.begin(), beam.end(), [](auto& a, auto& b) { return -a.second.score < -b.second.score; });
        if (beam.size() > BEAM) beam.resize(BEAM);
        for (int l = 1; l <= std::min(MAX_PHRASE_LEN, n - i); ++l) {
            auto it = options.find({i, l});
            if (it == options.end()) continue;
            auto& nxt = states[i + l];
            for (auto& [phrase, unigram] : it->second) {
                const double share = edge_share(lexicon, readings, bigram, i, l, phrase, unigram);  // (once a candidate)
                // the one kept: the best, the first of equals - what is there, then the beam in order (#114: found first,
                // its path made once, not each time one did better)
                const Key key(phrase);
                const PathState* cur = nxt.find(key);
                bool have = cur != nullptr;
                double best = have ? cur->score : 0.0;
                const PathState* from = nullptr;
                for (auto& [prev, st] : beam) {
                    double c = st.score + edge_with(i == 0, bigram, prev, phrase, unigram, share);
                    if (!have || c > best) {
                        have = true;
                        best = c;
                        from = &st;
                    }
                }
                if (from) nxt.set(key, PathState{best, std::make_shared<Node>(Node{i, l, phrase, from->path})});
            }
        }
    }
    out.ends = std::move(states[n]);
    return out;
}

// The n best paths with distinct texts [(score, path)], best first: search's beam, but k paths
// kept for each (position, last phrase) instead of one (the beam's ends differ only in their last
// phrase: a choice in the middle of the sentence never comes up again). options as search gives
// them (the user's bonuses and picks in).
static std::vector<std::pair<double, std::vector<Segment>>> nbest(const std::vector<ustr>& readings, const Lexicon& lexicon,
                                                                  const Options& options, const BigramModel* bigram,
                                                                  const std::optional<ustr>& prev_word, size_t k,
                                                                  size_t n) {
    const int len = static_cast<int>(readings.size());
    using Hyps = std::vector<PathState>;  // best first, at most k
    auto by_score = [](const PathState& a, const PathState& b) { return -a.score < -b.score; };
    std::vector<OrderedMap<Key, Hyps, KeyHash>> states(len + 1);
    states[0].set(prev_word, Hyps{PathState{0.0, nullptr}});
    // (#114) a hypothesis reached, before its path is made: its score and the one it goes on from
    struct Fresh {
        double score;
        const PathState* from;
    };
    std::vector<Fresh> fresh;
    std::vector<size_t> order;
    for (int i = 0; i < len; ++i) {
        if (states[i].empty()) continue;
        std::vector<const std::pair<Key, Hyps>*> beam;
        for (auto& item : states[i]) beam.push_back(&item);
        std::stable_sort(beam.begin(), beam.end(),
                         [](auto* a, auto* b) { return -a->second.front().score < -b->second.front().score; });
        if (beam.size() > BEAM) beam.resize(BEAM);
        for (int l = 1; l <= std::min(MAX_PHRASE_LEN, len - i); ++l) {
            auto it = options.find({i, l});
            if (it == options.end()) continue;
            auto& nxt = states[i + l];
            for (auto& [phrase, unigram] : it->second) {
                Hyps& lst = nxt[Key(phrase)];
                const double share = edge_share(lexicon, readings, bigram, i, l, phrase, unigram);  // (once a candidate)
                fresh.clear();
                for (auto* item : beam) {
                    double t = edge_with(i == 0, bigram, item->first, phrase, unigram, share);
                    for (auto& h : item->second) fresh.push_back(Fresh{h.score + t, &h});
                }
                // the best k of lst and then the fresh ones, in that order, stably by score - as when each was added to
                // lst and lst sorted - and a path made only for each fresh one kept (#114: a path for every one, most
                // thrown away at once, was a sixth of a key's time with 長句選字加強 on)
                const size_t old = lst.size();
                auto score_of = [&](size_t x) { return x < old ? lst[x].score : fresh[x - old].score; };
                order.resize(old + fresh.size());
                for (size_t x = 0; x < order.size(); ++x) order[x] = x;
                std::stable_sort(order.begin(), order.end(),
                                 [&](size_t a, size_t b) { return -score_of(a) < -score_of(b); });
                if (order.size() > k) order.resize(k);
                Hyps kept;
                kept.reserve(order.size());
                for (size_t x : order) {
                    if (x < old)
                        kept.push_back(std::move(lst[x]));
                    else
                        kept.push_back(PathState{fresh[x - old].score,
                                                 std::make_shared<Node>(Node{i, l, phrase, fresh[x - old].from->path})});
                }
                lst = std::move(kept);
            }
        }
    }
    Hyps all;
    for (auto& [_, lst] : states[len]) all.insert(all.end(), lst.begin(), lst.end());
    std::stable_sort(all.begin(), all.end(), by_score);
    std::vector<std::pair<double, std::vector<Segment>>> out;
    std::unordered_set<ustr> seen;
    for (auto& h : all) {
        auto path = segments_of(h.path);
        if (seen.insert(text_of(path)).second) {
            out.emplace_back(h.score, std::move(path));
            if (out.size() >= n) break;
        }
    }
    return out;
}

std::optional<double> run_score(const std::vector<ustr>& readings, const Lexicon& lexicon, const UserModel* user,
                                const BigramModel* bigram, const std::map<std::pair<int, int>, ustr>& overrides) {
    Search found = search(readings, lexicon, user, overrides, bigram, std::nullopt, std::nullopt, false, std::nullopt,
                          0.0);
    std::optional<double> best;
    for (auto& [_, st] : found.ends)
        if (!best || st.score > *best) best = st.score;
    return best;
}

// phrase is in the personal dictionary under this reading key, or the user picked it (learned)
static bool taught(const ustr& key, const ustr& phrase, const UserModel* user) {
    if (!user) return false;
    if (auto it = user->custom.find(key);
        it != user->custom.end() && std::find(it->second.begin(), it->second.end(), phrase) != it->second.end())
        return true;
    return user->learned(key, phrase);
}

// path with its single-character places that the model reads far better with another character of the syllable
// changed (#58, refine_of; a pick's place never; engine/composer.py _refine)
static std::vector<Segment> refine(std::vector<Segment> path, const std::vector<ustr>& readings, const Lexicon& lexicon,
                                   const std::map<std::pair<int, int>, ustr>& overrides, const BigramModel* bigram,
                                   const std::optional<ustr>& prev_word, const Options& options, const LmScorer& lm) {
    double w = 0, m = 0;
    ustr text = text_of(path);
    if (!refine_of(lm.model().tier(), w, m) || text.size() != readings.size()) return path;
    // the path's own score (nbest's transitions, word_term); a place's unigram from options, the new character's
    // at i_new; nullopt when a phrase is not in options (repick's)
    auto own = [&](const std::vector<Segment>& hyp, int i_new, double unigram) -> std::optional<double> {
        double s = 0.0;
        std::optional<ustr> prev = prev_word;
        for (auto& seg : hyp) {
            std::optional<double> u;
            if (auto it = options.find({seg.start, seg.length}); it != options.end())
                for (auto& [p, uu] : it->second)
                    if (p == seg.phrase) u = uu;  // (the last, as a Python dict of them)
            if (!u && seg.start == i_new) u = unigram;
            if (!u) return std::nullopt;
            s += edge(lexicon, readings, seg.start == 0, bigram, prev, seg.start, seg.length, seg.phrase, *u);
            prev = seg.phrase;
        }
        return s + word_term(hyp, bigram);
    };
    auto base_own = own(path, -1, 0.0);
    if (!base_own) return path;
    std::vector<std::tuple<int, char32_t, double>> tries;  // (place, character, d against the path's own)
    std::vector<ustr> texts{text};                         // (the text as it is, then each try's)
    std::map<int, std::pair<double, char32_t>> best;
    for (size_t j = 0; j < path.size(); ++j) {
        const int i = path[j].start;
        if (path[j].length != 1) continue;
        bool picked = false;
        for (auto& [span, _] : overrides)
            if (span.first <= i && i < span.first + span.second) picked = true;
        if (picked) continue;
        const auto& lex = plain_candidates(readings[i], lexicon);
        auto weight_of = [&](char32_t ch) -> std::optional<double> {
            std::optional<double> got;
            for (auto& [p, s] : lex)
                if (p.size() == 1 && p[0] == ch) got = s;  // (the last, as a Python dict of them)
            return got;
        };
        size_t tried = 0;
        for (char32_t ch : lm.top_chars(text.substr(0, i), readings[i], SWAP_LM_CHARS)) {
            if (ustr(1, ch) == path[j].phrase) continue;
            auto weight = weight_of(ch);
            if (!weight) continue;
            if (++tried > REFINE_CHARS) break;
            if (*weight <= REFINE_MIN_WEIGHT) continue;
            auto hyp = path;
            hyp[j].phrase = ustr(1, ch);
            auto d = own(hyp, i, corpus_unigram(bigram, lexicon, hyp[j].phrase, *weight));
            if (!d || *d - *base_own <= -REFINE_D_MAX) continue;
            ustr t = text;
            t[i] = ch;
            tries.push_back({i, ch, *d - *base_own});
            texts.push_back(std::move(t));
        }
    }
    // (the texts read together, then weighed in the order tried: engine/composer.py _refine one by one, the same)
    if (!tries.empty()) {
        std::vector<int64_t> lp = lm.units_logp_many(texts);
        for (size_t q = 0; q < tries.size(); ++q) {
            auto& [i, ch, dd] = tries[q];
            double v = dd + w * (static_cast<double>(lp[q + 1] - lp[0]) / (1024 * LN10));
            if (v > m && (!best.count(i) || v > best[i].first)) best[i] = {v, ch};
        }
    }
    // 在 and 再 (#24): at a single-character place written either (and left so above), the tier's own rule decides
    // between them - 再 when d + w·u > θ, d and u of 再 against 在 (zai_rule_of; engine/composer.py _refine)
    double zw = 0, theta = 0, theta0 = 0;
    if (zai_rule_of(lm.model().tier(), zw, theta, theta0)) {
        const char32_t ZAI = U'在', AGAIN = U'再';
        std::vector<std::tuple<int, char32_t, double>> pairs;  // (place, the path's character, d of 再 against 在)
        std::vector<ustr> ztexts;                              // (each place's text with 再, then with 在)
        for (size_t j = 0; j < path.size(); ++j) {
            const int i = path[j].start;
            if (path[j].length != 1) continue;
            const char32_t p = path[j].phrase[0];
            if (p != ZAI && p != AGAIN) continue;
            if (auto b = best.find(i); b != best.end() && b->second.second != ZAI && b->second.second != AGAIN) continue;
            bool picked = false;
            for (auto& [span, _] : overrides)
                if (span.first <= i && i < span.first + span.second) picked = true;
            if (picked) continue;
            std::optional<double> wz, wa;
            for (const auto& [ph, s] : plain_candidates(readings[i], lexicon)) {
                if (ph.size() == 1 && ph[0] == AGAIN) wz = s;  // (the last, as a Python dict of them)
                if (ph.size() == 1 && ph[0] == ZAI) wa = s;
            }
            if (!wz || !wa) continue;
            auto hz = path, ha = path;
            hz[j].phrase = ustr(1, AGAIN);
            ha[j].phrase = ustr(1, ZAI);
            auto own_z = own(hz, i, corpus_unigram(bigram, lexicon, hz[j].phrase, *wz));
            auto own_a = own(ha, i, corpus_unigram(bigram, lexicon, ha[j].phrase, *wa));
            if (!own_z || !own_a) continue;
            pairs.push_back({i, p, *own_z - *own_a});
            ustr tz = text, ta = text;
            tz[i] = AGAIN;
            ta[i] = ZAI;
            ztexts.push_back(std::move(tz));
            ztexts.push_back(std::move(ta));
        }
        if (!pairs.empty()) {
            std::vector<int64_t> lp = lm.units_logp_many(ztexts);
            for (size_t q = 0; q < pairs.size(); ++q) {
                auto& [i, p, d] = pairs[q];
                double u = static_cast<double>(lp[2 * q] - lp[2 * q + 1]) / (1024 * LN10);
                char32_t want = d + zw * u > (i == 0 ? theta0 : theta) ? AGAIN : ZAI;
                if (want != p) best[i] = {std::numeric_limits<double>::infinity(), want};
                else best.erase(i);
            }
        }
    }
    for (auto& seg : path)
        if (auto it = best.find(seg.start); it != best.end() && seg.length == 1) seg.phrase = ustr(1, it->second.second);
    return path;
}

// 長句選字加強: the best of the n-best by score + LM_WEIGHT * the model's log10 probability. Each
// text as repick makes it (同音字偏好 still counts, and the model judges what is shown); the
// engine's own choice comes first and only a strictly better one replaces it. What the user taught
// is never changed: picks are in every path already (+1000 in options), and a word of two
// syllables or more in the personal dictionary or learned, or one with a pick in it, must stay
// where it is, as it is.
static std::vector<Segment> with_lm(double score, std::vector<Segment> path, const std::vector<ustr>& readings,
                                    const Lexicon& lexicon, const UserModel* user,
                                    const std::map<std::pair<int, int>, ustr>& overrides, const BigramModel* bigram,
                                    const std::optional<ustr>& prev_word, const Search& found, const LmScorer& lm) {
    const size_t n = readings.size();
    ustr text = text_of(path);
    if (text.size() != n) return path;  // (one character per syllable, or the model cannot read it)
    // (and a word around a pick: 適時 for 時 picked in 事實, which 事 + 時 would carry the pick too)
    std::vector<Segment> kept;
    for (auto& seg : path) {
        if (seg.length <= 1) continue;
        bool keep = taught(join(std::vector<ustr>(readings.begin() + seg.start,
                                                  readings.begin() + seg.start + seg.length), U'-'),
                           seg.phrase, user);
        for (auto& [span, _] : overrides)
            if (span.first < seg.start + seg.length && seg.start < span.first + span.second) keep = true;
        if (keep) kept.push_back(seg);
    }
    std::unordered_set<ustr> seen{text};
    std::vector<std::pair<double, std::vector<Segment>>> rivals;
    std::vector<ustr> texts{text};
    RepickMemo memo;
    for (auto& [s, hyp] : nbest(readings, lexicon, found.options, bigram, prev_word, NBEST_K, NBEST_N)) {
        if (user) repick(hyp, readings, lexicon, found.options, found.full, *user, bigram, prev_word, overrides, true, &memo);
        ustr t = text_of(hyp);
        if (!seen.insert(t).second) continue;
        if (t.size() != n) continue;
        bool same = true;
        for (auto& seg : kept)
            if (t.substr(seg.start, seg.length) != seg.phrase) same = false;
        if (!same) continue;
        rivals.emplace_back(s, hyp);
        texts.push_back(std::move(t));
    }
    lm.prepare(texts);  // (the model's steps for all of them at once: the same scores, sooner)
    std::vector<Segment> best = path;
    double best_score = score + lm_term(lm, text, readings) + word_term(path, bigram);
    for (size_t k = 0; k < rivals.size(); ++k) {
        double sc = rivals[k].first + lm_term(lm, texts[k + 1], readings) + word_term(rivals[k].second, bigram);
        if (sc > best_score) {
            best = rivals[k].second;
            best_score = sc;
        }
    }
    return refine(std::move(best), readings, lexicon, overrides, bigram, prev_word, found.options, lm);
}

std::vector<Segment> convert(const std::vector<ustr>& readings, const Lexicon& lexicon, const UserModel* user,
                             const std::map<std::pair<int, int>, ustr>& overrides, const BigramModel* bigram,
                             const std::optional<ustr>& prev_word, const LmScorer* lm, std::optional<bool> alone,
                             std::optional<char32_t> lead, bool apart) {
    // #99 (E''): where the memory holds two writings of a reading (再做 4, 在做 1), a learned word of it that starts inside
    // a word the run has without the memory (正在｜做) gets no pick bonus there, nor one reaching such a place from the left
    // (findings #412: 你再); a reading learned one way only keeps its bonus; the run without the memory only when such a
    // reading is in it (engine/composer.py convert)
    Cut cut;
    if (user && readings.size() > 2 && split_memory(readings, *user)) {
        Search free = search(readings, lexicon, nullptr, overrides, bigram, prev_word, alone, false, lead, 1000.0, apart);
        const PathState* best = nullptr;
        for (auto& [_, st] : free.ends)
            if (!best || st.score > best->score) best = &st;
        if (best) {
            const int m = static_cast<int>(readings.size());
            cut.inside.assign(m, 0);
            cut.chars.assign(m, 0);
            cut.amb.assign(m, 0);
            for (auto& seg : segments_of(best->path)) {
                for (int k = seg.start + 1; k < seg.start + seg.length; ++k) cut.inside[k] = 1;
                if (static_cast<int>(seg.phrase.size()) == seg.length)
                    for (int k = 0; k < seg.length; ++k) cut.chars[seg.start + k] = seg.phrase[k];
            }
            for (int k = 0; k < m; ++k) {
                if (!cut.inside[k]) continue;
                for (int l = 2; l <= std::min(MAX_PHRASE_LEN, m - k) && !cut.amb[k]; ++l)
                    if (learned_writings(*user, join(std::vector<ustr>(readings.begin() + k, readings.begin() + k + l),
                                                     U'-')) > 1)
                        cut.amb[k] = 1;
            }
        }
    }
    const Cut* cuts = cut.inside.empty() ? nullptr : &cut;
    Search found = search(readings, lexicon, user, overrides, bigram, prev_word, alone, false, lead, 1000.0, apart, cuts);
    // a syllable no character has, only a word of the personal dictionary (ㄅㄧㄤˇ of 電餅), typed
    // outside that word: it stays zhuyin and the rest is written around it
    if (found.ends.empty())
        found = search(readings, lexicon, user, overrides, bigram, prev_word, alone, true, lead, 1000.0, apart, cuts);
    const int n = static_cast<int>(readings.size());
    std::vector<Segment> out;
    if (found.ends.empty()) {  // (a pick that no longer reads so)
        for (int i = 0; i < n; ++i) out.push_back(Segment{i, 1, readings[i]});
        return out;
    }
    const PathState* top = nullptr;
    for (auto& [_, st] : found.ends)
        if (!top || st.score > top->score) top = &st;
    out = segments_of(top->path);
    if (user) repick(out, readings, lexicon, found.options, found.full, *user, bigram, prev_word, overrides);
    // (one syllable: the model sees only <s>, the user's 妳 would lose)
    if (!lm || n < 2) return out;
    return with_lm(top->score, std::move(out), readings, lexicon, user, overrides, bigram, prev_word, found, *lm);
}

Resources Resources::load(const std::wstring& data_dir) {
    Resources r;
    r.lexicon = std::make_unique<Lexicon>(data_dir + L"/lexicon.txt");
    r.table = std::make_unique<SyllableTable>(*r.lexicon);
    r.english = load_english({data_dir + L"/english.txt", data_dir + L"/english_tech.txt"});
    r.english.complete = completion_index(r.english.by_rank, load_completion(data_dir + L"/english_complete.txt"));
    r.bigram = std::make_unique<BigramModel>(*r.lexicon, data_dir + L"/bigram.bin");
    r.lm = std::make_unique<LanguageModel>(data_dir, *r.lexicon);
    return r;
}

// ---- Composer --------------------------------------------------------------------------

Composer::Composer(SyllableTable& table, const Lexicon& lexicon, const English& english, UserModel& user_,
                   const BigramModel* bigram, Config& config_, const LanguageModel* lm)
    : user(user_), config(config_), table_(table), lexicon_(lexicon), english_(english), bigram_(bigram), lm_(lm) {
    table_.autocorrect = config.flag("autocorrect");
    table_.set_custom(user.custom_order);  // (the readings of 個人詞庫 are syllables too)
    user.corrections.enable(true);  // (代碼記憶 counts with the setting off too)
    user.forget_items(config.get("forget_list"));  // 記憶清單 (#65): rows deleted while the engine was off
    user.import_memory(config.number("import_memory"));  // a backup restored while the engine was off
    user.set_simplified(config.flag("simplified"));  // 簡體輸出 (#32)
    reset();
}

void Composer::reset() {
    context_word_.reset();
    ja_context_ = -1;  // (中日混打, plan 5)
    ja_sent_ = false;
    sent_side_.clear();  // (#112)
    sent_open_.clear();  // (#112, findings #394)
    sent_tail_ = 0;  // (#98)
    ja_lm_context_.clear();
    lm_context_.clear();
    lm_units_.clear();
    after_english_ = false;
    commit.clear();
    last_commit_.reset();
    clear_input();
}

void Composer::sent(const std::vector<ustr>& phrases, const ustr* units) {
    // the Chinese characters the model's training text kept (is_han); units: what was sent as context_units (#41), else
    // those of the phrases
    ustr all;
    for (auto& p : phrases) {
        all += p;
        for (char32_t ch : p)
            if (is_han(ch)) lm_context_.push_back(ch);
    }
    if (lm_context_.size() > LM_CONTEXT_MAX) lm_context_.erase(0, lm_context_.size() - LM_CONTEXT_MAX);
    lm_units_ += units ? *units : context_units(all);
    if (lm_units_.size() > LM_CONTEXT_MAX) lm_units_.erase(0, lm_units_.size() - LM_CONTEXT_MAX);
}

ustr Composer::token_units(std::optional<int> end) const {
    // context_units of the buffer's tokens before raw offset end (all: none): the syllables their phrases
    // (Traditional, whole at their first syllable, as lm_context_: 5G手機 for two syllables), the others their text as
    // sent (gap_text; keys being typed as shown), side by side as sent, as gap_texts reads the buffer
    // (engine/composer.py _token_units)
    ustr parts;
    const bool zhuyin_preview = config.text("preview") == "zhuyin";
    const bool keys = lit_keys();
    std::map<int, const ustr*> phrase_at;
    for (auto& seg : segments_) phrase_at[seg.start] = &seg.phrase;
    int idx = 0;
    for (auto& t : tokens) {
        if (end && t.start >= *end) break;
        if (t.kind == Kind::Zh) {
            if (auto it = phrase_at.find(idx); it != phrase_at.end()) parts += *it->second;
            ++idx;
        } else if (t.kind == Kind::Partial) {  // (as shown: zhuyin symbols with that preview, read as nothing)
            parts += zhuyin_preview ? t.value : U(t.raw);
        } else {
            parts += gap_text(t, keys);
        }
    }
    return context_units(parts);
}

bool Composer::lit_keys() const {
    // punctuation is sent as the key typed (half width, lit_text), for what the model reads (#41); while 標點跟著前面的字
    // is on (#112), as English has its marks (engine/composer.py _lit_keys)
    if (config.flag("full_width")) return false;
    if (config.flag("punct_follow")) return config.text("punct_after_en") == "half";
    return config.text("punctuation") == "half";
}

// #112 標點跟著前面的字 (engine/composer.py _char_side, _text_side): the side of a character - "zh" (a Chinese character,
// 注音), "en" (a letter or digit, full-width ones too), "ja" (kana), "" (a space, a mark, anything else); of a text's last
// one that has a side (japanese: the text ends in Japanese, its kanji too)
static std::string char_side(char32_t ch) {
    if (ch < 0x80) return std::isalnum(static_cast<int>(ch)) ? "en" : "";
    if ((ch >= 0xFF10 && ch <= 0xFF19) || (ch >= 0xFF21 && ch <= 0xFF3A) || (ch >= 0xFF41 && ch <= 0xFF5A)) return "en";
    if ((ch >= 0x3041 && ch <= 0x30FA) || (ch >= 0x30FC && ch <= 0x30FF) || (ch >= 0xFF66 && ch <= 0xFF9F)) return "ja";
    if (is_han(ch) || (ch >= 0x3105 && ch <= 0x312F) || (ch >= 0x31A0 && ch <= 0x31BF) || ch == 0x02CA || ch == 0x02C7 ||
        ch == 0x02CB || ch == 0x02D9)
        return "zh";
    return "";
}

static std::string text_side(const ustr& text, bool japanese) {
    for (auto it = text.rbegin(); it != text.rend(); ++it) {
        std::string side = char_side(*it);
        if (!side.empty()) return japanese && side != "en" ? "ja" : side;
    }
    return "";
}

void Composer::clear_input() {
    raw.clear();
    ja_pins_.clear();      // 中日混打 (#36): romaji token start -> (its kana when picked, the pins)
    ja_predicted_.clear();
    ja_finishing_ = false;  // ...true while being sent: the pending letters made kana
    overrides_.clear();
    term_picks_.clear();
    replaced_.clear();
    context_held_.clear();  // (#98, findings #404)
    forced_.clear();
    chinese_.clear();
    breaks_.clear();
    exact_.clear();
    taken_.clear();
    pending_.clear();
    mark_from_.clear();
    pair_from_.clear();
    literal_.clear();
    caps_.clear();
    caps_lock_ = false;
    digits_as_zhuyin_ = false;
    caret_.reset();
    bar_from_end_ = false;
    candidates.clear();
    cand_actions_.clear();
    cand_index = 0;
    symbol_page.reset();
    symbol_fresh_ = false;
    fill_.reset();
    symbol_cursor = static_cast<int>(symbols::KEYS.find('1'));
    refresh();
}

bool Composer::toggle_full_width() {
    config.save("full_width", Json(!config.flag("full_width")));
    render();
    return config.flag("full_width");
}

void Composer::drop_mainland_picks() {
    // back to Traditional mode: a pick of a Mainland word the dictionary lacks (編程) goes - Traditional mode has no
    // such word: the text would turn to zhuyin and it would be learned there (see engine/composer.py)
    const auto& words = lexicon_.script().mainland_words();
    for (auto it = overrides_.begin(); it != overrides_.end();)
        it = words.count(it->second.second) ? overrides_.erase(it) : std::next(it);
    drop_orphans();
}

// ---- 中日混打 (#36): a romaji token shown as plan 2's conversion of its kana (engine/composer.py _ja_*) ----

void Composer::set_japanese(const JaMixed* ja) {
    if (ja != ja_) {
        ja_ = ja;
        ja_pins_.clear();
        ja_predicted_.clear();  // (as the pins: what Tab took, findings #196)
        refresh();
    }
}

void Composer::ja_piece(const Token& t, ustr& kana, ustr& pending, ustr& spaces) const {
    // (kana, letters still pending, spaces after); pending only while it is the end of the text and not being sent
    size_t core_len = t.raw.find_last_not_of(' ');
    core_len = core_len == std::string::npos ? 0 : core_len + 1;
    spaces = from_utf8(t.raw.substr(core_len));
    bool at_end = t.start + static_cast<int>(t.raw.size()) == static_cast<int>(raw.size()) && !ja_finishing_;
    ja_kana(t.raw.substr(0, core_len), at_end, kana, pending);
}

void Composer::ja_kana(const std::string& core, bool pending_ok, ustr& kana, ustr& pending) const {
    // the kana of a romaji token's keys: its lowercase runs through the romaji table, its digits (with . , : / -
    // between digits: 3.5, 2026-11-26) and a word begun with a capital (Tokyo) kept as typed inside the kana - the
    // conversion goes over all of it (私は20歳, 3時に; findings #162, #169, #172); pending only when the keys end in
    // romaji and pending_ok (engine/composer.py _ja_kana)
    kana.clear();
    pending.clear();
    auto digit = [](char c) { return c >= '0' && c <= '9'; };
    auto upper = [](char c) { return c >= 'A' && c <= 'Z'; };
    size_t i = 0, n = core.size();
    while (i < n) {
        size_t j = i + 1;
        if (upper(core[i])) {
            while (j < n && is_alpha(core[j])) ++j;
            kana += from_utf8(core.substr(i, j - i));
        } else if (digit(core[i])) {
            while (j < n && digit(core[j])) ++j;
            while (j + 1 < n && std::string(".,:/-").find(core[j]) != std::string::npos && digit(core[j + 1])) {
                j += 2;
                while (j < n && digit(core[j])) ++j;
            }
            kana += from_utf8(core.substr(i, j - i));
        } else {
            while (j < n && !upper(core[j]) && !digit(core[j])) ++j;
            ustr run = from_utf8(core.substr(i, j - i));
            if (j == n && pending_ok) {
                auto r = ja_->table.to_kana(run);
                kana += r.first;
                pending = r.second;
                return;
            }
            kana += ja_->table.finish(run);
        }
        i = j;
    }
}

std::vector<JaPin> Composer::ja_pins_of(const Token& t, const ustr& kana) const {
    // the pins picked in this token, while its kana up to them is still what they were picked in
    std::vector<JaPin> out;
    auto it = ja_pins_.find(t.start);
    if (it == ja_pins_.end()) return out;
    const ustr& kept = it->second.first;
    for (auto& p : it->second.second)
        if (kana.substr(0, std::min<size_t>(p.end, kana.size())) == kept.substr(0, std::min<size_t>(p.end, kept.size())))
            out.push_back(p);
    return out;
}

JaUser* Composer::ja_user() const {
    // (#36 plan 7, engine/composer.py _ja_user)
    if (!ja_user_ || ja_user_->model() != &user) ja_user_ = std::make_shared<JaUser>(&user);
    ja_user_->refresh();
    return ja_user_.get();
}

std::vector<JaNode> Composer::ja_path(const Token& t, ustr& kana, ustr& pending, ustr& spaces) const {
    ja_piece(t, kana, pending, spaces);
    if (kana.empty()) return {};
    if (ja_memo_on_) {  // (during one render: a piece converted once)
        auto it = ja_memo_.find(t.start);
        if (it != ja_memo_.end()) return it->second;
    }
    int prev = ja_->bigram ? ja_prev_sid(t) : -1;
    JaUser* user_layer = ja_user();
    std::vector<JaNode> path;
    if (ja_->lm && config.flag("ja_lm")) {  // (plan 5b: rescored by the model; plan 7: its 長句選字加強 setting)
        auto paths = ja_nbest(kana, ja_->d, ja_pins_of(t, kana), {}, ja_->bigram, prev, JA_NBEST_K, JA_NBEST_N,
                              user_layer);
        const LmScorer* view = ja_->lm->view(ja_prev_units(t));
        path = paths[ja_rescore(paths, *view, ja_->lm_weight)].first;
        // (plan 7: the user's ways of writing, after the model; a pick where it says so)
        if (!path.empty()) path = user_layer->apply(path, ja_pins_of(t, kana), ja_->d, view, ja_->lm);
    } else {
        path = ja_convert(kana, ja_->d, ja_pins_of(t, kana), {}, ja_->bigram, prev, user_layer).first;
        if (!path.empty()) path = user_layer->apply(path, ja_pins_of(t, kana), ja_->d);
    }
    if (ja_memo_on_) ja_memo_[t.start] = path;
    return path;
}

int Composer::ja_prev_sid(const Token& t) const {
    // the last word of the Japanese token right before it in this text, or - first in the text - the last Japanese
    // word sent; none after anything else (a Chinese syllable, a mark)
    size_t i = 0;
    while (i < tokens.size() && tokens[i].start != t.start) ++i;
    if (i == 0 || i == tokens.size()) return ja_context_;
    const Token& before = tokens[i - 1];
    if (!is_romaji(before)) return -1;
    ustr kana, pending, spaces;
    auto path = ja_path(before, kana, pending, spaces);
    return path.empty() ? -1 : ja_word_sid(ja_->d, ja_->bigram, path.back());
}

ustr Composer::ja_prev_units(const Token& t) const {
    // as ja_prev_sid: the units of the Japanese token right before it in this text, or - first in the text - the
    // Japanese sent before; nothing after anything else (engine/composer.py _ja_prev_units)
    size_t i = 0;
    while (i < tokens.size() && tokens[i].start != t.start) ++i;
    // (#89: 參考剛送出的字 off - not the Japanese sent before; the token before in this text still counts)
    if (i == 0 || i == tokens.size()) return config.flag("ja_lm_context") ? ja_lm_context_ : ustr();
    const Token& before = tokens[i - 1];
    if (!is_romaji(before)) return ustr();
    ustr kana, pending, spaces, text;
    for (auto& n : ja_path(before, kana, pending, spaces)) text += n.surface;
    ustr u = ja_units(text);
    return u.size() > JA_LM_CONTEXT ? u.substr(u.size() - JA_LM_CONTEXT) : u;
}

ustr Composer::ja_lm_after(const Token* last) const {
    // that romaji token's Japanese as units (the last JA_LM_CONTEXT); none after anything else, a kana lock or a
    // sentence end (engine/composer.py _ja_lm_after)
    if (!ja_ || !ja_->lm || !last || !is_romaji(*last) || ja_lock_ != "auto") return ustr();
    ustr kana, pending, spaces;
    auto path = ja_path(*last, kana, pending, spaces);
    if (path.empty()) return ustr();
    const ustr& s = path.back().surface;
    if (!s.empty() && (s.back() == U'。' || s.back() == U'？' || s.back() == U'！')) return ustr();
    ustr text;
    for (auto& n : path) text += n.surface;
    ustr u = ja_units(text);
    return u.size() > JA_LM_CONTEXT ? u.substr(u.size() - JA_LM_CONTEXT) : u;
}

int Composer::ja_context_after(const Token* last) const {
    if (!ja_ || !ja_->bigram || !last || !is_romaji(*last) || ja_lock_ != "auto") return -1;
    ustr kana, pending, spaces;
    auto path = ja_path(*last, kana, pending, spaces);
    if (path.empty()) return -1;
    const ustr& s = path.back().surface;
    if (!s.empty() && (s.back() == U'。' || s.back() == U'？' || s.back() == U'！')) return -1;
    return ja_word_sid(ja_->d, ja_->bigram, path.back());
}

bool Composer::set_ja_lock(const std::string& lock) {
    if ((lock == "auto" || lock == "hira" || lock == "kata") && lock != ja_lock_) {
        ja_lock_ = lock;
        if (ja_) render();
    }
    return true;
}

ustr Composer::ja_text(const Token& t) const {
    ustr kana, pending, spaces, out;
    if (ja_lock_ != "auto") {  // (a kana lock: the kana as typed, no conversion)
        ja_piece(t, kana, pending, spaces);
        return ja_half_marks(ja_lock_ == "hira" ? kana : ja_to_katakana(kana), config) + pending + spaces;
    }
    for (auto& n : ja_path(t, kana, pending, spaces)) out += n.surface;
    return ja_half_marks(out, config) + pending + spaces;  // (#112)
}

bool Composer::is_romaji(const Token& t) const {
    // a token shown as Japanese: one with a lowercase letter (findings #162); the rest - 3.5, 2026-11-26, ABC - shows
    // as 中英混打 shows it. Inside it digits and a word begun with a capital stay as typed (ja_kana, #169, #172)
    if (!ja_ || t.kind != Kind::En) return false;
    for (char c : t.raw)
        if (c >= 'a' && c <= 'z') return true;
    return false;
}

int Composer::ja_offset(const Token& t, int k) const {
    // characters shown for the first k keys of a romaji token (the caret inside it, findings #164): the conversion's
    // words whose kana the keys before the caret have made - letters not kana yet count for nothing, findings #173 - a
    // word the caret is inside up to its start
    size_t core_len = t.raw.find_last_not_of(' ');
    int core = core_len == std::string::npos ? 0 : static_cast<int>(core_len) + 1;
    ustr kana, pending, spaces;
    std::vector<JaNode> path;
    if (ja_lock_ != "auto") ja_piece(t, kana, pending, spaces);
    else path = ja_path(t, kana, pending, spaces);
    int done = core - static_cast<int>(pending.size());  // (keys made kana; the pending ones after them as typed)
    ustr formed, rest;
    ja_kana(t.raw.substr(0, static_cast<size_t>(std::max(0, std::min(k, done)))), true, formed, rest);
    int at_kana = static_cast<int>(formed.size());
    int shown = 0, at = 0;
    if (ja_lock_ != "auto") {
        shown = static_cast<int>(kana.size());
        at = std::min(at_kana, shown);
    } else {
        bool past = false;
        for (auto& n : path) {
            shown += static_cast<int>(n.surface.size());
            if (n.end > at_kana) past = true;
            if (!past) at += static_cast<int>(n.surface.size());
        }
    }
    if (k <= done) return at;
    return shown + std::min(k, core) - done + std::max(0, k - core);  // (in the pending letters, then the spaces)
}

const Token* Composer::ja_token() const {
    // the romaji token the caret is in or before (the last one at the end), or none
    if (!ja_ || tokens.empty()) return nullptr;
    const Token* t = caret_ ? caret_token() : &tokens.back();
    return t && is_romaji(*t) ? t : nullptr;
}

void Composer::ja_candidates(std::vector<ustr>& labels, std::vector<Action>& actions) const {
    // ↓ on a romaji token: the candidates of its 文節 at the caret (the last at the end), as 純日文's
    labels.clear();
    actions.clear();
    const Token* t = ja_token();
    if (!t) return;
    ustr kana, pending, spaces;
    auto path = ja_path(*t, kana, pending, spaces);
    if (path.empty()) return;
    JaComposer jc(ja_->table, ja_->d, config, nullptr, nullptr, 0, nullptr, nullptr, ja_user());  // (its custom words)
    jc.set_state(kana, path, ja_pins_of(*t, kana));
    auto segs = jc.segments();
    JaSegment seg = segs.back();
    if (caret_) {  // (the caret's kana offset in the token: the kana of the keys before it)
        int keys = std::max(0, *caret_ - t->start);
        size_t core_len = t->raw.find_last_not_of(' ');  // (as ja_offset: the kana its keys have made)
        core_len = core_len == std::string::npos ? 0 : core_len + 1;
        ustr formed, rest;
        ja_kana(t->raw.substr(0, std::min(core_len, static_cast<size_t>(keys))), true, formed, rest);
        int at = static_cast<int>(formed.size());
        for (auto& s : segs)
            if (s.begin <= at && at < s.end) {
                seg = s;
                break;
            }
    }
    // (on what Tab took, its pin still there: the other predictions first - findings #196)
    auto pr = ja_predicted_.find(t->start);
    // (...while it is still the end of the text, as Tab took it - findings #201)
    if (pr != ja_predicted_.end() && std::get<0>(pr->second) == seg.begin && std::get<1>(pr->second) == seg.end &&
        std::get<1>(pr->second) == static_cast<int>(kana.size()) && pending.empty() && t == &tokens.back()) {  // (#203)
        bool pinned = false;
        for (auto& q : ja_pins_of(*t, kana))
            if (q.begin == seg.begin && q.end == seg.end) pinned = true;
        if (pinned)
            for (auto& ph : std::get<2>(pr->second)) {
                jc.kana_lock = ja_lock_;
                ustr text = jc.shown(ph);
                if (text == seg.surface) continue;
                text = ja_half_marks(text, config);  // (#112: the marks in the width chosen, findings #392)
                if (std::find(labels.begin(), labels.end(), text) != labels.end()) continue;
                labels.push_back(text);
                Action a;
                a.type = "ja";
                a.start = t->start;
                a.ja_kana = kana;
                a.ja_alt = true;
                a.first = seg.begin;
                a.end = seg.end;
                a.ja_preds = {ph};
                a.ja_all = std::get<2>(pr->second);
                actions.push_back(a);
            }
    }
    for (auto& [shown_text, pin] : jc.candidates_for(seg)) {
        ustr text = ja_half_marks(shown_text, config);  // (#112, findings #392)
        if (std::find(labels.begin(), labels.end(), text) != labels.end()) continue;
        labels.push_back(text);
        Action a;
        a.type = "ja";
        a.start = t->start;
        a.ja_kana = kana;
        a.ja_pin = pin;
        actions.push_back(a);
    }
}

int Composer::ja_cut(const Token& t, const ustr& kana, int offset) const {
    // see engine/composer.py _ja_cut
    size_t end = t.raw.find_last_not_of(' ');
    std::string core = end == std::string::npos ? std::string() : t.raw.substr(0, end + 1);
    if (offset >= static_cast<int>(kana.size())) return t.start + static_cast<int>(core.size());
    for (size_t k = 0; k <= core.size(); ++k) {
        ustr formed, pending;
        ja_kana(core.substr(0, k), true, formed, pending);
        if (pending.empty() && formed == kana.substr(0, static_cast<size_t>(offset))) return t.start + static_cast<int>(k);
    }
    return -1;
}

void Composer::pick_ja_alt(const Action& a) {
    // see engine/composer.py _pick_ja_alt
    const Token* t = nullptr;
    for (auto& x : tokens)
        if (x.start == a.start) t = &x;
    if (!t) return;
    const ustr& kana = a.ja_kana;
    int b = a.first, e = a.end;
    int cut_b = ja_cut(*t, kana, b), cut_e = ja_cut(*t, kana, e);
    const JaPhrase& ph = a.ja_preds[0];
    auto keys = ja_->table.to_romaji(ph.reading);
    if (cut_b < 0 || cut_e < 0 || !keys) return;
    ustr k2, p2, s2;
    auto path = ja_path(*t, k2, p2, s2);
    const JaNode* first = nullptr;
    const JaNode* lastn = nullptr;
    for (auto& n : path)
        if (b <= n.begin && n.end <= e) {
            if (!first) first = &n;
            lastn = &n;
        }
    int lid = ph.lid >= 0 ? ph.lid : (first ? first->lid : ja_->d.unknown_id);
    int rid = ph.rid >= 0 ? ph.rid : (lastn ? lastn->rid : ja_->d.unknown_id);
    raw = raw.substr(0, static_cast<size_t>(cut_b)) + to_utf8(*keys) + raw.substr(static_cast<size_t>(cut_e));
    ustr new_kana = kana.substr(0, static_cast<size_t>(b)) + ph.reading + kana.substr(static_cast<size_t>(e));
    std::vector<JaPin> pins;
    auto it = ja_pins_.find(a.start);
    if (it != ja_pins_.end()) {
        const ustr& kept = it->second.first;
        for (auto& q : it->second.second)
            if (q.end <= b && kana.substr(0, std::min<size_t>(q.end, kana.size())) ==
                                  kept.substr(0, std::min<size_t>(q.end, kept.size())))
                pins.push_back(q);
    }
    JaComposer jc(ja_->table, ja_->d, config);
    jc.kana_lock = ja_lock_;
    int end = b + static_cast<int>(ph.reading.size());
    pins.push_back(JaPin{b, end, jc.shown(ph), lid, rid});
    ja_pins_[a.start] = {new_kana, pins};
    ja_predicted_[a.start] = {b, end, a.ja_all};
    close_candidates();
    caret_.reset();
    refresh();
}

void Composer::pick_ja(const Action& a) {
    // a Japanese candidate picked: its 文節 shows it from now on (kept while the kana up to it stays)
    if (a.ja_alt) {  // (another prediction over what Tab took, findings #196)
        pick_ja_alt(a);
        return;
    }
    JaPin pin = a.ja_pin;
    for (auto& t : tokens)  // (#36 plan 7: what it teaches when sent, from the words it replaces - as 純日文's pick)
        if (t.start == a.start) {
            ustr kana, pending, spaces;
            pin.learn = ja_learned_from_pick(a.ja_kana, ja_path(t, kana, pending, spaces), pin, ja_->d);
            break;
        }
    std::vector<JaPin> pins;
    auto it = ja_pins_.find(a.start);
    if (it != ja_pins_.end()) {
        const ustr& kept = it->second.first;
        for (auto& p : it->second.second)
            if ((p.end <= pin.begin || p.begin >= pin.end) &&
                a.ja_kana.substr(0, std::min<size_t>(p.end, a.ja_kana.size())) ==
                    kept.substr(0, std::min<size_t>(p.end, kept.size())))
                pins.push_back(p);
    }
    pins.push_back(pin);
    std::stable_sort(pins.begin(), pins.end(), [](const JaPin& x, const JaPin& y) { return x.begin < y.begin; });
    ja_pins_[a.start] = {a.ja_kana, pins};
    close_candidates();
    render();
}

bool Composer::toggle_simplified() {
    // 簡體輸出 (#32): what is being typed and an open list turn at once (see engine/composer.py)
    LmAction action(lm_action_depth_);
    config.save("simplified", Json(!config.flag("simplified")));
    user.set_simplified(config.flag("simplified"));
    if (!config.flag("simplified")) drop_mainland_picks();
    bool listed = !candidates.empty();
    int index = cand_index;
    // (the same list again: a mark's row only if that was open - undo_commit's last word stays, findings #235)
    bool end_mark = !cand_actions_.empty() && cand_actions_[0].type == "punct";
    refresh();
    if (listed && open_candidates(end_mark)) cand_index = std::min(index, static_cast<int>(candidates.size()) - 1);
    return config.flag("simplified");
}

void Composer::settings_changed() {
    user.forget_words(config.number("forget_words"));
    user.forget_emails(config.number("forget_emails"));
    user.forget_items(config.get("forget_list"));  // 記憶清單 (#65)
    user.import_memory(config.number("import_memory"));
    if (user.simplified != config.flag("simplified")) {  // 簡體輸出 switched in the settings (#32)
        user.set_simplified(config.flag("simplified"));
        if (!config.flag("simplified")) drop_mainland_picks();
        refresh();
    }
    if (table_.autocorrect != (config.flag("autocorrect")) || lm_on_ != config.flag("long_sentence")) {
        table_.autocorrect = config.flag("autocorrect");
        refresh();
    }
    render();
}

bool Composer::knows_english() const {
    // #41: the model in use reads EN_MARK (a version 2 file)
    const LmScorer* m = lm();
    return m && m->model().knows_english();
}

const LmScorer* Composer::lm() const {
    lm_on_ = config.flag("long_sentence");
    return lm_on_ && lm_ ? lm_->get(tier()) : nullptr;
}

std::string Composer::tier() const {
    // 選字模型 (#41): the tier chosen, light for anything else (engine/composer.py _tier)
    const Json& v = config.get("lm_model");
    if (v.is_string() && (v.as_string() == "plus" || v.as_string() == "max")) return v.as_string();
    return "light";
}

size_t Composer::context_len() const {
    // the characters before a run the model reads, never more than the model was made for (a version 2 file's
    // context_max, #41) (engine/composer.py _context_len)
    size_t n = setting_context_len();
    if (config.flag("long_sentence"))
        if (const LmScorer* m = lm(); m && m->model().context_max() > 0)
            n = std::min(n, static_cast<size_t>(m->model().context_max()));
    return n;
}

size_t Composer::setting_context_len() const {
    // LM_CONTEXT for light; plus and max their own setting, 32 or 64 (anything else 32)
    std::string t = tier();
    if (t == "light" || !config.flag("long_sentence")) return LM_CONTEXT;
    // (a tier without its model file runs light's model: light's 32 too, as the settings page shows light then)
    if (!lm_ || lm_->get(t) == lm_->get("light")) return LM_CONTEXT;
    const Json& v = config.get(t == "plus" ? "lm_context_len_plus" : "lm_context_len_max");
    return v.is_number() && v.as_number() == static_cast<double>(LM_CONTEXT_MAX) ? LM_CONTEXT_MAX : LM_CONTEXT;
}

static bool is_open_pair_key(char c) {
    // see engine/composer.py OPEN_PAIR_KEYS (#97 findings #346)
    return c == '[' || c == '{' || c == '(' || c == '"';
}

static std::optional<ustr> closing_of(const std::optional<ustr>& shown);  // (below: refresh asks it, #112 findings #395)

void Composer::refresh(const std::vector<std::pair<int, std::string>>* old_given) {
    // old_given: the syllables the picks are numbered by, (raw offset, keys) each, when tokens are not those
    // (commit_head, undo_commit)
    {
        Fixed kept;
        for (auto& [a, v] : fixed_)
            if (v.first <= static_cast<int>(raw.size())) kept[a] = v;
        fixed_ = std::move(kept);
        Fixed kept_taken;
        for (auto& [a, v] : taken_)
            if (v.first <= static_cast<int>(raw.size())) kept_taken[a] = v;
        taken_ = std::move(kept_taken);
    }
    // 注音自動校正 may read keys another way once more come (今天 picked as 今添, then 我
    // typed: 今篇我); a syllable the user picked on keeps the reading it was picked on
    std::vector<std::pair<int, std::string>> old;  // (the syllables as the picks number them)
    if (old_given)
        old = *old_given;
    else
        for (auto& t : tokens)
            if (t.kind == Kind::Zh) old.push_back({t.start, t.raw});
    Picks picks;  // (#60: the user's own picks, for 注音自動校正 - not what a pick kept around it)
    std::map<int, std::pair<std::string, ustr>> pinned;
    for (auto& [span, v] : overrides_)
        for (int k = 0; k < span.second && k < static_cast<int>(v.first.size()); ++k)
            if (span.first + k < static_cast<int>(old.size())) {
                const auto& [start, keys] = old[span.first + k];
                pinned[start] = {keys, v.first[k]};
                if (!v.kept && static_cast<int>(v.second.size()) == span.second)
                    picks[start] = Picked{keys, v.first[k], v.second[k]};
            }
    std::vector<int> old_starts;
    for (auto& [start, keys] : old) old_starts.push_back(start);
    struct Reset {
        const Picks*& p;
        ~Reset() { p = nullptr; }
    } reset{picks_};
    picks_ = &picks;
    tokens_with(chinese_, forced_);
    split_by_model(old_starts, pinned);
    picks_ = nullptr;
    zhuyin_words();
    if (table_.autocorrect) {
        for (auto& t : tokens) {
            auto pin = pinned.find(t.start);
            if (t.kind != Kind::Zh || pin == pinned.end() || pin->second.first != t.raw ||
                pin->second.second == t.value || contains(exact_, t.start))
                continue;
            if (auto back = pin_reading(t, pin->second.second)) {
                t.value = std::get<0>(*back);
                t.orig = std::get<1>(*back);
                t.corrected = std::get<2>(*back);
                t.undone = false;  // (the swap back: no longer one a pick undid)
            }
        }
    }
    readings.clear();
    for (auto& t : tokens)
        if (t.kind == Kind::Zh) readings.push_back(t.value);
    for (auto it = overrides_.begin(); it != overrides_.end();) {  // (its word no longer read there: findings #336)
        bool held = false;
        if (it->second.kept && it->second.by == CUSTOM)
            for (auto& [s, rds, han] : custom_pins_)
                if (s <= it->first.first && it->first.first + it->first.second <= s + static_cast<int>(rds.size()))
                    held = true;
        if (it->second.kept && it->second.by == CUSTOM && !held) it = overrides_.erase(it);
        else ++it;
    }
    for (auto& [s, rds, han] : custom_pins_) pin_kept(s, rds, han);  // (#104: 個人詞庫's 醬ㄗ shows 醬, findings #332)
    {
        std::map<int, int> kept;  // (#97 findings #341: only the pairs still standing)
        for (auto& [c, o] : pair_from_) {
            bool closer = false, opener = false;
            for (auto& t : tokens) {
                if (t.start == c && t.kind == Kind::Fix) closer = true;
                if (t.start == o) opener = true;
            }
            if (!opener && o >= 0 && o < static_cast<int>(raw.size()) && is_open_pair_key(raw[o]))
                opener = true;  // (中日混打: the [ among a romaji's keys, findings #346)
            if (closer && opener) kept[c] = o;
        }
        pair_from_ = std::move(kept);
    }
    if (config.flag("punct_follow") && !config.flag("full_width")) {
        // (#112 findings #395: a closing bracket Tab or the key joined follows its opening one's width - see
        // engine/composer.py _refresh)
        for (auto& [c, o] : pair_from_) {
            Token* closer = nullptr;
            const Token* opener = nullptr;
            for (auto& t : tokens) {
                if (t.start == c) closer = &t;
                if (t.start == o) opener = &t;
            }
            if (!closer || !opener) continue;
            auto shown = shown_mark(opener);
            if (!shown || *shown == U"\"") continue;
            auto want = closing_of(shown);
            auto f = fixed_.find(c);
            if (want && *want != closer->value && f != fixed_.end()) {
                f->second.second = *want;
                closer->value = *want;
            }
        }
    }
    if (caret_) {  // (the keys may read differently now)
        std::optional<int> next;
        for (int p : stops())
            if (p >= *caret_) {
                next = p;
                break;
            }
        caret_ = next;
    }
    Overrides valid;
    for (auto& [span, v] : overrides_) {
        auto [s, l] = span;
        std::vector<ustr> rd;
        for (int k = s; k < s + l && k < static_cast<int>(readings.size()); ++k) rd.push_back(readings[k]);
        if (rd == v.first) valid[span] = v;
    }
    overrides_ = std::move(valid);
    for (auto it = overrides_.begin(); it != overrides_.end();)  // (#98: made again below)
        it = it->second.kept && it->second.by == CONTEXT ? overrides_.erase(it) : std::next(it);
    put_back();
    drop_orphans();
    segments_ = convert_all();
    if (pin_contexts()) segments_ = convert_all();  // (#98: a spelling learned with its neighbours, where they are)
    note_contexts();  // (#98, findings #399: every place showing a remembered spelling, for a pick there)
    // (a Mainland word picked for a phrase no longer there: gone with it, #32)
    for (auto it = term_picks_.begin(); it != term_picks_.end();) {
        bool here = false;
        for (auto& seg : segments_)
            if (seg.start == it->first.first && seg.length == it->first.second) here = seg.phrase == it->second.first;
        it = here ? std::next(it) : term_picks_.erase(it);
    }
    render();
}

ustr Composer::shown_phrase(int s, int l, const ustr& p) const {
    // 簡體輸出 (#32): in Simplified mode the Mainland word picked for it here, or the one it takes by itself
    if (!user.simplified) return p;
    auto it = term_picks_.find({s, l});
    ustr t = p;
    if (it != term_picks_.end()) t = it->second.second;
    else if (auto d = user.default_term(p)) t = *d;
    return lexicon_.script().to_simplified(t);
}

ustr Composer::sent_context() const {
    // (as units, EN_MARK too, for a model that knows English, #41)
    if (!config.flag("lm_context")) return ustr();
    return knows_english() ? lm_units_ : lm_context_;
}

const ustr* Composer::sent_ptr() const {
    if (!config.flag("lm_context")) return nullptr;
    const ustr& s = knows_english() ? lm_units_ : lm_context_;
    return s.empty() ? nullptr : &s;
}

void Composer::warm() const {
    if (!raw.empty() || !lm_ || !config.flag("long_sentence")) return;
    if (const LmScorer* model = lm())
        if (ustr ctx = run_context({}, nullptr); !ctx.empty()) model->view(ctx);  // (the first run's: nothing before it)
}

ustr Composer::run_context(const std::vector<Segment>& before, const ustr* earlier) const {
    // what the model reads before a run of the buffer (engine/composer.py _run_context): what was just sent while
    // 接續前文選字 is on, then the Chinese characters of the runs before it as converted, the last LM_CONTEXT;
    // earlier: those runs as units with EN_MARK where English came before one (a model that knows English, #41)
    ustr context = sent_context();
    if (earlier)
        context += *earlier;
    else
        for (auto& seg : before)
            for (char32_t ch : seg.phrase)
                if (is_han(ch)) context.push_back(ch);
    size_t keep = context_len();
    if (context.size() > keep) context.erase(0, context.size() - keep);
    return context;
}

std::map<int, ustr> Composer::english_gaps() const {
    // each run's start (index of its first syllable) -> the EN_MARKs of what came between the run before it (or the
    // buffer's start) and it: one a run of letters and digits (engine/composer.py _english_gaps, #41)
    std::map<size_t, ustr> by_token = gap_texts(tokens, lit_keys());
    std::map<int, ustr> gaps;
    int idx = 0;
    for (size_t i = 0; i < tokens.size(); ++i)
        if (tokens[i].kind == Kind::Zh) {
            if (auto it = by_token.find(i); it != by_token.end()) gaps[idx] = context_units(it->second);
            ++idx;
        }
    return gaps;
}

void Composer::settle_soft() {
    // before a pick (it looks at what is shown): a syllable picked from the bar whose character gave way to a word (SOFT,
    // #57) is kept as shown from then on, still SOFT (頁 of 又gp頁面, then 麵 picked for 面: 又gp頁麵, not 又gp業麵;
    // engine/composer.py _settle_soft); only a character the syllable is written as alone (咖 of 咖哩 is no ㄍㄚ alone)
    std::map<int, char32_t> chars;
    for (auto& seg : segments_)
        if (static_cast<int>(seg.phrase.size()) == seg.length)
            for (int k = 0; k < seg.length; ++k) chars[seg.start + k] = seg.phrase[k];
    for (auto& [sp, v] : overrides_) {
        if (!v.kept || v.by != SOFT || v.second.size() != 1) continue;
        auto ch = chars.find(sp.first);
        if (ch == chars.end() || ch->second == v.second[0]) continue;
        std::vector<ustr> rd{readings[sp.first]};
        if (lexicon_.has(rd, ustr(1, ch->second))) v.second = ustr(1, ch->second);
    }
}

bool Composer::overrides_shown(Overrides& out) {
    // the picks as shown: the character kept for a syllable picked from the bar (SOFT, #57) gives way to a word the
    // syllables after it make with it, read without it (又gp業 + 面 is 又gp頁面; engine/composer.py _overrides_shown);
    // false when none does (out untouched: overrides_ as they are)
    std::vector<std::pair<int, int>> soft;
    for (auto& [sp, v] : overrides_)
        if (v.kept && v.by == SOFT) soft.push_back(sp);
    if (soft.empty()) return false;
    Overrides hard = overrides_;
    for (auto& sp : soft) hard.erase(sp);
    const auto free = convert_all(&hard);
    bool any = false;
    out = overrides_;
    for (auto& sp : soft)
        for (auto& seg : free)
            if (seg.length > 1 && seg.start <= sp.first && sp.first < seg.start + seg.length - 1) {
                out.erase(sp);
                any = true;
                break;
            }
    return any;
}

std::vector<Segment> Composer::convert_all(const Overrides* instead) {
    // convert each maximal run of zh tokens; instead: other picks than the user's ({}: what it
    // would be without them)
    Overrides given;  // (the picks as shown: overrides_shown)
    const Overrides& overrides = instead ? *instead : overrides_shown(given) ? given : overrides_;
    if (!instead) run_contexts_.clear();  // (what is shown: each run's context kept for the list, #51)
    std::vector<Segment> out;
    std::vector<std::pair<int, int>> runs;
    int idx = 0, run_start = 0;
    bool in_run = false;
    std::map<int, size_t> first_token;  // run start -> its first token's index (after_english_char)
    for (size_t k = 0; k < tokens.size(); ++k) {
        const Token& t = tokens[k];
        if (t.kind == Kind::Zh) {
            if (!in_run) {
                run_start = idx;
                in_run = true;
                first_token[idx] = k;
            }
            ++idx;
        } else if (in_run) {
            runs.emplace_back(run_start, idx);
            in_run = false;
        }
    }
    if (in_run) runs.emplace_back(run_start, idx);
    bool starts_buffer = !tokens.empty() && tokens[0].kind == Kind::Zh;
    const LmScorer* model = lm();
    // The model reads each run after what comes before it (run_context): what was just sent (接續前文選字, #37) and
    // the Chinese of the runs before it in the buffer, across English, digits and punctuation (#42). The word sent
    // last (prev) stays for the buffer's very start only.
    const bool en = model && model->model().knows_english();
    std::map<int, ustr> gap;  // (run start -> the EN_MARKs of what came before it, en only)
    if (en) gap = english_gaps();
    ustr earlier;  // (the runs before as units, en only)
    for (auto [a, b] : runs) {
        std::map<std::pair<int, int>, ustr> ov;
        for (auto& [span, v] : overrides)
            if (a <= span.first && span.first + span.second <= b) ov[{span.first - a, span.second}] = v.second;
        std::optional<ustr> prev = a == 0 && starts_buffer ? context_word_ : std::nullopt;
        std::vector<ustr> part(readings.begin() + a, readings.begin() + b);
        // (one syllable and no English word: punctuation, or the next syllable being typed, do not
        // make it a sentence - 輸, is as picked)
        bool alone = readings.size() == 1;
        for (auto& t : tokens)
            if (t.kind == Kind::En) alone = false;
        // (#108: one syllable set apart by spaces or marks - the buffer's edges too: a character picked STRONG_PICKS
        // times counts in full there, as typed alone - findings #362; the model still reads what comes before it)
        bool apart = !alone && b - a == 1 && set_apart(tokens, first_token[a]);
        const LmScorer* run_model = model;
        if (en)
            if (auto g = gap.find(a); g != gap.end()) earlier += g->second;
        if (model) {
            ustr context = run_context(out, en ? &earlier : nullptr);
            if (!context.empty()) run_model = model->view(context);
            if (!instead) run_contexts_[a] = context;
        }
        auto lead = after_english_char(first_token[a], a);
        for (auto& seg : convert(part, lexicon_, &user, ov, bigram_, prev, run_model, alone, lead, apart)) {
            out.push_back(Segment{a + seg.start, seg.length, seg.phrase});
            if (en)
                for (char32_t ch : seg.phrase)
                    if (is_han(ch)) earlier.push_back(ch);
        }
    }
    runs_ = runs;
    return out;
}

std::optional<char32_t> Composer::after_english_char(size_t k, int a) const {
    // the character usually typed right after the English word before tokens[k], syllable a, nothing between
    // (data/after_english.txt, #42: CP + ㄓˊ is 值); a word of letters only, as the table counts them
    // none either when the user picked another character of that syllable clearly more (LEAD_OVER_PICKS: T + 續 twice)
    const Token* t = lexicon_.has_after_english() ? english_before(k) : nullptr;
    if (!t) return std::nullopt;
    std::string word = t->raw;
    for (char& c : word)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    const ustr& reading = readings[static_cast<size_t>(a)];
    auto lead = lexicon_.after_english(word, reading);
    if (lead) {
        const double mine = user.phrase_count(reading, ustr(1, *lead));
        for (auto& [p, s] : lexicon_.lookup({reading}))
            if (!(p.size() == 1 && p[0] == *lead) && user.phrase_count(reading, p) >= mine + LEAD_OVER_PICKS)
                return std::nullopt;
    }
    return lead;
}

size_t Composer::token_index(int start) const {
    size_t k = 0;
    while (k < tokens.size() && tokens[k].start != start) ++k;
    return k;
}

const Token* Composer::english_before(size_t k) const {
    // what after_english.txt and the split keys count (#42): English letters right before tokens[k], nothing between
    if (k == 0 || k > tokens.size()) return nullptr;
    const Token& t = tokens[k - 1];
    return t.kind == Kind::En && !ends_with(t.raw, std::string(" ")) && all_alpha(t.raw) ? &t : nullptr;
}

void Composer::render() {
    // (中日混打: each romaji piece converted once per update - its context is the piece before it, findings #176)
    ja_memo_.clear();
    ja_memo_on_ = true;
    struct Off {
        Composer* c;
        ~Off() {
            c->ja_memo_on_ = false;
            c->ja_memo_.clear();
        }
    } off{this};
    render_text();
}

void Composer::render_text() {
    std::map<int, ustr> chars;
    plain_chars_.clear();
    std::set<int> hidden;  // syllables a shorter Mainland word leaves with nothing shown (位元組 as 字节: 組)
    for (auto& seg : segments_) {
        for (int k = 0; k < seg.length; ++k)
            plain_chars_[seg.start + k] = static_cast<int>(seg.phrase.size()) == seg.length ? ustr(1, seg.phrase[k])
                                          : k == 0 ? seg.phrase : ustr();
        ustr p = shown_phrase(seg.start, seg.length, seg.phrase);
        if (static_cast<int>(p.size()) != seg.length && user.simplified &&
            p != lexicon_.script().to_simplified(seg.phrase))  // (a Mainland word of another length, #32)
            for (int k = 1; k < seg.length; ++k) hidden.insert(seg.start + k);
        for (int k = 0; k < seg.length; ++k)
            chars[seg.start + k] = static_cast<int>(p.size()) == seg.length ? ustr(1, p[k]) : k == 0 ? p : ustr();
    }
    ustr text;
    int idx = 0;
    bool zhuyin_preview = config.text("preview") == "zhuyin";
    wide_.clear();
    plain_by_start_.clear();
    term_hidden_.clear();
    for (auto& t : tokens) {
        if (t.kind == Kind::Zh) {
            auto plain = plain_chars_.find(idx);
            plain_by_start_[t.start] = (plain == plain_chars_.end() ? ustr(U"?") : plain->second).substr(0, 1);
            if (hidden.count(idx)) term_hidden_.insert(t.start);
            auto it = chars.find(idx);
            const ustr shown = it == chars.end() ? ustr(U"?") : it->second;
            text += shown;
            if (shown.size() != 1) wide_[t.start] = static_cast<int>(shown.size());
            ++idx;
        } else if (t.kind == Kind::Fix) {
            text += t.value;
        } else if (t.kind == Kind::Partial) {
            text += zhuyin_preview ? t.value : as_typed(t.start, t.raw);
        } else if (t.kind == Kind::Lit) {
            text += lit_shown(t);
        } else if (is_romaji(t)) {  // 中日混打 (#36): a romaji piece shown as Japanese
            ustr shown = ja_text(t);
            text += shown;
            wide_[t.start] = static_cast<int>(shown.size());
        } else {
            ustr typed = as_typed(t.start, to_utf8(t.value));
            text += config.flag("full_width") ? to_full_width(typed) : typed;
        }
    }
    composition = text;
    if (caret_ && term_hidden_.count(*caret_)) {  // (left there by a stop worked out before it was hidden: the first)
        int best = -1;
        for (auto& t : tokens)
            if (t.kind == Kind::Zh && t.start < *caret_ && !term_hidden_.count(t.start)) best = std::max(best, t.start);
        caret_ = best;
    }
    cursor = caret_ ? tok_offset(*caret_) : static_cast<int>(composition.size());
    suggest();
    // (shown in Simplified characters; what Tab takes is in sugg_actions_, #32 - not a Japanese hint, plan 6)
    // (nor a closing bracket, #97: it owes nothing to the last word - findings #245)
    if (user.simplified &&
        !(!sugg_actions_.empty() && (sugg_actions_[0].type == "japred" || sugg_actions_[0].type == "close"))) {
        for (auto& s : suggestions) s = lexicon_.script().to_simplified(s);
        if (!segments_.empty()) {
            const Segment& last = segments_.back();
            if (shown_phrase(last.start, last.length, last.phrase) != lexicon_.script().to_simplified(last.phrase)) {
                // (the last phrase shown as a Mainland word: a hint from its Taiwan characters would not fit it)
                suggestions.clear();
                sugg_actions_.clear();
                sugg_index = 0;
            }
        }
    }
    replacements.clear();
    repl_actions_.clear();
    if (caret_ && candidates.empty() && !symbol_page && !fill_ && !simulating_) replacement_bar(replacements, repl_actions_);
    if (repl_index >= static_cast<int>(replacements.size())) repl_index = -1;
}

ustr Composer::as_typed(int start, const std::string& keys) const {
    // letters typed with Caps Lock on are kept in raw in the case they would have
    // without it (so "SU3" still reads as zhuyin), and turned back here
    if (caps_.empty()) return U(keys);
    ustr out;
    for (size_t k = 0; k < keys.size(); ++k) {
        char c = keys[k];
        if (contains(caps_, start + static_cast<int>(k))) {
            if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 32);
            else if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
        }
        out.push_back(static_cast<unsigned char>(c));
    }
    return out;
}

ustr Composer::lit_text(const ustr& value, const std::string& key, const Token* tok) const {
    // punctuation and spaces in the width the user chose (key: what was typed; tok: its token, #112), a mark as 標點記憶
    // has it (#83)
    return remembered(lit_base(value, key, -1, tok));
}

ustr Composer::remembered(const ustr& mark) const {
    // the choice in effect for a mark (a closing bracket: the closing one of the choice for its opening one); itself
    // when there is none, or for a space (engine/composer.py _remembered)
    if (mark.empty() || std::all_of(mark.begin(), mark.end(), [](char32_t c) { return c == U' ' || c == U'\u3000'; }))
        return mark;
    ustr o = opener(mark);
    auto choice = user.punct.choice(to_utf8(o));
    if (!choice || *choice == o) return mark;
    if (o != mark) {
        for (auto& [op, cl] : BRACKETS())
            if (op == *choice) return cl;
        return mark;
    }
    return *choice;
}

ustr Composer::lit_base(const ustr& value, const std::string& key, int at, const Token* tok) const {
    // punctuation and spaces in the width the user chose, before 標點記憶 (engine/composer.py _lit_base)
    if (value == U" ") return config.text("space") == "full" || config.flag("full_width") ? FULL_SPACE : U" ";
    if (config.flag("full_width")) return value;
    bool half;
    if (config.flag("punct_follow")) {
        if (at < 0) at = tok ? tok->start : caret_ ? *caret_ : static_cast<int>(raw.size());
        half = follow_half(at, tok, key);
    } else {
        half = config.text("punctuation") == "half";
    }
    return half ? U(key) : value;  // (half: the key as typed - , < ! _)
}

bool Composer::follow_half(int at, const Token* tok, const std::string& key) const {
    // #112 標點跟著前面的字 (the user 2026-11-30): by the nearest character before the mark past spaces and marks, at the
    // start by what was sent last (else Chinese); one joined to English on both sides half always (engine/composer.py
    // _follow_half)
    const size_t n = tokens.size();
    size_t k = n;
    bool own = false;
    if (tok)
        for (size_t i = 0; i < n; ++i)
            if (&tokens[i] == tok) {
                k = i;
                own = true;
                break;
            }
    int end = at;
    if (own) {
        end = tok->start + static_cast<int>(tok->raw.size());
    } else {
        k = 0;
        while (k < n && tokens[k].start < at) ++k;
    }
    const Token* prev = k > 0 ? &tokens[k - 1] : nullptr;
    const size_t a = own ? k + 1 : k;
    const Token* after = a < n ? &tokens[a] : nullptr;
    if (prev && after && prev->start + static_cast<int>(prev->raw.size()) == at && after->start == end &&
        joins_english(*prev, true) && joins_english(*after, false))
        return true;
    if (key == ")" || key == "]" || key == "}") {  // (as its opening bracket, findings #388)
        if (auto opening = open_bracket_before(k)) {
            const ustr& o = *opening;
            return o == U"(" || o == U"[" || o == U"{";
        }
    }
    std::string side;
    for (size_t i = k; i-- > 0;) {
        side = token_side(tokens[i]);
        if (!side.empty()) break;
    }
    if (side.empty()) side = sent_side_.empty() ? "zh" : sent_side_;
    if (side == "ja" && !ja_) side = "zh";  // (日文 off since: no Japanese setting to go by)
    return config.text(side == "zh" ? "punct_after_zh" : side == "en" ? "punct_after_en" : "punct_after_ja") == "half";
}

bool Composer::joins_english(const Token& t, bool at_end) const {
    if (t.kind == Kind::Partial) {  // (letters or digits for now: main.c, findings #391)
        if (t.raw.empty()) return false;
        unsigned char c = static_cast<unsigned char>(at_end ? t.raw.back() : t.raw.front());
        return c < 0x80 && std::isalnum(c);
    }
    // (no space at the end touching the mark: gj typed with one has it at its last - a mark after it is not joined,
    // one before it is: youtube.com with com's space was youtube。com)
    return t.kind == Kind::En && !is_romaji(t) && !t.raw.empty() && (at_end ? t.raw.back() : t.raw.front()) != ' ';
}

std::string Composer::token_side(const Token& t) const {
    if (t.kind == Kind::Zh || t.kind == Kind::Partial) return "zh";
    if (t.kind == Kind::En) return is_romaji(t) ? "ja" : text_side(U(t.raw), false);  // (marks alone: skipped, #389)
    if (t.kind == Kind::Fix) return text_side(t.value, false);
    return "";
}

std::vector<int> Composer::stops() const {
    // raw offsets the caret can stop at: before each Chinese character, and before
    // every key of English, numbers and the rest (103 can be edited)
    std::vector<int> out;
    for (auto& t : tokens) {
        if (t.kind == Kind::Zh || t.kind == Kind::Fix) {
            if (term_hidden_.count(t.start)) continue;  // (inside a shorter Mainland word, 位元組 shown 字节, #32)
            out.push_back(t.start);
        } else {
            for (int k = 0; k < static_cast<int>(t.raw.size()); ++k) out.push_back(t.start + k);
        }
    }
    return out;
}

int Composer::caret_index() const {
    // syllables before the caret (all of them at the end)
    if (!caret_) return static_cast<int>(readings.size());
    int c = 0;
    for (auto& t : tokens)
        if (t.kind == Kind::Zh && t.start < *caret_) ++c;
    return c;
}

static bool is_ascii(const ustr& s) {
    for (char32_t ch : s)
        if (ch >= 128) return false;
    return true;
}

static ustr half_of(const ustr& mark) {
    // a mark's half-width form: itself when ASCII, HALF_WIDTH's (。 is .); else empty. (Only HALF_WIDTH: ／ as / would be
    // a mark in no row, with no way back - findings #182.)
    if (is_ascii(mark)) return mark;
    auto h = HALF_WIDTH().find(mark);
    return h != HALF_WIDTH().end() ? h->second : ustr{};
}

static std::vector<ustr> punct_choices(const ustr& shown) {
    // the marks a mark shown so can become (#53), itself first; empty when it is in no row. A half-width one (a value
    // of HALF_WIDTH: , . ? ...) takes its full-width mark's row with itself first; one with no row of its own (【 … ⁇,
    // picked from a row) every row holding it, merged in the table's order, itself first - whichever row it came from,
    // the way back is there (findings #110, #113: … is in 。's row and in ……'s)
    std::vector<const std::vector<ustr>*> rows;
    auto it = PUNCT_SWAPS().find(shown);
    if (it != PUNCT_SWAPS().end()) rows.push_back(&it->second);
    if (rows.empty())
        for (auto& [full, half] : HALF_WIDTH())
            if (half == shown) {
                auto r = PUNCT_SWAPS().find(full);
                if (r != PUNCT_SWAPS().end()) rows.push_back(&r->second);
                break;
            }
    if (rows.empty())
        for (auto& key : PUNCT_ROW_ORDER()) {
            auto& r = PUNCT_SWAPS().at(key);
            if (std::find(r.begin(), r.end(), shown) != r.end()) rows.push_back(&r);
        }
    if (rows.empty()) return {};
    std::vector<ustr> out{shown};
    for (auto* row : rows)
        for (auto& m : *row)
            if (std::find(out.begin(), out.end(), m) == out.end()) out.push_back(m);
    // (each width its own, the user 2026-11-26: a full-width mark lists the full-width marks of its rows, a half-width
    // one their half-width marks; nothing when nothing else is left)
    std::vector<ustr> kept;
    if (is_ascii(shown)) {
        for (auto& m : out) {
            ustr h = half_of(m);
            if (!h.empty() && std::find(kept.begin(), kept.end(), h) == kept.end()) kept.push_back(h);
        }
    } else {
        for (auto& m : out)
            if (!is_ascii(m)) kept.push_back(m);
    }
    if (kept.size() < 2) return {};
    return kept;
}

static std::optional<ustr> bracket_partner_text(const ustr& /*old_text*/, const ustr& new_text) {
    // what the other bracket of a pair becomes when one becomes new_text (#53); none when it is no bracket (a row
    // holds only openings or only closings: old and new are on one side)
    for (auto& [o, c] : BRACKETS()) {
        if (o == new_text) return c;
        if (c == new_text) return o;
    }
    return std::nullopt;
}

std::optional<ustr> Composer::shown_mark(const Token* tok) const {
    // the text a mark token shows (#53): a typed punctuation key in the width chosen, a joined one as joined
    if (!tok) return std::nullopt;
    if (tok->kind == Kind::Lit) return lit_shown(*tok);
    if (tok->kind == Kind::Fix) return tok->value;
    return std::nullopt;
}

const Token* Composer::bracket_partner(const Token& tok) const {
    // the other bracket of the pair tok opens or closes (#53): for an opening one the first of its own closing ones
    // after it at depth 0, for a closing one the last of its own opening ones before it - brackets of another kind in
    // between do not count (findings #109: 「好:)」); only marks in the text. nullptr: alone
    ustr mine = *shown_mark(&tok), other;
    bool open = is_opening(mine);
    for (auto& [o, c] : BRACKETS())
        if (open ? o == mine : c == mine) other = open ? c : o;
    std::vector<const Token*> marks;
    for (auto& t : tokens) {
        auto s = shown_mark(&t);
        if (s && (*s == mine || *s == other)) marks.push_back(&t);
    }
    auto at = std::find(marks.begin(), marks.end(), &tok);
    if (at == marks.end()) return nullptr;
    int step = open ? 1 : -1, depth = 0;
    for (long long k = (at - marks.begin()) + step; k >= 0 && k < static_cast<long long>(marks.size()); k += step) {
        if (*shown_mark(marks[static_cast<size_t>(k)]) == mine) {
            ++depth;
        } else if (depth == 0) {
            return marks[static_cast<size_t>(k)];
        } else {
            --depth;
        }
    }
    return nullptr;
}

const Token* Composer::trailing_mark() const {
    // the caret at the end (#96): the last token, spaces after it looked past (the user 2026-11-27 「跳過空白換標點」);
    // null when there is none
    for (auto it = tokens.rbegin(); it != tokens.rend(); ++it) {
        auto shown = shown_mark(&*it);
        bool spaces = shown && !shown->empty();
        if (spaces)
            for (char32_t ch : *shown)
                if (ch != U' ' && ch != FULL_SPACE[0]) spaces = false;
        if (!spaces) return &*it;
    }
    return nullptr;
}

bool Composer::punct_list() {
    // the caret before a mark that is in the table (#53), or at the end right after one, spaces looked past (#96, the
    // user 2026-11-27 「A 照你建議」): its row as the candidates
    const Token* tok = caret_ ? caret_token() : trailing_mark();
    auto shown = shown_mark(tok);
    std::vector<ustr> row = shown ? punct_choices(*shown) : std::vector<ustr>{};
    if (row.empty()) return false;
    const Token* partner = is_opening(*shown) || is_closing(*shown) ? bracket_partner(*tok) : nullptr;
    std::vector<Action> actions;
    for (auto& text : row) {
        Action a;
        a.type = "punct";
        a.start = tok->start;
        a.end = tok->start + static_cast<int>(tok->raw.size());
        a.text = text;
        if (partner) {
            if (auto other = bracket_partner_text(*shown, text)) {
                a.pair_start = partner->start;
                a.pair_end = partner->start + static_cast<int>(partner->raw.size());
                a.pair_text = *other;
            }
        }
        actions.push_back(std::move(a));
    }
    candidates = row;
    cand_actions_ = std::move(actions);
    cand_index = 0;
    return true;
}

void Composer::swap_punct(const Action& a) {
    // a mark picked from its row (#53): shown so from now on (fixed, as the replacement bar keeps what it puts), the
    // bracket it pairs with too; the caret past it; nothing learned
    bool at_end = !caret_;  // (#96: picked at the end, the caret stays there, after any spaces)
    std::vector<std::tuple<int, int, ustr>> swaps{{a.start, a.end, a.text}};
    if (a.pair_start >= 0) swaps.emplace_back(a.pair_start, a.pair_end, a.pair_text);
    for (size_t i = 0; i < swaps.size(); ++i)  // (標點記憶, #83: before the swap shows)
        note_swap(std::get<0>(swaps[i]), std::get<1>(swaps[i]), i == 0 ? "swap" : "partner");
    for (auto& [s, e, t] : swaps) {
        Fixed fixed;
        for (auto& [b, v] : fixed_)
            if (v.first <= s || b >= e) fixed[b] = v;
        fixed[s] = {e, t};
        fixed_ = std::move(fixed);
    }
    candidates.clear();
    cand_actions_.clear();
    refresh();
    if (at_end) {
        caret_.reset();
        render();
    } else {
        caret_past(a.end);
    }
}

const std::tuple<int, ustr, ustr, std::string>* Composer::mark_entry(const Token& tok) const {
    auto it = mark_from_.find(tok.start);
    if (it == mark_from_.end() || std::get<0>(it->second) != tok.start + static_cast<int>(tok.raw.size())) return nullptr;
    return &it->second;
}

void Composer::note_swap(int start, int end, const std::string& how) {
    // a mark at start about to be swapped (#83): its default and what it showed before the first swap kept
    const Token* tok = nullptr;
    for (auto& t : tokens)
        if (t.start == start) {
            tok = &t;
            break;
        }
    if (!tok) return;
    if (auto* v = mark_entry(*tok); v && std::get<3>(*v) == "ja") return;  // (the Japanese side, findings #186)
    if (auto* v = mark_entry(*tok); v && std::get<3>(*v) != "mem") {
        mark_from_[start] = {end, std::get<1>(*v), std::get<2>(*v), how};
        return;
    }
    auto* v = mark_entry(*tok);
    ustr def = v ? std::get<1>(*v) : tok->kind == Kind::Lit ? lit_base(tok->value, tok->raw, -1, tok) : tok->value;
    auto shown = shown_mark(tok);
    mark_from_[start] = {end, def, shown ? *shown : ustr(), how};
}

bool Composer::japanese_side() const {
    // see engine/composer.py _japanese_side
    if (!ja_) return false;
    int at = caret_ ? *caret_ : static_cast<int>(raw.size());
    const Token* before = nullptr;
    for (auto& t : tokens) {
        if (t.start >= at) break;
        before = &t;
    }
    if (before) return is_romaji(*before);
    return ja_sent_;  // (kept at the send: the context is cleared after 。 and with the katakana lock, #189)
}

bool Composer::ends_japanese(const Token* last) const {
    if (!ja_ || !last) return false;
    bool mark = last->kind == Kind::Lit || (last->kind == Kind::Fix && last->raw == std::string(1, NAME_MARK_KEY));
    return is_romaji(*last) || (mark && japanese_mark(*last));  // (only a mark by those before it, #191)
}

bool Composer::japanese_mark(const Token& tok) const {
    // see engine/composer.py _japanese_mark
    if (!ja_) return false;
    if (auto* v = mark_entry(tok); v && std::get<3>(*v) == "ja") return true;
    long k = -1;
    for (size_t i = 0; i < tokens.size(); ++i)
        if (&tokens[i] == &tok) k = static_cast<long>(i);
    while (k > 0) {
        --k;
        const Token& t = tokens[static_cast<size_t>(k)];
        if (t.kind == Kind::Lit || (t.kind == Kind::Fix && t.raw == std::string(1, NAME_MARK_KEY))) continue;
        return is_romaji(t);
    }
    return ja_sent_;
}

ustr Composer::lit_shown(const Token& tok) const {
    ustr base = lit_base(tok.value, tok.raw, -1, &tok);
    return japanese_mark(tok) ? base : remembered(base);
}

void Composer::touch_mark(const ustr& def, const ustr& shown) {
    // a mark sent as 標點記憶 had it (#83 with #78): used today
    if (!shown.empty() && def != shown && shown == remembered(def))
        if (!user.punct.touch(to_utf8(opener(def)), opener(shown)).empty()) user.punct.save();
}

std::vector<CorrectionMemory::Change> Composer::learn_marks(int upto) {
    // see engine/composer.py _learn_marks
    std::vector<CorrectionMemory::Change> changes;
    for (auto& tok : tokens) {
        if (tok.start >= upto) break;
        auto shown = shown_mark(&tok);
        if (!shown || shown->empty() ||
            std::all_of(shown->begin(), shown->end(), [](char32_t c) { return c == U' ' || c == U'\u3000'; }))
            continue;
        ustr def, first;
        std::string how;
        if (auto* v = mark_entry(tok)) {
            def = std::get<1>(*v);
            first = std::get<2>(*v);
            how = std::get<3>(*v);
        } else if (tok.kind == Kind::Lit && !japanese_mark(tok)) {
            def = lit_base(tok.value, tok.raw, -1, &tok);
            first = *shown;
            how = "mem";
        } else {
            continue;
        }
        std::vector<CorrectionMemory::Change> c;
        if (how == "swap" && *shown != first) {
            auto row = punct_choices(def);
            if (*shown == def || std::find(row.begin(), row.end(), *shown) != row.end())
                c = user.punct.record(to_utf8(opener(def)), opener(*shown));
        } else if (how == "mem" && *shown != def && *shown == remembered(def)) {
            c = user.punct.touch(to_utf8(opener(def)), opener(*shown));
        }
        changes.insert(changes.end(), c.begin(), c.end());
    }
    if (!changes.empty()) user.punct.save();
    return changes;
}

std::vector<std::optional<std::pair<ustr, char32_t>>> Composer::sent_units(int upto) const {
    // see engine/composer.py _sent_units
    std::map<int, char32_t> chars;
    for (auto& seg : segments_)
        if (static_cast<int>(seg.phrase.size()) == seg.length)
            for (int k = 0; k < seg.length; ++k) chars[seg.start + k] = seg.phrase[static_cast<size_t>(k)];
    std::vector<std::optional<std::pair<ustr, char32_t>>> units;
    int idx = 0;
    for (auto& t : tokens) {
        if (t.start >= upto) break;
        if (t.kind == Kind::Zh) {
            auto ch = chars.find(idx);
            if (ch != chars.end() && idx < static_cast<int>(readings.size()))
                units.emplace_back(std::make_pair(readings[static_cast<size_t>(idx)], ch->second));
            else
                units.emplace_back(std::nullopt);
            ++idx;
        } else if (auto_zhuyin_.count(t.start) && t.value.size() == 1) {  // (#104: 好ㄉ as sent, ㄏㄠˇ-~ㄉ)
            units.emplace_back(std::make_pair(ZHUYIN_TEXT + t.value, t.value[0]));
        } else if (!units.empty() && units.back()) {
            units.emplace_back(std::nullopt);
        }
    }
    return units;
}

std::vector<CorrectionMemory::Change> Composer::touch_corrections(int upto) {
    // see engine/composer.py _touch_corrections
    auto& memory = user.corrections;
    std::vector<CorrectionMemory::Change> changes;
    if (!memory.loaded()) return changes;
    const auto& codes = memory.codes();
    auto add = [&](std::vector<CorrectionMemory::Change> c) { changes.insert(changes.end(), c.begin(), c.end()); };
    for (size_t k = 0; k < tokens.size(); ++k) {
        const Token& t = tokens[k];
        if (t.start >= upto) break;
        std::string keys = rstrip(t.raw);
        if (t.kind == Kind::En) {
            if (!exact_.count(t.start) && codes.count(keys)) {
                add(memory.touch(keys, U("en")));
                continue;
            }
            // (as typed, no syllable there: 817 a number - findings #184 - and digits right after English, CP56)
            if (table_.autocorrect || is_code(keys)) {
                auto c = memory.choice(keys);
                if (c && c->empty()) add(memory.touch(keys, U("")));
            }
            for (size_t i = 1; i < keys.size(); ++i)
                if (all_alpha(keys.substr(0, i)) && !std::isalpha(static_cast<unsigned char>(keys[i]))) {
                    std::string split = split_keys(keys.substr(0, i), keys.substr(i));
                    auto c = memory.choice(split);
                    if (c && c->empty()) add(memory.touch(split, U("")));
                    break;
                }
            continue;
        }
        if (t.kind != Kind::Zh) continue;
        if (const Token* before = english_before(k)) {
            std::string split = split_keys(before->raw, keys);
            auto choice = memory.choice(split);
            if (choice && !choice->empty() && t.value == *choice) add(memory.touch(split, *choice));
        }
        if (!(table_.autocorrect || is_code(keys)) || exact_.count(t.start)) continue;
        auto choice = memory.choice(keys);
        if (!choice || *choice == U("en")) continue;
        if ((choice->empty() && t.corrected.empty()) || (!choice->empty() && t.value == *choice))
            add(memory.touch(keys, *choice));
    }
    if (!changes.empty()) memory.save();
    return changes;
}

const Token* Composer::caret_token() const {
    // the token the caret is before or inside
    if (!caret_) return nullptr;
    for (auto& t : tokens)
        if (t.start <= *caret_ && *caret_ < t.start + static_cast<int>(t.raw.size())) return &t;
    return nullptr;
}

int Composer::width(const Token& t) const {
    // characters the token takes in the composition (as render() shows it). A syllable is one
    // character, but for one no character has, shown as its zhuyin (convert: ㄅㄧㄤˇ is four)
    if (t.kind == Kind::Zh) {
        auto it = wide_.find(t.start);
        return it == wide_.end() ? 1 : it->second;
    }
    if (t.kind == Kind::Partial && config.text("preview") != "zhuyin") return static_cast<int>(t.raw.size());
    if (t.kind == Kind::Lit) return static_cast<int>(lit_shown(t).size());  // (_ is —— or _)
    if (is_romaji(t)) {  // (中日混打: as Japanese, render)
        auto it = wide_.find(t.start);
        return it == wide_.end() ? static_cast<int>(t.value.size()) : it->second;
    }
    return static_cast<int>(t.value.size());
}

std::pair<ustr, int> Composer::zhuyin_tip() const {
    const Token* last = tokens.empty() ? nullptr : &tokens.back();
    if (config.text("preview") != "keys_hint" || !last || caret_ || !candidates.empty() || !replacements.empty() ||
        symbol_page)
        return {ustr(), 0};
    if (last->kind == Kind::Partial) return {last->value, tok_offset(last->start)};
    // digits read as a number for now, but the start of a syllable too (18: ㄅㄚ, on its way to 吧)
    if (last->kind == Kind::En && !last->raw.empty() && all_digit(last->raw))
        if (auto parsed = table_.parse_partial(last->raw); parsed && parsed->second)
            return {parsed->first, tok_offset(last->start)};
    return {ustr(), 0};
}

int Composer::tok_offset(int start) const {
    // character offset of raw offset `start` (before a token, or inside one)
    int pos = 0;
    for (auto& t : tokens) {
        if (t.start >= start) return pos;
        int w = width(t);
        if (start < t.start + static_cast<int>(t.raw.size())) {
            if (is_romaji(t)) return pos + ja_offset(t, start - t.start);  // (中日混打: findings #164)
            return pos + std::min(start - t.start, w);
        }
        pos += w;
    }
    return pos;
}

void Composer::splice(int p, int q, const std::string& text) {
    // replace raw[p:q] with text (editing in the middle): the marks on the keys move
    // along, and only the picks before the edit are kept
    int d = static_cast<int>(text.size()) - (q - p);
    int before = 0;
    for (auto& t : tokens)
        if (t.kind == Kind::Zh && t.start < p) ++before;
    Overrides kept;
    for (auto& [sp, v] : overrides_)
        if (sp.first + sp.second <= before) kept[sp] = v;
    overrides_ = std::move(kept);
    for (auto it = context_held_.begin(); it != context_held_.end();)  // (#98, findings #404)
        it = it->first.first < p ? std::next(it) : context_held_.erase(it);
    for (auto it = term_picks_.begin(); it != term_picks_.end();)  // (#32)
        it = it->first.first + it->first.second <= before ? std::next(it) : term_picks_.erase(it);
    forget_replaced(before);
    Fixed fixed;
    for (auto& [a, v] : fixed_) {
        if (v.first <= p) fixed[a] = v;
        else if (a >= q) fixed[a + d] = {v.first + d, v.second};
    }
    fixed_ = std::move(fixed);
    Fixed taken;
    for (auto& [a, v] : taken_) {
        if (v.first <= p) taken[a] = v;
        else if (a >= q) taken[a + d] = {v.first + d, v.second};
    }
    taken_ = std::move(taken);
    {
        std::map<int, std::tuple<int, ustr, ustr, std::string>> marks;  // (標點記憶, #83)
        for (auto& [a, v] : mark_from_) {
            if (std::get<0>(v) <= p) marks[a] = v;
            else if (a >= q) {
                auto w = v;
                std::get<0>(w) += d;
                marks[a + d] = w;
            }
        }
        mark_from_ = std::move(marks);
    }
    {
        std::map<int, int> pairs;  // (#97 findings #341)
        for (auto& [c, o] : pair_from_)
            if (!(p <= c && c < q) && !(p <= o && o < q)) pairs[c < p ? c : c + d] = o < p ? o : o + d;
        pair_from_ = std::move(pairs);
    }
    std::map<int, std::pair<std::string, ustr>> pending;
    for (auto& [x, v] : pending_)
        if (!(p <= x && x < q)) pending[x < p ? x : x + d] = v;
    pending_ = std::move(pending);
    raw = raw.substr(0, p) + text + raw.substr(q);
    for (auto* set : {&forced_, &chinese_, &breaks_, &exact_, &literal_, &caps_}) {
        std::set<int> moved;
        for (int x : *set) {
            if (p <= x && x < q) continue;
            moved.insert(x < p ? x : x + d);
        }
        *set = moved;
    }
}

int Composer::syl_offset(int c) const {
    // character offset just after syllable c-1 (before syllable c)
    int pos = 0, idx = 0;
    for (auto& t : tokens) {
        if (t.kind == Kind::Zh) {
            if (idx == c) return pos;
            ++idx;
        }
        pos += width(t);
    }
    return pos;
}

// ---- Tab completion ------------------------------------------------------------------

void Composer::suggest() {
    // (next_char is asked by name_completion and again below: worked out once while this runs - /code-review)
    struct Once {
        Composer& c;
        explicit Once(Composer& c) : c(c) { c.next_char_cache_.reset(); c.in_suggest_ = true; }
        ~Once() { c.in_suggest_ = false; c.next_char_cache_.reset(); }
    } once(*this);
    suggestions.clear();
    sugg_actions_.clear();
    sugg_index = 0;
    // (中日混打, #36: no English completion after romaji; the Japanese piece at the end gets 純日文's prediction, plan 6)
    if (ja_ && !tokens.empty() && tokens.back().kind == Kind::En) {
        if (is_romaji(tokens.back()) && candidates.empty() && !fill_ && !symbol_page && !caret_) {
            // (#97, findings #246: [ right after romaji is the romaji's 「 - its closing bracket, as anywhere else)
            if (!raw.empty() && raw.back() == '[' && !composition.empty() && config.flag("completion")) {
                ustr last(1, composition.back());
                for (auto& [o, c] : BRACKETS())
                    if (o == last) {
                        Action a;
                        a.type = "close";
                        a.text = c;
                        suggestions = {c};
                        sugg_actions_ = {a};
                        return;
                    }
            }
            ja_suggest(tokens.back());
        }
        return;
    }
    // (nor while the symbol keyboard is up - kept open, #49: Tab and → are its own then, nothing to take it with)
    if (!config.flag("completion") || !candidates.empty() || raw.empty() || fill_ || symbol_page) return;
    // (#97: right after an opening bracket, its closing one - inside a pair too, findings #254)
    if (auto close = closing_bracket()) {
        Action a;
        a.type = "close";
        a.text = *close;
        suggestions = {*close};
        sugg_actions_ = {a};
        return;
    }
    if (caret_) return;  // (only at the end, like the ASUS IME: in the middle the bar is up)
    if (auto custom = custom_completion()) {
        const auto& units = user.custom_entries[custom->first].second;
        ustr label;
        for (size_t i = static_cast<size_t>(custom->l); i < units.size(); ++i) label.push_back(units[i].ch);
        suggestions = {label};
        sugg_actions_ = {*custom};
        return;
    }
    if (auto name = name_completion()) {
        ustr label;
        for (size_t i = after_typed(name->units, name->l); i < name->units.size(); ++i) label.push_back(name->units[i].ch);
        suggestions = {label};
        sugg_actions_ = {*name};
        return;
    }
    std::vector<Action> actions;
    const Token* last = tokens.empty() ? nullptr : &tokens.back();
    // remembered e-mail addresses / English words: the word being typed is a prefix
    // ...within the tokens at the end that are no Chinese: Chinese gets the Chinese hints, English and digits the
    // addresses (#54: 居然 offered a remembered address whose keys start like the last syllable's - 居's first tone is a
    // space too, which rfind took for one between words)
    int run = static_cast<int>(raw.size());
    bool after_zh = false, english = false;
    for (auto t = tokens.rbegin(); t != tokens.rend(); ++t) {
        if (t->kind == Kind::Zh) {
            after_zh = true;
            break;
        }
        run = t->start;
        english = english || t->kind == Kind::En;
    }
    std::set<int> starts;
    size_t sp = raw.rfind(' ');
    int after_space = sp == std::string::npos ? 0 : static_cast<int>(sp) + 1;
    for (size_t k = 0; k < tokens.size(); ++k) {  // (or a space or mark joined from the symbol keyboard, a mark
        const Token& t = tokens[k];                // after Chinese: #52)
        if (word_starts_after(t) || (t.kind == Kind::Lit && after_chinese_mark(tokens, k + 1)))
            after_space = std::max(after_space, t.start + static_cast<int>(t.raw.size()));
    }
    if (after_space >= run) starts.insert(after_space);
    if (last && (last->kind == Kind::En || last->kind == Kind::Partial) && last->start >= run) starts.insert(last->start);
    // ...and the English right after Chinese as one word, one the reading split (我accel: acc + ㄍㄠ unfinished, where
    // only "el" was looked up, #40)
    if (after_zh && english && after_space <= run) starts.insert(run);
    for (int s : std::set<int>(starts))
        if (s < static_cast<int>(raw.size()) && raw[s] == '/') starts.insert(s + 1);  // a slash command: /con -> /continue
    for (int start : starts) {
        if (static_cast<int>(raw.size()) - start >= 3) {
            // (as shown: a capital typed with Caps Lock - /code-review)
            const std::string typed = to_utf8(as_typed(start, raw.substr(start)));
            for (auto& w : user.words_starting(typed)) {
                Action a;
                a.type = "word";
                a.start = start;
                // an English word keeps the case typed (cla -> claude, Cla -> Claude), an e-mail address too (#54);
                // one of 自訂詞彙 is as written there (kaz -> Kazuma, the user's call 2026-11-13)
                a.word = user.custom_english.count(lower(w)) ? w : typed + w.substr(typed.size());
                actions.push_back(a);
            }
        }
    }
    // the English typed at the end: from where the last run of English, symbols and
    // unfinished zhuyin starts (the i of code-revi reads as ㄛ for now)
    int run_start = -1;
    for (auto it = tokens.rbegin(); it != tokens.rend(); ++it) {
        if ((it->kind != Kind::En && it->kind != Kind::Partial && it->kind != Kind::Lit) ||
            ends_with(it->raw, std::string(" ")))
            break;
        run_start = it->start;
    }
    std::string text = run_start >= 0 ? raw.substr(run_start) : std::string();
    // the word being typed: all of it, or the part after - / _ . (code-rev, user/pro)
    size_t w0 = text.size();
    while (w0 > 0 && is_alpha(text[w0 - 1])) --w0;
    bool tail = last && (last->kind == Kind::En || last->kind == Kind::Partial) && text.size() - w0 >= 3 &&
                (w0 == 0 || std::string("-/_.").find(text[w0 - 1]) != std::string::npos);
    if (tail) {
        // English word: complete from the common-word list
        std::string p = lower(text.substr(w0));
        auto bucket = english_.complete.find(p.substr(0, 3));
        static const std::vector<std::string> none;
        for (auto& w : bucket != english_.complete.end() ? bucket->second : none) {
            if (starts_with(w, p) && w.size() > p.size() + 1) {
                Action a;
                a.type = "word";
                a.start = run_start;
                a.word = text + w.substr(p.size());
                actions.push_back(a);
                break;
            }
        }
    } else if (last && last->kind == Kind::Zh) {
        for (auto& a : next_char()) actions.push_back(a);
    }
    if (!actions.empty()) {
        const Action& a = actions[0];
        ustr label;
        if (a.type == "word") {
            std::string l = a.word.substr(raw.size() - a.start);
            label = U(caps_lock_ && !user.custom_english.count(lower(a.word)) ? upper(l) : l);
        } else {
            label = a.text;
        }
        suggestions = {label};
        sugg_actions_ = {a};
    }
}

std::vector<Composer::Action> Composer::next_char() {
    if (!in_suggest_) return next_char_now();
    if (!next_char_cache_) next_char_cache_ = next_char_now();
    return *next_char_cache_;
}

std::vector<Composer::Action> Composer::next_char_now() {
    // 神 -> 奇: the character most likely to come next, judged from the phrases
    // that start with what was just typed (longest context first); one Tab could not fix there comes
    // with the rest of its likeliest word (抹 is ㄇㄛˋ only in 拐彎抹角: see engine/composer.py _next_char)
    if (runs_.empty() || runs_.back().second != static_cast<int>(readings.size())) return {};
    auto [a, b] = runs_.back();
    // (個人詞庫's words come whole before this: custom_completion; the user's own Chinese before the dictionary, #80)
    if (auto remembered = remembered_next(a, b); !remembered.empty()) return remembered;
    for (int k = std::min(4, b - a); k > 0; --k) {
        int s = b - k;
        ustr typed;  // (as chosen: Traditional, #32)
        for (int i = s; i < b; ++i)
            if (auto it = plain_chars_.find(i); it != plain_chars_.end()) typed += it->second;
        std::vector<std::pair<std::pair<ustr, ustr>, double>> wv;  // (char, reading) -> summed probability
        std::vector<std::pair<double, const Completion*>> likeliest;  // wv's order: its likeliest phrase
        std::vector<ustr> part(readings.begin() + s, readings.begin() + b);
        for (auto* c : lexicon_.completions(part)) {
            if (starts_with(c->phrase, typed) && c->phrase.size() == c->syls.size()) {
                std::pair<ustr, ustr> key{ustr(1, c->phrase[k]), c->syls[k]};
                double add = std::pow(10.0, corpus_unigram(bigram_, lexicon_, c->phrase, c->score));
                auto it = std::find_if(wv.begin(), wv.end(), [&](auto& e) { return e.first == key; });
                if (it == wv.end()) {
                    wv.emplace_back(key, 0.0 + add);
                    likeliest.emplace_back(add, c);
                } else {
                    it->second = it->second + add;
                    auto& l = likeliest[it - wv.begin()];
                    if (add > l.first) l = {add, c};
                }
            }
        }
        if (!wv.empty()) {
            auto top = wv.begin();
            for (auto it = wv.begin(); it != wv.end(); ++it)
                if (it->second > top->second) top = it;
            Action act;
            act.type = "next";
            act.s = s;
            act.text = top->first.first;
            act.readings = {top->first.second};
            std::vector<ustr> rds(part), chars;
            for (char32_t ch : typed) chars.push_back(ustr(1, ch));
            rds.push_back(top->first.second);
            chars.push_back(top->first.first);
            if (pin_way(rds, chars) == PinWay::None) {  // the rest of its likeliest word, Tab writes it whole
                const Completion* c = likeliest[top - wv.begin()].second;
                act.text = c->phrase.substr(k);
                act.readings.assign(c->syls.begin() + k, c->syls.end());
            }
            return {act};
        }
    }
    return {};
}

std::optional<Composer::Action> Composer::custom_completion() {
    // a word of 自訂詞彙 (Chinese or mixed) whose keys start with what is typed from the start of a token,
    // CUSTOM_MIN_WEIGHT of it typed (see engine/composer.py _custom_completion): Action{type "custom", start,
    // text the word, l the units typed, first its place in custom_entries}
    const auto& entries = user.custom_entries;
    if (entries.empty() || raw.empty()) return std::nullopt;
    std::set<int> starts;
    for (auto& t : tokens) starts.insert(t.start);
    std::map<int, std::string> typed_lower;  // (each start's keys in lower case, once)
    for (int s : starts) typed_lower[s] = lower(raw.substr(s));
    if (custom_prep_version_ != user.custom_version || custom_prep_.size() != entries.size()) {
        // (what depends on the entries alone: once per reload of 個人詞庫, not on every key - /code-review 2026-11-13)
        custom_prep_.assign(entries.size(), CustomPrep{});
        for (size_t order = 0; order < entries.size(); ++order) {
            const auto& units = entries[order].second;
            CustomPrep& prep = custom_prep_[order];
            bool writable = true;  // (a 注音 that is none - ？ from 框選查詢: Tab could not write the word)
            for (auto& u : units) {
                prep.keys.push_back(u.zh ? table_.reading_to_keys(u.reading) : std::string(1, static_cast<char>(u.ch)));
                if (u.zh && prep.keys.back().find('?') != std::string::npos) writable = false;
                prep.full += prep.keys.back();
            }
            prep.full = lower(prep.full);
            std::vector<std::pair<std::vector<ustr>, std::vector<ustr>>> runs;  // the runs of Chinese characters
            bool in_run = false;
            for (auto& u : units) {
                if (u.zh) {
                    if (!in_run) runs.emplace_back();
                    runs.back().first.push_back(u.reading);
                    runs.back().second.push_back(ustr(1, u.ch));
                }
                in_run = u.zh;
            }
            bool pinnable = true;
            for (auto& [rds, chars] : runs)
                if (pin_way(rds, chars) == PinWay::None) pinnable = false;
            prep.usable = writable && pinnable;
        }
        custom_prep_version_ = user.custom_version;
    }
    std::optional<std::tuple<int, double, int>> best_rank;
    std::optional<Action> best;
    for (size_t order = 0; order < entries.size(); ++order) {
        const auto& [text, units] = entries[order];
        const CustomPrep& prep = custom_prep_[order];
        if (!prep.usable) continue;
        const std::vector<std::string>& keys = prep.keys;
        const std::string& full = prep.full;
        for (int s : starts) {
            if (best_rank && s > std::get<0>(*best_rank)) break;
            const std::string& typed = typed_lower[s];
            if (typed.empty() || typed.size() >= full.size() || !starts_with(full, typed)) continue;
            size_t done = 0, pos = 0;
            while (done < units.size() && pos + keys[done].size() <= typed.size()) pos += keys[done++].size();
            int weight = 0;
            for (size_t i = 0; i < done; ++i)
                weight += units[i].zh ? 2 : (is_alpha(units[i].ch) || is_digit(units[i].ch)) ? 1 : 0;
            if (weight < CUSTOM_MIN_WEIGHT) continue;
            if (units[0].zh && !shown_as(s, units, keys, static_cast<int>(done))) continue;
            std::tuple<int, double, int> rank{s, -user.custom_picks.count(text), static_cast<int>(order)};
            if (!best_rank || rank < *best_rank) {
                best_rank = rank;
                Action act;
                act.type = "custom";
                act.start = s;
                act.text = text;
                act.l = static_cast<int>(done);
                act.first = static_cast<int>(order);
                best = act;
            }
        }
    }
    return best;
}

bool Composer::shown_as(int s, const std::vector<CustomUnit>& units, const std::vector<std::string>& keys,
                        int done) const {
    // the first two Chinese characters of a word starting with Chinese, typed from raw offset s, are shown
    // as the word writes them
    int pos = s, seen = 0;
    for (int i = 0; i < done; ++i) {
        if (units[i].zh && seen < 2) {
            ++seen;
            const Token* tok = nullptr;
            for (auto& t : tokens)
                if (t.start == pos && t.kind == Kind::Zh) {
                    tok = &t;
                    break;
                }
            // (the character as chosen, Traditional: what the word writes, #32)
            auto plain = tok ? plain_by_start_.find(pos) : plain_by_start_.end();
            if (!tok || plain == plain_by_start_.end() || plain->second != ustr(1, units[i].ch)) return false;
        }
        pos += static_cast<int>(keys[i].size());
    }
    return true;
}

void Composer::take_custom(const Action& action) {
    // Tab on a word of 自訂詞彙: the rest of its keys, its English kept English and its Chinese characters fixed
    // as written; counted for the order of words that start alike
    // (the word by its text: 個人詞庫 may have been read again since the hint - dictionary.json saved meanwhile)
    const ustr text = action.text;
    auto entry = std::find_if(user.custom_entries.begin(), user.custom_entries.end(),
                              [&](const auto& e) { return e.first == text; });
    if (entry == user.custom_entries.end()) return;
    const std::vector<CustomUnit> units = entry->second;
    take_units(action.start, units);
    user.custom_picks.record(text);
}

void Composer::take_units(int start, const std::vector<CustomUnit>& units, int name_typed) {
    // the keys from raw offset start to the end replaced by those of units (see engine/composer.py _take_units):
    // a lit unit (the · of a character's name) is NAME_MARK_KEY shown as it (fixed_)
    std::vector<std::string> keys;
    std::string all;
    for (auto& u : units) {
        keys.push_back(u.zh ? table_.reading_to_keys(u.reading)
                            : u.lit ? std::string(1, NAME_MARK_KEY) : std::string(1, static_cast<char>(u.ch)));
        all += keys.back();
    }
    // (as an edit from start: what was picked or taken from the bar there goes - the word is written as it is)
    splice(start, static_cast<int>(raw.size()), all);
    int pos = start;
    int prev = -1;  // 0 English, 1 space, 2 Chinese, 3 lit
    std::vector<std::tuple<int, std::vector<ustr>, std::vector<ustr>>> runs;
    for (size_t i = 0; i < units.size(); ++i) {
        const auto& u = units[i];
        int kind = u.zh ? 2 : u.lit ? 3 : u.ch == U' ' ? 1 : 0;
        if (kind != prev) {
            if (prev >= 0) breaks_.insert(pos);
            if (kind == 0) forced_.insert(pos);
            else if (kind == 2) runs.emplace_back(pos, std::vector<ustr>{}, std::vector<ustr>{});
        }
        if (kind == 2) {
            chinese_.insert(pos);
            std::get<1>(runs.back()).push_back(u.reading);
            std::get<2>(runs.back()).push_back(ustr(1, u.ch));
        } else if (kind == 3) {
            fixed_[pos] = {pos + static_cast<int>(keys[i].size()), ustr(1, u.ch)};
        }
        pos += static_cast<int>(keys[i].size());
        prev = kind;
    }
    refresh();
    if (name_typed >= 0) {
        int s = 0;
        for (auto& t : tokens)
            if (t.kind == Kind::Zh && t.start < start) ++s;
        pin_name(s, units, name_typed);
        return;
    }
    for (auto& [at, rds, chars] : runs) {
        int s = 0;
        for (auto& t : tokens)
            if (t.kind == Kind::Zh && t.start < at) ++s;
        pin(s, rds, chars);
    }
}

void Composer::pin_name(int s, const std::vector<CustomUnit>& units, int typed) {
    // a character's name written from syllable s: the part typed a pick, learned when sent; the rest kept with
    // it, fixed but not learned (see engine/composer.py _pin_name)
    std::vector<const CustomUnit*> zh;
    for (auto& u : units)
        if (u.zh) zh.push_back(&u);
    int end = s + static_cast<int>(zh.size());
    // what was typed of its first part (before its first ·) is the pick; what a pick there kept goes on with it
    int head = 0;
    for (auto& u : units) {
        if (!u.zh || head == typed) break;
        ++head;
    }
    std::pair<int, int> by{s, std::max(head, 1)};
    Overrides kept;
    for (auto& [sp, v] : overrides_) {
        if (!(sp.first + sp.second <= s || sp.first >= end)) continue;
        Pin w = v;
        if (w.kept && !(w.by.first + w.by.second <= s || w.by.first >= end)) w.by = by;
        kept[sp] = w;
    }
    overrides_ = std::move(kept);
    Pin first;
    for (int i = 0; i < by.second && i < static_cast<int>(zh.size()); ++i) {
        first.first.push_back(zh[i]->reading);
        first.second.push_back(zh[i]->ch);
    }
    overrides_[by] = first;
    int idx = s, run_start = -1;
    Pin run;
    auto flush = [&]() {
        if (run_start >= 0) {
            run.kept = true;
            run.by = by;
            overrides_[{run_start, static_cast<int>(run.second.size())}] = run;
        }
        run = Pin();
        run_start = -1;
    };
    for (auto& u : units) {
        if (!u.zh) {
            flush();
            continue;
        }
        if (idx >= s + by.second) {
            if (run_start < 0) run_start = idx;
            run.first.push_back(u.reading);
            run.second.push_back(u.ch);
        }
        ++idx;
    }
    flush();
}

std::optional<Composer::Action> Composer::name_completion() {
    // a character's name whose first parts (2+ characters) end what is typed, shown as written there, from where
    // a word starts on screen (see engine/composer.py _name_completion): Action{type "name", s its first syllable,
    // text the name as written, units from s, l the units typed}
    if (tokens.empty() || tokens.back().kind != Kind::Zh) return std::nullopt;
    int b = static_cast<int>(readings.size());
    // a word of the dictionary going on from where a part starts, or before it, keeps the next character
    // (巴基斯 -> 坦 of 巴基斯坦, not 基斯·艾洛·溫德米爾)
    std::vector<Action> nxt = next_char();
    int since = nxt.empty() ? b : nxt[0].s;
    std::optional<std::tuple<int, double, int>> best_rank;
    std::optional<Action> best;
    for (auto& seg : segments_) {
        int s = seg.start;
        if (b - s < 2 || since <= s) continue;
        std::vector<ustr> rds(readings.begin() + s, readings.begin() + b);
        const auto& starts = lexicon_.name_starts(rds);
        if (starts.empty()) continue;
        ustr typed;
        for (int i = s; i < b; ++i)  // (Traditional, #32)
            if (auto it = plain_chars_.find(i); it != plain_chars_.end()) typed += it->second.substr(0, 1);
        bool word = false;
        for (auto& [p, score] : lexicon_.lookup(rds))
            if (p == typed && score > NAME_SCORE) word = true;
        if (word) continue;
        for (size_t order = 0; order < starts.size(); ++order) {
            const NameStart& n = starts[order];
            if (n.typed != typed) continue;
            std::tuple<int, double, int> rank{s, -user.custom_picks.count(n.written), static_cast<int>(order)};
            if (!best_rank || rank < *best_rank) {
                best_rank = rank;
                Action act;
                act.type = "name";
                act.s = s;
                act.text = n.written;
                act.units = n.rest;
                act.l = static_cast<int>(n.typed.size());
                best = act;
            }
        }
    }
    return best;
}

void Composer::dot_name(int s, int l, const ustr& written) {
    // a character's name picked whole: written with its · (see engine/composer.py _dot_name): its first part a
    // pick, the rest kept with it
    std::vector<int> cuts;
    std::vector<CustomUnit> units;
    int at = s, first = -1;
    for (char32_t c : written) {
        CustomUnit u;
        u.ch = c;
        if (c == U'·') {
            u.lit = true;
            cuts.push_back(at);
            if (first < 0) first = at - s;
        } else {
            u.zh = true;
            u.reading = at < static_cast<int>(readings.size()) ? readings[at] : ustr();
            ++at;
        }
        units.push_back(u);
    }
    // (as it was shown before the pick)
    std::map<int, char32_t> shown;
    for (auto& seg : segments_)
        if (static_cast<int>(seg.phrase.size()) == seg.length)
            for (int k = 0; k < seg.length; ++k) shown[seg.start + k] = seg.phrase[k];
    int head = first < 0 ? at - s : first;
    pin_name(s, units, head);
    // what follows in the run stays as shown: after the · it is read anew (see engine/composer.py _dot_name)
    int end = s + l, run_end = end;
    for (auto& [a, b] : runs_)
        if (a <= s && s < b) run_end = b;
    std::pair<int, int> by{s, head};
    for (int k = end; k < run_end; ++k) {
        auto it = shown.find(k);
        if (it == shown.end()) continue;
        bool covered = false;
        for (auto& [sp, v] : overrides_)
            if (sp.first <= k && k < sp.first + sp.second) covered = true;
        std::vector<ustr> rd{readings[k]};
        if (covered || !lexicon_.has(rd, ustr(1, it->second))) continue;
        Pin p;
        p.first = rd;
        p.second = ustr(1, it->second);
        p.kept = true;
        p.by = by;
        overrides_[{k, 1}] = p;
    }
    // (a NAME_MARK_KEY is no syllable: the picks, numbered by syllable, stay as they are - splice would drop
    // those after it)
    const Overrides keep_overrides = overrides_;
    const auto keep_replaced = replaced_;
    std::vector<int> zh;
    for (auto& t : tokens)
        if (t.kind == Kind::Zh) zh.push_back(t.start);
    for (auto it = cuts.rbegin(); it != cuts.rend(); ++it) {  // (from the right: an insertion moves what is after it)
        int pos = zh[*it];
        splice(pos, pos, std::string(1, NAME_MARK_KEY));
        fixed_[pos] = {pos + 1, U"·"};
    }
    overrides_ = keep_overrides;
    replaced_ = keep_replaced;
}

void Composer::take_name(const Action& action) {
    // Tab on a character's name: written whole as the list writes it, counted
    int k = 0, start = -1;
    for (auto& t : tokens)
        if (t.kind == Kind::Zh && k++ == action.s) {
            start = t.start;
            break;
        }
    if (start < 0) return;
    take_units(start, action.units, action.l);
    user.custom_picks.record(action.text);
}

void Composer::ja_suggest(const Token& t) {
    // see engine/composer.py _ja_suggest
    if (!config.flag("ja_predict")) return;
    ustr kana, pending, spaces;
    auto path = ja_path(t, kana, pending, spaces);
    if (!spaces.empty() || path.empty()) return;
    JaComposer jc(ja_->table, ja_->d, config);
    jc.set_state(kana, path, ja_pins_of(t, kana));
    jc.kana_lock = ja_lock_;
    auto segs = jc.segments();
    const JaSegment& last = segs.back();
    for (auto& p : jc.pins)
        if (p.end > last.begin) return;
    ustr reading = kana.substr(static_cast<size_t>(last.begin));
    if (reading.size() < 2) return;
    const JaNode* before = nullptr;
    for (auto& n : path)
        if (n.end <= last.begin) before = &n;
    int prev_sid = before ? ja_word_sid(ja_->d, ja_->bigram, *before) : (ja_->bigram ? ja_prev_sid(t) : -1);
    auto preds = ja_predict(ja_->predict, &user.ja_phrases, reading, pending, ja_->table, ja_->d, ja_->bigram, prev_sid);
    if (preds.empty()) return;
    suggestions = {jc.shown(preds[0])};
    Action a;
    a.type = "japred";
    a.start = t.start;
    a.first = last.begin;
    a.ja_preds = preds;
    sugg_actions_ = {a};
}

void Composer::take_ja(const Action& a) {
    // see engine/composer.py _take_ja
    const Token* t = nullptr;
    for (auto& x : tokens)
        if (x.start == a.start) t = &x;
    if (!t) return;
    ustr kana, pending, spaces;
    auto path = ja_path(*t, kana, pending, spaces);
    JaComposer jc(ja_->table, ja_->d, config);
    jc.kana_lock = ja_lock_;
    const JaPhrase& p = a.ja_preds[0];
    int b = a.first;
    if (static_cast<size_t>(b) > kana.size() || p.reading.compare(0, kana.size() - b, kana, b, ustr::npos) != 0) return;
    auto keys = ja_->table.to_romaji(p.reading.substr(kana.size() - static_cast<size_t>(b)));
    if (!keys) return;
    const JaNode* first = nullptr;
    const JaNode* lastn = nullptr;
    for (auto& n : path)
        if (n.begin >= b) {
            if (!first) first = &n;
            lastn = &n;
        }
    int lid = p.lid >= 0 ? p.lid : (first ? first->lid : ja_->d.unknown_id);
    int rid = p.rid >= 0 ? p.rid : (lastn ? lastn->rid : ja_->d.unknown_id);
    raw = raw.substr(0, raw.size() - pending.size()) + to_utf8(*keys);
    ustr new_kana = kana.substr(0, static_cast<size_t>(b)) + p.reading;
    std::vector<JaPin> pins;
    auto it = ja_pins_.find(a.start);
    if (it != ja_pins_.end()) {
        const ustr& kept = it->second.first;
        for (auto& q : it->second.second)
            if (q.end <= b && kana.substr(0, std::min<size_t>(q.end, kana.size())) ==
                                  kept.substr(0, std::min<size_t>(q.end, kept.size())))
                pins.push_back(q);
    }
    pins.push_back(JaPin{b, static_cast<int>(new_kana.size()), jc.shown(p), lid, rid});
    ja_pins_[a.start] = {new_kana, pins};
    ja_predicted_[a.start] = {b, static_cast<int>(new_kana.size()), a.ja_preds};  // (for ↓ on it, findings #196)
}

std::vector<CorrectionMemory::Change> Composer::learn_fragments(int upto) {
    // #80: the Chinese sent before raw offset upto, 2-4 characters at a time - each run of syllables shown as characters,
    // no English, mark or 注音文 between - one more send of each (once a send; in effect already: renewed, #78). See
    // engine/composer.py _learn_fragments
    std::vector<std::vector<std::pair<ustr, char32_t>>> runs;
    std::vector<std::pair<ustr, char32_t>> run;
    auto units = sent_units(upto);
    units.emplace_back(std::nullopt);
    for (auto& u : units) {
        if (!u || starts_with(u->first, ZHUYIN_TEXT)) {
            if (run.size() >= 2) runs.push_back(run);
            run.clear();
        } else {
            run.push_back(*u);
        }
    }
    auto& memory = user.zh_fragments;
    std::set<std::pair<std::string, ustr>> seen;
    std::vector<CorrectionMemory::Change> changes;
    for (auto& r : runs)
        for (size_t i = 0; i + 1 < r.size(); ++i)
            for (size_t n = 2; n <= std::min<size_t>(4, r.size() - i); ++n) {
                std::string key;
                ustr text;
                for (size_t j = i; j < i + n; ++j) {
                    if (j > i) key += '-';
                    key += to_utf8(r[j].first);
                    text += r[j].second;
                }
                if (!seen.insert({key, text}).second) continue;
                auto now = memory.choice(key);
                auto c = now && *now == text ? memory.touch(key, text) : memory.record(key, text);
                changes.insert(changes.end(), c.begin(), c.end());
            }
    if (!changes.empty()) memory.save_later();  // (written after the reply: after_reply)
    return changes;
}

void Composer::after_reply() {
    // once the engine replied to a key (engine_main; the traces after each key): the fragments a send learned written
    // (#80, findings #385), then warm (engine/composer.py after_reply)
    user.zh_fragments.flush();
    warm();
}

Composer::FragmentsBefore Composer::fragments_before() const {
    // #80 改了就忘: what is shown before a pick, by syllable as numbered then (engine/composer.py _fragments_before)
    FragmentsBefore f;
    for (auto& t : tokens)
        if (t.kind == Kind::Zh) f.starts.push_back(t.start);
    for (auto& seg : segments_)
        if (static_cast<int>(seg.phrase.size()) == seg.length)
            for (int k = 0; k < seg.length; ++k) f.chars[seg.start + k] = seg.phrase[static_cast<size_t>(k)];
    f.readings = readings;
    f.runs = runs_;
    return f;
}

void Composer::forget_fragments(std::pair<int, int> picked, const FragmentsBefore& before) {
    // #80 改了就忘: a character the user picked away takes the fragments sent with it there - every window of 2-4
    // syllables over it, as shown before the pick, inside its run; before and after matched by raw offset (findings
    // #378) (engine/composer.py _forget_fragments)
    auto [s, l] = picked;
    std::vector<int> zh;
    for (auto& t : tokens)
        if (t.kind == Kind::Zh) zh.push_back(t.start);
    const int nzh = static_cast<int>(zh.size());
    std::map<int, char32_t> now;  // raw offset -> the character shown there now
    for (auto& seg : segments_)
        if (static_cast<int>(seg.phrase.size()) == seg.length)
            for (int k = 0; k < seg.length; ++k)
                if (seg.start + k < nzh) now[zh[static_cast<size_t>(seg.start + k)]] = seg.phrase[static_cast<size_t>(k)];
    std::map<int, int> then;  // raw offset -> the syllable's number before
    for (size_t n = 0; n < before.starts.size(); ++n) then.emplace(before.starts[n], static_cast<int>(n));
    std::vector<int> changed;
    for (int k = s; k < std::min(s + l, nzh); ++k) {
        int at = zh[static_cast<size_t>(k)];
        auto o = then.find(at);
        if (o == then.end()) continue;
        auto c = before.chars.find(o->second);
        if (c == before.chars.end()) continue;
        auto n = now.find(at);
        if (n == now.end() || n->second != c->second) changed.push_back(o->second);
    }
    auto& memory = user.zh_fragments;
    bool gone = false;
    for (int k : changed) {
        const std::pair<int, int>* run = nullptr;
        for (auto& r : before.runs)
            if (r.first <= k && k < r.second) {
                run = &r;
                break;
            }
        if (!run) continue;
        const int a = run->first, b = run->second;
        for (int n = 2; n <= 4; ++n)
            for (int i = std::max(a, k - n + 1); i <= std::min(k, b - n); ++i) {
                std::string key;
                ustr text;
                bool all = true;
                for (int j = i; j < i + n && all; ++j) {
                    auto it = before.chars.find(j);
                    if (it == before.chars.end() || j >= static_cast<int>(before.readings.size())) {
                        all = false;
                        break;
                    }
                    if (j > i) key += '-';
                    key += to_utf8(before.readings[static_cast<size_t>(j)]);
                    text += it->second;
                }
                if (all) gone = memory.forget_choice(key, text) || gone;
            }
    }
    if (gone) memory.save();
}

std::vector<Composer::Action> Composer::remembered_next(int a, int b) {
    // #80: Tab's next character from the user's own Chinese, ahead of the dictionary's - a word picked from the list (the
    // pick memory, once is enough) or a fragment sent twice - whose readings and characters start with the last ones
    // typed: the longest typed first, at the same length a word picked first (findings #379); one Tab cannot write left
    // out (findings #380) (engine/composer.py _remembered_next)
    struct Found {
        double n;
        int day;
        ustr word;
        std::vector<ustr> syls;
    };
    for (int k = std::min(4, b - a); k > 0; --k) {
        int s = b - k;
        ustr typed;
        for (int i = s; i < b; ++i)
            if (auto it = plain_chars_.find(i); it != plain_chars_.end()) typed += it->second;
        if (static_cast<int>(typed.size()) != k) continue;
        std::vector<ustr> part(readings.begin() + s, readings.begin() + b);
        for (int picks = 1; picks >= 0; --picks) {
            if (!picks && k > 3) continue;  // (a fragment is 2-4 characters: one more than typed)
            std::vector<Found> found;
            if (picks) {
                ustr head = join(part, U'-') + U'-';
                for (auto& [key, bucket] : user.phrases) {
                    if (!starts_with(key, head)) continue;
                    std::vector<ustr> syls = split(key, U'-');
                    for (auto& [p, _] : bucket) {
                        double n = user.phrase_count(key, p);
                        if (n >= 1 && p.size() == syls.size() && starts_with(p, typed)) {
                            int day = 0;
                            if (auto* days = user.phrase_used.find(key))
                                if (auto* d = days->find(p)) day = *d;
                            found.push_back({n, day, p, syls});
                        }
                    }
                }
            } else {
                auto& memory = user.zh_fragments;
                for (auto& [text, syls, n] : memory.starting(part, typed)) {
                    std::string key;
                    for (size_t j = 0; j < syls.size(); ++j) key += (j ? "-" : "") + to_utf8(syls[j]);
                    found.push_back({n, memory.day(key, text).value_or(0), text, syls});
                }
            }
            const Found* best = nullptr;
            Action best_act;
            for (auto& f : found) {
                auto act = writable_next(s, part, typed, f.word, f.syls);
                if (!act) continue;
                if (!best || std::tie(f.n, f.day, f.word, f.syls) > std::tie(best->n, best->day, best->word, best->syls)) {
                    best = &f;
                    best_act = *act;
                }
            }
            if (best) return {best_act};
        }
    }
    return {};
}

std::optional<Composer::Action> Composer::writable_next(int s, const std::vector<ustr>& part, const ustr& typed,
                                                        const ustr& word, const std::vector<ustr>& syls) const {
    // the "next" action of a remembered word or fragment: its next character, else the rest of it (Tab writes it
    // whole), or none when Tab could write neither (findings #380) (engine/composer.py _writable_next)
    const size_t k = typed.size();
    Action act;
    act.type = "next";
    act.s = s;
    std::vector<ustr> rds(part), chars;
    for (char32_t ch : typed) chars.push_back(ustr(1, ch));
    rds.push_back(syls[k]);
    chars.push_back(ustr(1, word[k]));
    if (pin_way(rds, chars) != PinWay::None) {
        act.text = ustr(1, word[k]);
        act.readings = {syls[k]};
        return act;
    }
    rds.pop_back();
    chars.pop_back();
    rds.insert(rds.end(), syls.begin() + static_cast<std::ptrdiff_t>(k), syls.end());
    for (size_t j = k; j < word.size(); ++j) chars.push_back(ustr(1, word[j]));
    if (pin_way(rds, chars) != PinWay::None) {
        act.text = word.substr(k);
        act.readings.assign(syls.begin() + static_cast<std::ptrdiff_t>(k), syls.end());
        return act;
    }
    return std::nullopt;
}

std::vector<CorrectionMemory::Change> Composer::ja_learn(int upto, std::vector<CorrectionMemory::Change>* picked) {
    // see engine/composer.py _ja_learn
    std::vector<CorrectionMemory::Change> changes;
    if (!ja_) return changes;
    JaUser* user_layer = ja_user();
    for (auto& t : tokens) {
        if (t.start >= upto) break;
        if (!is_romaji(t)) continue;
        ustr kana, pending, spaces;
        auto path = ja_path(t, kana, pending, spaces);
        if (path.empty()) continue;
        // (選字學習, plan 7: with 預測提示 off too; under a kana lock nothing renewed, findings #225)
        auto p = user_layer->learn_sent(path, ja_pins_of(t, kana), ja_lock_ == "auto");
        if (picked) picked->insert(picked->end(), p.begin(), p.end());
        if (!config.flag("ja_predict")) continue;
        JaComposer jc(ja_->table, ja_->d, config);
        jc.set_state(kana, path, ja_pins_of(t, kana));
        jc.kana_lock = ja_lock_;
        std::vector<std::pair<ustr, ustr>> items;
        for (auto& s : jc.segments()) items.emplace_back(kana.substr(s.begin, s.end - s.begin), s.surface);
        size_t n = items.size();
        for (size_t i = 0; i + 1 < n; ++i)
            items.emplace_back(items[i].first + items[i + 1].first, items[i].second + items[i + 1].second);
        for (auto& [reading, surface] : items)
            if (ja_phrase_ok(reading, surface)) {
                auto c = ja_learn_phrase(user.ja_phrases, reading, surface);  // (findings #195)
                changes.insert(changes.end(), c.begin(), c.end());
            }
    }
    if (!changes.empty()) user.ja_phrases.save();
    return changes;
}

static std::optional<ustr> closing_of(const std::optional<ustr>& shown) {
    // an opening bracket's closing one (half-width [ { too), or none
    if (!shown) return std::nullopt;
    for (auto& [o, c] : BRACKETS())
        if (o == *shown) return c;
    if (*shown == U"[") return ustr(U"]");
    if (*shown == U"{") return ustr(U"}");
    if (*shown == U"\"") return ustr(U"\"");  // (the same mark both ways, the user 2026-11-29)
    return std::nullopt;
}

static bool is_closer(const std::optional<ustr>& shown) {
    if (!shown) return false;
    for (auto& [o, c] : BRACKETS())
        if (c == *shown) return true;
    return *shown == U"]" || *shown == U"}" || *shown == U"\"";
}

std::optional<ustr> Composer::open_bracket_before(size_t k) const {
    // #112 (findings #388): the opening bracket shown that a closing one typed after tokens[0..k) closes - the nearest
    // one not closed yet, whatever its kind; told by their keys or text, only the one found shown (findings #393); none
    // left in the buffer: the last sent and not closed (findings #394) (engine/composer.py _open_bracket_before)
    size_t depth = 0;
    for (size_t i = k; i-- > 0;) {
        const Token& t = tokens[i];
        if (t.kind == Kind::Lit) {
            if (t.raw == ")" || t.raw == "]" || t.raw == "}") {
                ++depth;
            } else if (t.raw == "(" || t.raw == "[" || t.raw == "{") {
                if (depth == 0) return shown_mark(&t);
                --depth;
            }
        } else if (t.kind == Kind::Fix && !t.value.empty() && t.value != U"\"") {
            std::optional<ustr> v = t.value;
            if (is_closer(v)) {
                ++depth;
            } else if (closing_of(v)) {
                if (depth == 0) return v;
                --depth;
            }
        }
    }
    if (depth < sent_open_.size()) return ustr(1, sent_open_[sent_open_.size() - 1 - depth]);
    return std::nullopt;
}

static ustr still_open(ustr open, const ustr& text) {
    // #112 (findings #394): the opening brackets not closed yet after text is sent (engine/composer.py _still_open)
    for (char32_t ch : text) {
        std::optional<ustr> c = ustr(1, ch);
        if (closing_of(c) && ch != U'"') {
            open += ch;
        } else if (is_closer(c) && ch != U'"' && !open.empty()) {
            open.pop_back();
        }
    }
    return open.size() > 20 ? open.substr(open.size() - 20) : open;
}

std::optional<ustr> Composer::closing_bracket() const {
    // #97 (the user 2026-11-27): the token before the caret an opening bracket of the table (half-width ( [ { too), the
    // caret at the end or only closing brackets after it (findings #254: a pair inside a pair Tab closed): its closing
    // one; a half-width " (the user 2026-11-29): with an odd number of them, the last one opens
    if (tokens.empty()) return std::nullopt;
    int quotes = 0;
    for (auto& t : tokens)
        if (shown_mark(&t) == std::optional<ustr>(U"\"")) ++quotes;
    const Token* last = &tokens.back();
    if (caret_) {
        last = nullptr;
        const Token* first_after = nullptr;
        for (auto& t : tokens) {
            if (t.start < *caret_) {
                last = &t;
            } else {
                if (t.kind != Kind::Fix || !is_closer(shown_mark(&t))) return std::nullopt;
                if (!first_after) first_after = &t;
            }
        }
        if (!first_after || !last) return std::nullopt;
        auto open = shown_mark(last);
        auto close = closing_of(open);
        if (!close) return std::nullopt;
        if (*close != *open) {
            int opens = 0, closes = 0;
            for (auto& t : tokens) {
                auto m = shown_mark(&t);
                if (m == open) ++opens;
                else if (m == close) ++closes;
            }
            if (opens <= closes) return std::nullopt;  // (paired already, 「|」 - not 「「|」, findings #259)
        }
    }
    // (中日混打: a [ typed alone is not settled - romaji typed after it joins it as 「 - so no hint until it is; a fixed
    // closing bracket would not follow it, findings #248-#250)
    if (ja_ && last->kind == Kind::Lit && last->raw == "[") return std::nullopt;
    auto shown = shown_mark(last);
    if (shown == std::optional<ustr>(U"\"") && quotes % 2 == 0) return std::nullopt;  // (each one paired: "|" or "")
    return closing_of(shown);
}

void Composer::close_between(const ustr& close) {
    // see engine/composer.py _close_between (#97; findings #341: it remembers its opening bracket)
    int at = caret_ ? *caret_ : static_cast<int>(raw.size());
    std::optional<int> opener = opener_before(at);
    join_symbol(close);
    if (at < static_cast<int>(raw.size())) {
        caret_ = at;
        if (opener) pair_from_[at] = *opener;
    }
    render();
}

std::optional<std::pair<int, const Token*>> Composer::empty_pair() const {
    // see engine/composer.py _empty_pair (#97 findings #341 #346)
    if (!caret_) return std::nullopt;
    const Token* nxt = nullptr;
    for (auto& t : tokens)
        if (t.start == *caret_) nxt = &t;
    auto opener = opener_before(*caret_);
    if (!nxt || !opener || nxt->kind != Kind::Fix) return std::nullopt;
    auto it = pair_from_.find(nxt->start);
    if (it == pair_from_.end() || it->second != *opener) return std::nullopt;
    return std::make_pair(*opener, nxt);
}

std::optional<int> Composer::opener_before(int at) const {
    // see engine/composer.py _opener_before (#97 findings #346: in 中日混打 the [ is one of the romaji's keys)
    for (auto& t : tokens)
        if (t.start + static_cast<int>(t.raw.size()) == at) {
            if (is_romaji(t))
                return at > 0 && is_open_pair_key(raw[at - 1]) ? std::optional<int>(at - 1) : std::nullopt;
            return t.start;
        }
    return std::nullopt;
}

bool Composer::japanese_at_caret() const {
    // see engine/composer.py _japanese_at_caret (findings #339)
    if (!ja_) return false;
    for (auto it = tokens.rbegin(); it != tokens.rend(); ++it) {
        if (caret_ && it->start >= *caret_) continue;
        if (it->kind == Kind::Lit || (it->kind == Kind::Fix && it->raw == std::string(1, NAME_MARK_KEY))) continue;
        return is_romaji(*it);
    }
    return ja_sent_;
}

void Composer::settle_custom(int upto) {
    // see engine/composer.py _settle_custom (#104 findings #340 #347: only those up to the pick)
    for (auto& [sp, pin] : overrides_)
        if (pin.kept && pin.by == CUSTOM && sp.first + sp.second <= upto) pin.by = BAR;
}

bool Composer::pair_close(char ch) {
    // see engine/composer.py _pair_close (#97, the user 2026-11-29: 「 then 」 - the caret between them)
    if (!candidates.empty() || fill_ || symbol_page || repl_index >= 0 || raw.empty() || romaji_before_caret())
        return false;
    auto close = closing_bracket();
    if (!close) return false;
    auto p = PUNCT().find(ch);
    ustr base = lit_base(p != PUNCT().end() ? p->second : ustr(1, static_cast<char32_t>(ch)), std::string(1, ch));
    if (base.empty() || (*close != base && *close != remembered(base))) return false;  // (findings #338)
    close_between(*close);
    return true;
}

bool Composer::romaji_before_caret() const {
    // #97 findings #261-#265 (engine/composer.py _romaji_before_caret): the caret right after a romaji token and right
    // before a closing bracket joined there (Tab's): a closing key typed here may join the romaji (kore] これ」, korez]
    // これ』) or not (kore3] これ3]) - the tokenizer's whole-text choice: the key goes in as ever and
    // drop_doubled_closer looks at what it typed
    if (!caret_ || !candidates.empty() || fill_ || symbol_page || repl_index >= 0) return false;
    bool fix_after = false, romaji_before = false;
    for (auto& t : tokens) {
        if (t.start == *caret_) fix_after = t.kind == Kind::Fix;
        if (t.start + static_cast<int>(t.raw.size()) == *caret_) romaji_before = is_romaji(t);
    }
    return fix_after && romaji_before;
}

void Composer::drop_doubled_closer(int at, const PicksState& saved) {
    // after a closing key went in at `at`, right after romaji: the text before the caret now ends with the very closing
    // bracket joined after it - the key is taken back and the caret moves past that bracket (type-over, findings #261);
    // the bracket stays: the keys after it are read from that cut (findings #266); the picks after it come back with
    // the raw as it was (saved before the key, findings #268)
    if (!caret_ || *caret_ != at + 1) return;
    for (auto& t : tokens) {
        if (t.start != *caret_) continue;
        if (t.kind != Kind::Fix) return;
        auto mark = shown_mark(&t);
        int n = mark ? static_cast<int>(mark->size()) : 0;
        if (!n || cursor < n || composition.substr(cursor - n, n) != *mark) return;
        int end = t.start - 1 + static_cast<int>(t.raw.size());
        splice(at, at + 1, "");
        caret_ = at;
        refresh();
        term_picks_ = saved.terms;  // (the raw as before the key: the same syllables, the same numbers)
        picks_back({saved.starts, saved.overrides});
        std::vector<int> now;
        for (auto& z : tokens)
            if (z.kind == Kind::Zh) now.push_back(z.start);
        if (now == saved.starts) replaced_ = saved.replaced;
        caret_past(end);
        return;
    }
}

bool Composer::type_over(char ch, bool ctrl) {
    // #97 findings #255 (the user 2026-11-28): a closing key typed right before a closing bracket joined there (Tab's,
    // Ctrl + a mark's) that is just what the key would type now (its width, 標點記憶 - findings #258: a ] typed in English
    // inside 「…」 is a ], an inner 』 is not the outer 」): the caret moves past it, no second one. ctrl: Ctrl + the key
    if ((ch != ']' && ch != '}' && ch != ')' && ch != '"') || !caret_ || !candidates.empty() || fill_ || symbol_page ||
        repl_index >= 0)
        return false;
    for (auto& t : tokens) {
        if (t.start != *caret_) continue;
        if (t.kind != Kind::Fix) return false;
        if (!is_closer(shown_mark(&t))) return false;  // (only a closing bracket - findings #337)
        auto p = PUNCT().find(ch);
        ustr base;
        if (ctrl) base = p != PUNCT().end() ? p->second : ustr();
        else base = lit_base(p != PUNCT().end() ? p->second : ustr(1, static_cast<char32_t>(ch)), std::string(1, ch), *caret_);
        // (what the key types right after romaji is the tokenizer's: seen after it went in, drop_doubled_closer)
        if (!ctrl && romaji_before_caret()) return false;
        // (on the side the key types on: findings #338 #339)
        if (base.empty() || shown_mark(&t) != (japanese_at_caret() ? base : remembered(base))) return false;
        caret_past(t.start + static_cast<int>(t.raw.size()));
        return true;
    }
    return false;
}

void Composer::take_suggestion() {
    const Action action = sugg_actions_[sugg_index];
    if (action.type == "close") {  // (#97: the closing bracket after it, the caret between the two)
        close_between(action.text);
        return;
    }
    if (action.type == "japred") {
        take_ja(action);
    } else if (action.type == "custom") {
        take_custom(action);
    } else if (action.type == "name") {
        take_name(action);
    } else if (action.type == "word") {
        int start = action.start;
        if (caps_lock_ && !user.custom_english.count(lower(action.word))) {
            // what was typed stays; the rest comes in capitals, like the label
            int end = static_cast<int>(raw.size());
            std::string rest = lower(action.word.substr(end - start));
            raw += rest;
            for (size_t k = 0; k < rest.size(); ++k)
                if (is_alpha(rest[k])) caps_.insert(end + static_cast<int>(k));
        } else {
            raw = raw.substr(0, start) + action.word;
            std::set<int> c;
            for (int i : caps_)
                if (i < start) c.insert(i);
            caps_ = c;
        }
        std::set<int> f, ch, li;
        for (int i : forced_)
            if (i < start) f.insert(i);
        f.insert(start);
        for (int i : chinese_)
            if (i < start) ch.insert(i);
        for (int i : literal_)
            if (i < start) li.insert(i);
        forced_ = f;
        chinese_ = ch;
        literal_ = li;
        std::set<int> br, ex;
        for (int i : breaks_)
            if (i < start) br.insert(i);
        breaks_ = br;
        for (int i : exact_)
            if (i < start) ex.insert(i);
        exact_ = ex;
    } else {
        int s = action.s;
        int b = static_cast<int>(readings.size());
        std::vector<ustr> shown;
        for (int i = s; i < b; ++i) {  // (as chosen: Traditional, #32)
            auto it = plain_chars_.find(i);
            shown.push_back(it == plain_chars_.end() ? ustr() : it->second.substr(0, 1));
        }
        for (auto& r : action.readings) raw += table_.reading_to_keys(r);
        // Tab accepts what is on screen as well as the new character(s): pin them all
        std::vector<ustr> rds(readings.begin() + s, readings.begin() + b);
        rds.insert(rds.end(), action.readings.begin(), action.readings.end());
        for (char32_t ch : action.text) shown.push_back(ustr(1, ch));
        pin(s, rds, shown);
    }
    caret_.reset();
    refresh();
}

void Composer::pin_kept(int start, const std::vector<ustr>& rds, const ustr& han) {
    // see engine/composer.py _pin_kept (#104 findings #332)
    int end = start + static_cast<int>(rds.size());
    if (start < 0 || han.size() != rds.size()) return;
    for (auto& [sp, pin] : overrides_)
        if (sp.first < end && start < sp.first + sp.second) return;
    std::vector<ustr> chars;
    for (char32_t ch : han) chars.push_back(ustr(1, ch));
    PinWay way = pin_way(rds, chars);
    if (way == PinWay::Chars) {
        for (size_t k = 0; k < rds.size(); ++k)
            overrides_[{start + static_cast<int>(k), 1}] = Pin{{rds[k]}, chars[k], true, CUSTOM};
    } else if (way == PinWay::Phrase) {
        overrides_[{start, static_cast<int>(rds.size())}] = Pin{rds, han, true, CUSTOM};
    }
}

Composer::PinWay Composer::pin_way(const std::vector<ustr>& rds, const std::vector<ustr>& chars) const {
    // how pin fixes chars over rds: each a character of the dictionary under its syllable, the run a
    // dictionary word, or not at all
    bool all_single = true;
    for (size_t i = 0; i < rds.size(); ++i)
        if (!lexicon_.has({rds[i]}, chars[i])) all_single = false;
    if (all_single) return PinWay::Chars;
    ustr phrase;
    for (auto& c : chars) phrase += c;
    if (lexicon_.has(rds, phrase)) return PinWay::Phrase;
    // (a word of 個人詞庫 is one too: 拍胸脯保證, 脯 no character of its own - Tab writes it whole, #13)
    if (auto it = user.custom.find(join(rds, U'-')); it != user.custom.end() &&
        std::find(it->second.begin(), it->second.end(), phrase) != it->second.end())
        return PinWay::Phrase;
    return PinWay::None;
}

void Composer::pin(int start, const std::vector<ustr>& rds, const std::vector<ustr>& chars) {
    // fix chars[i] for syllable start+i: one character at a time where the
    // dictionary has it alone, else the whole run as one phrase
    auto covered = [&](int i) {
        for (auto& [span, v] : overrides_)
            if (!v.kept && span.first <= i && i < span.first + span.second) return true;
        return false;
    };
    PinWay way = pin_way(rds, chars);
    if (way == PinWay::Chars) {
        for (size_t i = 0; i < rds.size(); ++i) {
            int at = start + static_cast<int>(i);
            if (!covered(at)) overrides_[{at, 1}] = {{rds[i]}, chars[i]};
        }
        return;
    }
    ustr phrase;
    for (auto& c : chars) phrase += c;
    if (way == PinWay::Phrase) {
        int end = start + static_cast<int>(rds.size());
        // a phrase pin replaces every pin it overlaps; what a pick of the user's has outside it stays,
        // kept with this pin (私鑰 picked, Tab adds 匙 as 鑰匙: 私 was guessed again, 斯鑰匙), and so
        // does what a pick it replaces had kept (before a pick, or of an earlier Tab's word)
        std::vector<std::pair<std::pair<int, int>, Pin>> cut;
        std::set<std::pair<int, int>> gone;
        for (auto& [sp, v] : overrides_)
            if (!(sp.first + sp.second <= start || sp.first >= end)) gone.insert(sp);
        {  // (what it takes the place of comes back when this pin goes: put_back)
            Replaced rec;
            for (auto& [sp, v] : overrides_)
                if (gone.count(sp) || (v.kept && gone.count(v.by))) rec.was[sp] = v;
            for (auto& sp : gone)
                if (auto it = replaced_.find(sp); it != replaced_.end()) {
                    rec.earlier[sp] = std::move(it->second);
                    replaced_.erase(it);
                }
            if (!rec.was.empty()) replaced_[{start, static_cast<int>(rds.size())}] = std::move(rec);
        }
        Overrides kept;
        for (auto& [sp, v] : overrides_) {
            if (!gone.count(sp)) {
                Pin pin = v;
                if (pin.kept && gone.count(pin.by)) pin.by = {start, static_cast<int>(rds.size())};
                kept[sp] = pin;
            } else if (!v.kept && (sp.first < start || sp.first + sp.second > end)) {
                cut.emplace_back(sp, v);
            }
        }
        kept[{start, static_cast<int>(rds.size())}] = {rds, phrase};
        overrides_ = std::move(kept);
        for (auto& [sp, v] : cut) {
            if (static_cast<int>(v.second.size()) != sp.second) continue;
            for (int k = sp.first; k < sp.first + sp.second; ++k) {
                if (start <= k && k < end) continue;
                ustr ch(1, v.second[k - sp.first]);
                if (!lexicon_.has({v.first[k - sp.first]}, ch)) continue;
                bool covered = false;
                for (auto& [span, _] : overrides_)
                    if (span.first <= k && k < span.first + span.second) covered = true;
                if (!covered)
                    overrides_[{k, 1}] = Pin{{v.first[k - sp.first]}, ch, true, {start, static_cast<int>(rds.size())}};
            }
        }
    }
}

// ---- candidates ------------------------------------------------------------------------

bool Composer::open_candidates(bool end_mark) {
    if (!open_list(end_mark)) return false;
    if (user.simplified && !(!cand_actions_.empty() && cand_actions_[0].type == "ja"))
        simplified_list();  // (not a Japanese 文節's list: its words are Japanese - findings #166)
    return true;
}

void Composer::simplified_list() {
    // 簡體輸出 (#32): the Mainland words of the phrase where the list is (the one the caret is in, the last at
    // the end) first, then the Taiwan phrase, then the rest; every label in Simplified characters
    int n = static_cast<int>(readings.size());
    int at = n ? std::min(caret_index(), n - 1) : -1;
    const Segment* seg = nullptr;
    for (auto& sg : segments_)
        if (sg.start <= at && at < sg.start + sg.length) {
            seg = &sg;
            break;
        }
    bool phrases = false;
    for (auto& a : cand_actions_)
        if (a.type == "phrase") phrases = true;
    if (seg && phrases) {
        auto terms = lexicon_.script().mainland_terms(seg->phrase);
        if (!terms.empty()) {
            std::vector<ustr> labels;
            std::vector<Action> actions;
            for (auto& t : terms) {
                Action a;
                a.type = "term";
                a.s = seg->start;
                a.l = seg->length;
                a.text = seg->phrase;
                a.term = t;
                labels.push_back(t);
                actions.push_back(a);
            }
            Action back;
            back.type = "phrase";
            back.s = seg->start;
            back.l = seg->length;
            back.text = seg->phrase;
            labels.push_back(seg->phrase);
            actions.push_back(back);
            candidates.insert(candidates.begin(), labels.begin(), labels.end());
            cand_actions_.insert(cand_actions_.begin(), actions.begin(), actions.end());
        }
    }
    std::vector<ustr> out;
    std::vector<Action> actions;
    std::set<ustr> seen;
    for (size_t i = 0; i < candidates.size(); ++i) {
        ustr shown = lexicon_.script().to_simplified(candidates[i]);
        if (!seen.insert(shown).second) continue;  // (two Traditional words written the same: the first)
        out.push_back(shown);
        actions.push_back(cand_actions_[i]);
    }
    candidates = std::move(out);
    cand_actions_ = std::move(actions);
    cand_index = 0;
}

static std::map<int, char32_t> chars_of(const std::vector<Segment>& segments);  // (below; open_list reads it, #51)

bool Composer::open_list(bool end_mark) {
    // end_mark: at the end, a mark there lists its row (#96); undo_commit opens the last word's list instead
    cand_expanded = false;
    cand_first = 0;
    if (ja_token()) {  // 中日混打 (#36): a Japanese 文節's candidates
        std::vector<ustr> labels;
        std::vector<Action> actions;
        ja_candidates(labels, actions);
        if (labels.empty()) return false;
        candidates = labels;
        cand_actions_ = actions;
        cand_index = 0;
        return true;
    }
    if (!caret_ && !tokens.empty() && auto_zhuyin_.count(tokens.back().start)) {
        // (#104: a learned 注音文 read at the end, 好ㄉ: the number back)
        Action a;
        a.type = "zhuyin_back";
        a.start = tokens.back().start;
        ustr back = std::get<2>(auto_zhuyin_.at(a.start));  // (the keys as they read before: 2, x, ，)
        if (back.empty()) {  // (5 + space read as 之 before: what its keys read as in the text, tried out - #329)
            Action u;
            u.type = "unfix";
            u.start = a.start;
            u.whole = false;
            back = preview(u, a.start, a.start + static_cast<int>(tokens.back().raw.size()));
        }
        candidates = {back};
        cand_actions_ = {a};
        cand_index = 0;
        return true;
    }
    // (映射詞彙 first: only at the end, where a code ending in a mark - tw. - comes before the mark's row, findings
    // #236; in the middle it offers nothing and the mark's row comes first as ever)
    std::vector<ustr> labels;
    std::vector<Action> actions;
    shortcut_candidates(labels, actions);
    if (labels.empty() && (end_mark || caret_) && punct_list()) return true;
    if (labels.empty()) {  // (a code 代碼記憶 reads as English: back as before first, mp3 允)
        const Token* at = caret_ ? caret_token() : (tokens.empty() ? nullptr : &tokens.back());
        if (learned_code(at)) correction_choices(at, labels, actions);
    }
    if (labels.empty()) chinese_alternatives(labels, actions);
    if (!labels.empty()) {
        candidates = labels;
        cand_actions_ = actions;
        cand_index = 0;
        return true;
    }
    {
        const Token* at = caret_ ? caret_token() : (tokens.empty() ? nullptr : &tokens.back());
        correction_choices(at, labels, actions);
        if (!labels.empty()) {
            candidates = labels;
            cand_actions_ = actions;
            cand_index = 0;
            return true;
        }
    }
    if (const Token* at = caret_token(); at && at->kind != Kind::Zh)
        return false;  // a word or number after the caret that reads no other way
    if (auto alone = digit_zhuyin_alone()) {  // (#104: 2 + space, or 2 picked as ㄉ before: ㄉ with the first ↓)
        candidates = {alone->text};
        cand_actions_ = {*alone};
        cand_index = 0;
        return true;
    }
    int n = static_cast<int>(readings.size());
    if (n == 0 && !digits_as_zhuyin_) {
        bool number = false;
        for (auto& t : tokens)
            if (t.kind == Kind::En && all_digit(rstrip(t.raw))) number = true;
        if (number) {
            // a number like 104: the user wants it as zhuyin (半) after all
            digits_as_zhuyin_ = true;
            caret_.reset();
            refresh();
            n = static_cast<int>(readings.size());
            if (n == 0) return false;  // waiting for its tone (10 + 4 = 辦)
        }
    }
    const Token* last = tokens.empty() ? nullptr : &tokens.back();
    if (!caret_ && last && last->kind == Kind::En) {
        // the word or number just typed reads no other way (not the Chinese before it), unless
        // it is 注音文 picked before or in 個人詞庫 (1j8: ㄅㄨㄚ)
        ustr sym = table_.bare(rstrip(last->raw));
        // (#104: one letter with a space after it right after Chinese, 好x + space: its 注音文 too, as 好2 + space)
        std::string lkeys = rstrip(last->raw);
        bool letter = last->raw == lkeys + " " && !key_sym(lkeys).empty() && tokens.size() > 1 &&
                      tokens[tokens.size() - 2].kind == Kind::Zh && !caps_.count(last->start);  // (findings #333)
        if (sym.empty() || !(known_zhuyin_text(sym) || letter)) return false;
        Action a;
        a.type = "bare";
        a.start = last->start;
        a.text = sym;
        candidates = {sym};
        cand_actions_ = {a};
        cand_index = 0;
        return true;
    }
    std::optional<Action> bare;
    bool bare_first = false;  // (#104: 好2 + space - its 注音文 first, the user 2026-11-29)
    if (!caret_ && last && last->kind == Kind::Partial) {
        auto zp = zhuyin_punct(table_);
        bool punct = last->raw.size() == 1 && zp.count(last->raw[0]) && chinese_before(tokens.size() - 1);
        if (!punct) {
            // 注音文: an unfinished syllable can go out as the bare symbols (1 -> ㄅ)
            Action a;
            a.type = "bare";
            a.start = last->start;
            a.text = last->value;
            bare = a;
        }
    } else if (!caret_) {
        if (ustr sym = space_after_digit(); !sym.empty()) {
            // (#104: 好2 + space - the digit's 注音文 with the space its first tone, as for 好2; first in the list)
            Action a;
            a.type = "bare";
            a.start = tokens[tokens.size() - 2].start;
            a.text = sym;
            bare = a;
            bare_first = true;
        }
    }
    // shown as zhuyin (preview "zhuyin": su is ㄋㄧ): the keys as typed too, or there is no way back to them
    std::optional<Action> typed;
    if (bare && last->kind == Kind::Partial && config.text("preview") == "zhuyin") {
        Action a;
        a.type = "typed";
        a.word = last->raw;
        a.start = last->start;
        typed = a;
    }
    if (n == 0) {
        if (bare) {
            candidates = {bare->text};
            cand_actions_ = {*bare};
            cand_index = 0;
            if (typed) {
                candidates.push_back(as_typed(last->start, last->raw));
                cand_actions_.push_back(*typed);
            }
        }
        return bare.has_value();
    }
    int c = caret_index();
    // like the ASUS IME: the character after the caret, and the phrases starting there
    // (caret before 你 in 你好: 你好, 妳好, 你, 妳...); at the end, the last character
    int t = c < n ? c : n - 1;
    std::optional<std::pair<int, int>> run;
    for (auto& r : runs_) {
        if (r.first <= t && t < r.second) {
            run = r;
            break;
        }
    }
    if (!run) return false;
    int b_end = run->second;
    std::vector<std::pair<int, int>> spans;
    for (int l = c < n ? std::min(MAX_PHRASE_LEN, b_end - t) : 1; l > 0; --l) spans.emplace_back(t, l);
    // a syllable only a longer word of 個人詞庫 has (the ㄅㄞ˙ of 掰掰) has no character of its own: the
    // word it is in (↓ on it showed nothing)
    for (auto& [syllables, index] : table_.words_with(readings[t])) {
        int s0 = t - static_cast<int>(index), l = static_cast<int>(syllables.size());
        if (run->first <= s0 && s0 + l <= b_end && std::equal(syllables.begin(), syllables.end(), readings.begin() + s0) &&
            std::find(spans.begin(), spans.end(), std::pair<int, int>{s0, l}) == spans.end())
            spans.emplace_back(s0, l);
    }
    std::unordered_set<ustr> seen;
    std::unordered_map<ustr, double> single;  // the characters of syllable t -> their scores (a syllable 注音自動校正 swapped, #51)
    for (auto [s0, l] : spans) {
        std::vector<ustr> part(readings.begin() + s0, readings.begin() + s0 + l);
        for (auto& [p, score] : phrase_candidates(part, lexicon_, &user, true)) {
            if (seen.insert(p).second) {
                const ustr* written = lexicon_.name_written(p);  // (a character's name with its ·: #14)
                labels.push_back(written ? *written : p);
                Action act;
                act.type = "phrase";
                act.s = s0;
                act.l = l;
                act.text = p;
                actions.push_back(act);
                if (l == 1 && s0 == t) single.emplace(p, score);
            }
        }
    }
    {
        const Token* tok = nullptr;
        int k = 0;
        for (auto& x : tokens)
            if (x.kind == Kind::Zh && k++ == t) {
                tok = &x;
                break;
            }
        if (tok && (tok->corrected == "valid" || tok->corrected == "tone")) {
            // 注音自動校正 swapped the syllable (xl3 read as 好 in 你好): what the keys typed spell (老); or put a tone in
            // (5k1u0: 這邊): the other tones of the keys typed (哲, 遮). Picked, they are read as typed / the syllable
            // keeps that tone from then on (refresh). (#51: what the user typed must be easy to pick back.) The first
            // ORIG_FIRST of them right after the first candidate (現 second at 信 in 台北市信義區), the rest among the
            // syllable's characters: by how they read in the sentence with 長句選字加強 on, else by their scores
            // (engine/composer.py _open_list, _sentence_order, merge_by_score)
            struct Ranked {
                ustr label;
                Action act;
                double score;
            };
            auto merge_by_score = [](const std::vector<Ranked>& block, const std::vector<Ranked>& rest) {
                std::vector<Ranked> merged;
                size_t i = 0, j = 0;
                while (i < block.size() || j < rest.size()) {
                    if (j < rest.size() && (i >= block.size() || rest[j].score > block[i].score))
                        merged.push_back(rest[j++]);
                    else
                        merged.push_back(block[i++]);
                }
                return merged;
            };
            struct Typed {
                ustr p;
                double score;
                ustr r;
            };
            std::vector<ustr> typed_readings;
            std::vector<Typed> found;
            if (tok->corrected == "valid") {
                typed_readings.push_back(tok->orig);
                for (auto& [p, score] : phrase_candidates({tok->orig}, lexicon_, &user)) found.push_back({p, score, tok->orig});
            } else {
                for (auto& r : table_.toned_forms(tok->raw))
                    if (r != tok->value) typed_readings.push_back(r);
                for (auto& r : typed_readings)
                    for (auto& [p, score] : phrase_candidates({r}, lexicon_, &user)) found.push_back({p, score, r});
                // (stable: a reading's own order stays)
                std::stable_sort(found.begin(), found.end(), [](const Typed& x, const Typed& y) { return x.score > y.score; });
            }
            std::vector<Ranked> rest;
            for (auto& f : found) {
                if (!seen.insert(f.p).second) continue;
                Action act;
                act.s = t;
                act.text = f.p;
                if (tok->corrected == "valid") {
                    act.type = "exact";
                    act.start = tok->start;
                } else {
                    act.type = "tone";
                    act.reading = f.r;
                }
                rest.push_back({f.p, act, f.score});
            }
            size_t pos = std::min<size_t>(1, labels.size());
            size_t lo = labels.size(), hi = labels.size();
            bool any = false;
            for (size_t i = pos; i < actions.size(); ++i)
                if (actions[i].type == "phrase" && actions[i].s == t && actions[i].l == 1) {
                    if (!any) lo = i;
                    any = true;
                    hi = i + 1;
                }
            std::vector<Ranked> block;
            for (size_t i = lo; i < hi; ++i) block.push_back({labels[i], actions[i], single.at(actions[i].text)});
            std::vector<ustr> syllables{readings[t]};
            syllables.insert(syllables.end(), typed_readings.begin(), typed_readings.end());
            std::vector<Ranked> head, tail;
            // with the model: by the score + its weight * the model's log10 probability of the run with the character
            // put in (at t among the characters of all those syllables together, each one after as convert reads it)
            // (run: the run of t, found above; nothing typed left to place - every one listed already - leaves the
            // syllable's own order alone)
            const LmScorer* scorer = lm();
            bool typed_single = false;
            for (auto& x : rest)
                if (x.label.size() == 1) typed_single = true;
            ustr text;
            bool sentence = scorer != nullptr && typed_single;
            if (sentence) {  // (after the context convert read the run after: just sent, the runs before)
                auto before = run_contexts_.find(run->first);
                if (before != run_contexts_.end() && !before->second.empty()) scorer = scorer->view(before->second);
            }
            if (sentence) {
                auto chars = chars_of(segments_);
                for (int q = run->first; q < run->second && sentence; ++q) {
                    auto it = chars.find(q);
                    if (it == chars.end()) sentence = false;
                    else text.push_back(it->second);
                }
            }
            if (sentence) {
                std::vector<ustr> rds(readings.begin() + run->first, readings.begin() + run->second);
                size_t i = static_cast<size_t>(t - run->first);
                double w = lm_weight(*scorer);
                std::vector<Ranked> mine, read;
                for (auto& x : rest)
                    if (x.label.size() == 1 && mine.size() < SENTENCE_POOL) mine.push_back(x);
                for (auto& x : block)
                    if (x.label.size() == 1 && read.size() < SENTENCE_POOL) read.push_back(x);
                std::unordered_map<ustr, double> total;
                for (const auto* list : {&mine, &read})
                    for (auto& x : *list) {
                        ustr alt = text;
                        alt[i] = x.label[0];
                        int64_t q = scorer->among_score(text.substr(0, i), x.label[0], syllables);
                        for (size_t j = i + 1; j < alt.size() && j <= i + SENTENCE_RIGHT; ++j)
                            q += scorer->char_score(alt.substr(0, j), alt[j], rds[j]);
                        total[x.label] = x.score + w * (static_cast<double>(q) / (1024 * LN10));
                    }
                auto by_total = [&](const Ranked& x, const Ranked& y) { return total.at(x.label) > total.at(y.label); };
                std::vector<Ranked> by_sentence = mine;
                std::stable_sort(by_sentence.begin(), by_sentence.end(), by_total);
                head.assign(by_sentence.begin(), by_sentence.begin() + std::min(ORIG_FIRST, by_sentence.size()));
                std::unordered_set<ustr> taken, pooled;
                for (auto& x : head) taken.insert(x.label);
                std::vector<Ranked> both;
                for (const auto* list : {&mine, &read})
                    for (auto& x : *list) {
                        pooled.insert(x.label);
                        if (!taken.count(x.label)) both.push_back(x);
                    }
                std::stable_sort(both.begin(), both.end(), by_total);
                std::vector<Ranked> left_block, left_rest;
                for (auto& x : block)
                    if (!pooled.count(x.label)) left_block.push_back(x);
                for (auto& x : rest)
                    if (!pooled.count(x.label)) left_rest.push_back(x);
                tail = both;
                auto more = merge_by_score(left_block, left_rest);
                tail.insert(tail.end(), more.begin(), more.end());
            } else {
                size_t first = std::min(ORIG_FIRST, rest.size());
                head.assign(rest.begin(), rest.begin() + first);
                tail = merge_by_score(block, std::vector<Ranked>(rest.begin() + first, rest.end()));
            }
            std::vector<ustr> new_labels(labels.begin(), labels.begin() + pos);
            std::vector<Action> new_actions(actions.begin(), actions.begin() + pos);
            for (auto& x : head) {
                new_labels.push_back(x.label);
                new_actions.push_back(x.act);
            }
            new_labels.insert(new_labels.end(), labels.begin() + pos, labels.begin() + lo);
            new_actions.insert(new_actions.end(), actions.begin() + pos, actions.begin() + lo);
            for (auto& x : tail) {
                new_labels.push_back(x.label);
                new_actions.push_back(x.act);
            }
            new_labels.insert(new_labels.end(), labels.begin() + hi, labels.end());
            new_actions.insert(new_actions.end(), actions.begin() + hi, actions.end());
            labels = std::move(new_labels);
            actions = std::move(new_actions);
        }
        if (tok && !tok->corrected.empty()) {
            // and last, the keys as typed (si3): picked, they stay so
            Action act;
            act.type = "raw";
            act.word = rstrip(tok->raw);
            act.start = tok->start;
            ustr text = as_typed(tok->start, act.word);
            if (seen.insert(text).second) {
                labels.push_back(text);
                actions.push_back(act);
            }
        }
    }
    if (bare && bare_first) {
        labels.insert(labels.begin(), bare->text);
        actions.insert(actions.begin(), *bare);
    } else if (bare) {
        labels.push_back(bare->text);
        actions.push_back(*bare);
    }
    if (typed) {
        ustr text = as_typed(last->start, last->raw);
        if (std::find(labels.begin(), labels.end(), text) == labels.end()) {
            labels.push_back(text);
            actions.push_back(*typed);
        }
    }
    // names whose first 2+ characters read as those from the caret to the end (艾連 -> 艾連·葉卡, 我愛 -> 我愛羅),
    // last, at most NAME_LIST_MAX: picked, written whole as Tab writes them (#14; the user's call 2026-11-13)
    if (c < n && run && run->second == n && !tokens.empty() && tokens.back().kind == Kind::Zh) {
        std::vector<ustr> rds(readings.begin() + t, readings.begin() + n);
        for (const NameStart& ns : lexicon_.name_prefixes(rds, NAME_LIST_MAX)) {
            if (std::find(labels.begin(), labels.end(), ns.written) != labels.end()) continue;
            Action act;
            act.type = "name";
            act.s = t;
            act.text = ns.written;
            act.units = ns.rest;
            act.l = static_cast<int>(ns.typed.size());
            labels.push_back(ns.written);
            actions.push_back(act);
        }
    }
    // 映射詞彙 with a Chinese shortcut (牛逼 -> nb): what it stands for comes first
    std::vector<ustr> mapped;
    std::vector<Action> mapped_actions;
    chinese_shortcuts(mapped, mapped_actions);
    for (size_t i = mapped.size(); i-- > 0;) {
        if (std::find(labels.begin(), labels.end(), mapped[i]) != labels.end()) continue;
        labels.insert(labels.begin(), mapped[i]);
        actions.insert(actions.begin(), mapped_actions[i]);
    }
    candidates = labels;
    cand_actions_ = actions;
    cand_index = 0;
    return !labels.empty();
}

void Composer::shortcut_candidates(std::vector<ustr>& labels, std::vector<Action>& actions) {
    // 快捷文字: the text typed at the end is a shortcut (or the start of one)
    if (caret_ || user.shortcuts.empty() || tokens.empty()) return;
    const Token& last = tokens.back();
    std::string tail = last.kind == Kind::En || last.kind == Kind::Partial ? raw.substr(last.start) : "";
    auto whole = [&](const std::string& keys) {
        // a word of its own, not Chinese typed before ↓ (cl3 in su3cl3 is 好)
        int start = static_cast<int>(raw.size()) - static_cast<int>(from_utf8(keys).size());
        if (start == 0) return true;
        bool boundary = false;
        for (auto& t : tokens)
            if (t.start == start) boundary = true;
        if (!boundary) return false;
        for (auto& t : tokens)
            if (t.start >= start && t.kind == Kind::Zh) return false;
        return true;
    };
    std::string lraw = lower(raw);
    std::vector<std::pair<std::string, ustr>> exact, prefix;
    for (auto& [keys, text] : user.shortcuts)
        if (ends_with(lraw, keys) && whole(keys)) exact.emplace_back(keys, text);
    std::string ltail = lower(tail);
    for (auto& [keys, text] : user.shortcuts)
        if (!tail.empty() && starts_with(keys, ltail) &&
            std::find(exact.begin(), exact.end(), std::make_pair(keys, text)) == exact.end())
            prefix.emplace_back(keys, text);
    for (auto* group : {&exact, &prefix}) {
        for (auto& [keys, text] : *group) {
            labels.push_back(text);
            Action a;
            a.type = "shortcut";
            int len = group == &exact ? static_cast<int>(from_utf8(keys).size()) : static_cast<int>(tail.size());
            a.start = static_cast<int>(raw.size()) - len;
            a.text = text;
            actions.push_back(a);
        }
    }
}

void Composer::chinese_shortcuts(std::vector<ustr>& labels, std::vector<Action>& actions) const {
    // 映射詞彙 with a Chinese side (KFC <-> 肯德基, 牛逼 -> nb): the characters shown at the end are
    // that side, typed as zhuyin and nothing else (see composer.py)
    if (caret_ || user.chinese_shortcuts.empty()) return;
    for (auto& [k, others] : user.chinese_shortcuts) {
        if (k.size() > composition.size() ||
            composition.compare(composition.size() - k.size(), k.size(), k) != 0)
            continue;
        int at = static_cast<int>(composition.size() - k.size());
        std::optional<int> start;
        for (auto& t : tokens)
            if (tok_offset(t.start) == at) {
                start = t.start;
                break;
            }
        if (!start) continue;
        bool all_zh = true;
        for (auto& t : tokens)
            if (t.start >= *start && t.kind != Kind::Zh) all_zh = false;
        if (!all_zh) continue;
        for (auto& text : others) {
            if (std::find(labels.begin(), labels.end(), text) != labels.end()) continue;
            labels.push_back(text);
            Action a;
            a.type = "shortcut";
            a.start = *start;
            a.text = text;
            actions.push_back(a);
        }
    }
}

void Composer::chinese_alternatives(std::vector<ustr>& labels, std::vector<Action>& actions) {
    // an English word or number whose keys are zhuyin too: its Chinese readings,
    // so a wrong guess can be undone. The one just before the caret at the end,
    // else the one right after the caret (see composer.py)
    const Token* tok = nullptr;
    std::set<int> unlit;  // numpad keys that become zhuyin keys if picked
    Token numpad;
    if (!caret_) {
        for (auto& t : tokens) {
            if (t.kind == Kind::En && t.start + t.raw.size() == raw.size()) {
                tok = &t;
                break;
            }
        }
        if (tok && contains(literal_, tok->start)) {
            // digits typed on the numpad (pime + 1 0 3): together they may read as zhuyin (版)
            int start = tok->start;
            while (contains(literal_, start - 1) && is_digit(raw[start - 1])) --start;
            if (all_digit(std::string_view(raw).substr(start))) {
                for (int k = start; k < static_cast<int>(raw.size()); ++k) unlit.insert(k);
                numpad = Token{Kind::En, raw.substr(start), U(raw.substr(start)), start};
                tok = &numpad;
            } else {
                tok = nullptr;
            }
        }
    } else {
        tok = caret_token();
        if (tok && tok->kind != Kind::En) tok = nullptr;
    }
    if (!tok) return;
    int end = tok->start + static_cast<int>(tok->raw.size());
    // picked as typed before (版 -> 103): that pick is undone if Chinese is picked now
    std::set<int> unforce, forced;
    for (int f : forced_) {
        if (tok->start <= f && f < end) unforce.insert(f);
        else forced.insert(f);
    }
    if (caret_ && *caret_ > tok->start) {
        // the caret inside it (1|03): what is before stays as typed, the rest Chinese (1俺)
        int cut = *caret_;
        auto found = reads_as_chinese(tok->start, cut, end, {}, unforce, true, {});
        std::set<int> unchinese;
        const Token* nxt = nullptr;
        for (auto& t : tokens)
            if (t.start == end && t.kind == Kind::Zh) {
                nxt = &t;
                break;
            }
        if (!found && nxt) {
            // with the character after it (the 1 of pime1俺 back into 版)
            int stop = end + static_cast<int>(nxt->raw.size());
            for (int c : chinese_)
                if (cut < c && c < stop) unchinese.insert(c);
            found = reads_as_chinese(tok->start, cut, stop, {}, unforce, true, unchinese);
        }
        if (!found) return;
        auto& [first, rds] = *found;
        auto cands = phrase_candidates(rds, lexicon_, &user);
        for (size_t k = 0; k < cands.size() && k < static_cast<size_t>(page_size() - 1); ++k) {
            labels.push_back(cands[k].first);  // (what comes after the caret; the keys before it stay)
            Action a;
            a.type = "chinese";
            a.start = cut;
            a.first = first;
            a.readings = rds;
            a.text = cands[k].first;
            a.whole = false;
            a.unforce = unforce;
            a.force = tok->start;
            a.unchinese = unchinese;
            actions.push_back(a);
        }
        if (!labels.empty()) {
            ustr text = as_typed(cut, rstrip(tok->raw.substr(cut - tok->start)));
            labels.insert(labels.begin() + 1, text);
            Action a;
            a.type = "keep";
            a.text = text;
            actions.insert(actions.begin() + 1, a);
        }
        return;
    }
    auto as_chinese = [&](int s) { return reads_as_chinese(tok->start, s, end, unlit, unforce, false, {}); };
    std::optional<std::pair<int, std::vector<ustr>>> found;
    std::string keys = strip(tok->raw, " ");
    if (all_alpha(keys) || all_digit(keys)) found = as_chinese(tok->start);
    int start = tok->start;
    if (!found) {
        // only the end of it is Chinese ("googlen. " is google搜): the longest such end
        for (int s = tok->start + 1; s < end - 1; ++s) {
            found = as_chinese(s);
            if (found) {
                start = s;
                break;
            }
        }
    }
    if (found) {
        auto& [first, rds] = *found;
        auto cands = phrase_candidates(rds, lexicon_, &user);
        for (size_t k = 0; k < cands.size() && k < static_cast<size_t>(page_size() - 1); ++k) {
            labels.push_back(cands[k].first);
            Action a;
            a.type = "chinese";
            a.start = start;
            a.first = first;
            a.readings = rds;
            a.text = cands[k].first;
            a.whole = start == tok->start;
            a.unlit = unlit;
            a.unforce = unforce;
            actions.push_back(a);
        }
    }
    // other places to cut it: the start as typed, the rest Chinese (103: 1俺)
    std::vector<ustr> split_labels;
    std::vector<Action> split_actions;
    splits(tok->start, end, unlit, unforce, found ? std::optional<int>(start) : std::nullopt, split_labels, split_actions);
    // a piece cut off before (1 of 1俺): back together with the syllable after it (版)
    const Token* nxt = nullptr;
    for (auto& t : tokens)
        if (t.start == end && t.kind == Kind::Zh) {
            nxt = &t;
            break;
        }
    if (nxt && contains(forced_, tok->start)) {
        int joined = nxt->start + static_cast<int>(nxt->raw.size());
        std::set<int> unchinese, unforce2 = unforce;
        for (int c : chinese_)
            if (tok->start < c && c < joined) unchinese.insert(c);
        unforce2.insert(tok->start);
        auto found2 = reads_as_chinese(tok->start, tok->start, joined, unlit, unforce2, false, unchinese);
        if (found2) {
            auto& [first2, rds2] = *found2;
            auto cands = phrase_candidates(rds2, lexicon_, &user);
            if (!cands.empty() && std::find(labels.begin(), labels.end(), cands[0].first) == labels.end()) {
                split_labels.push_back(cands[0].first);
                Action a;
                a.type = "chinese";
                a.start = tok->start;
                a.first = first2;
                a.readings = rds2;
                a.text = cands[0].first;
                a.whole = false;
                a.unlit = unlit;
                a.unforce = unforce2;
                a.unchinese = unchinese;
                split_actions.push_back(a);
            }
        }
    }
    if (!labels.empty() || !split_labels.empty()) {
        ustr text = as_typed(tok->start, rstrip(tok->raw));
        size_t at = std::min<size_t>(1, labels.size());
        labels.insert(labels.begin() + at, text);
        Action a;
        a.type = "keep";
        a.text = text;
        actions.insert(actions.begin() + at, a);
    }
    labels.insert(labels.end(), split_labels.begin(), split_labels.end());
    actions.insert(actions.end(), split_actions.begin(), split_actions.end());
}

std::optional<std::pair<int, std::vector<ustr>>> Composer::reads_as_chinese(int begin, int s, int end,
                                                                         const std::set<int>& unlit,
                                                                         const std::set<int>& unforce,
                                                                         bool force,
                                                                         const std::set<int>& unchinese,
                                                                         int unfix) const {
    // (index of the first syllable, readings) if raw[s:end] reads as zhuyin, with
    // raw[begin:s] (if any) one English word or number before it. force: raw[begin:s]
    // is to stay as typed (a syllable cut in two)
    std::set<int> forced, lit, ch;
    for (int c : chinese_)
        if (!unchinese.count(c)) ch.insert(c);
    for (int f : forced_)
        if (!unforce.count(f)) forced.insert(f);
    if (force) forced.insert(begin);
    for (int x : literal_)
        if (!unlit.count(x)) lit.insert(x);
    ch.insert(s);
    Fixed fixed;
    for (auto& [a, v] : fixed_)
        if (a != unfix) fixed[a] = v;
    auto trial =
        tokenize(raw, table_, &user, english_, forced, after_english_, digits_as_zhuyin_, lit, ch, &fixed, &lexicon_,
                 &breaks_, &exact_, &taken_, bigram_, lm(), sent_ptr(), context_len(), knows_english(), lit_keys(),
                 config.flag("completion"), nullptr, ja_);
    std::vector<const Token*> inside;
    for (auto& t : trial)
        if (s <= t.start && t.start < end) inside.push_back(&t);
    if (inside.empty() || inside[0]->start != s) return std::nullopt;
    for (auto* t : inside)
        if (t->kind != Kind::Zh) return std::nullopt;
    if (inside.back()->start + static_cast<int>(inside.back()->raw.size()) != end) return std::nullopt;
    if (s > begin) {
        bool word = false;
        for (auto& t : trial)
            // (the English piece ending at the cut may start earlier: pime + 1 is one piece, pime1)
            if (t.kind == Kind::En && t.start <= begin && t.start + static_cast<int>(t.raw.size()) == s) word = true;
        if (!word) return std::nullopt;
    }
    int first = 0;
    for (auto& t : trial)
        if (t.kind == Kind::Zh && t.start < s) ++first;
    std::vector<ustr> rds;
    for (auto* t : inside) rds.push_back(t->value);
    return std::make_pair(first, rds);
}

void Composer::splits(int begin, int end, const std::set<int>& unlit, const std::set<int>& unforce,
                      std::optional<int> skip, std::vector<ustr>& labels, std::vector<Action>& actions) const {
    // raw[begin:end] cut in two: the first part as typed, the rest Chinese (103 -> 1俺).
    // (marks from earlier picks inside it give way: a syllable picked there before, 滅,
    // can be cut again, au + 誒)
    std::set<int> inside;
    for (int c : chinese_)
        if (begin <= c && c < end) inside.insert(c);
    for (int s = begin + 1; s < end - 1; ++s) {
        if (skip && s == *skip) continue;
        auto found = reads_as_chinese(begin, s, end, unlit, unforce, true, inside);
        if (!found) continue;
        auto& [first, rds] = *found;
        if (phrase_candidates(rds, lexicon_, &user).empty()) continue;
        // (only where it is cut is kept: the rest is read again, 頁 + 面 can be 頁面)
        Action a;
        a.type = "syllable";
        a.start = s;
        a.end = end;
        a.force = begin;
        labels.push_back(as_typed(begin, raw.substr(begin, s - begin)) + preview(a, s, end));
        actions.push_back(a);
    }
}

std::optional<std::pair<std::string, int>> Composer::raw_alternative(int i) const {
    // the keys of syllable i, if they also make sense as typed: an English word
    // ("up " -> 因 or up) or a number (104 -> 半 or 104)
    std::vector<const Token*> zh;
    for (auto& t : tokens)
        if (t.kind == Kind::Zh) zh.push_back(&t);
    if (i < 0 || i >= static_cast<int>(zh.size())) return std::nullopt;
    const Token& tok = *zh[i];
    std::string text = to_utf8(as_typed(tok.start, rstrip(tok.raw)));
    if (all_digit(text) || (ends_with(tok.raw, std::string(" ")) && all_alpha(text)) || !tok.corrected.empty())
        return std::make_pair(text, tok.start);
    return std::nullopt;
}

void Composer::close_boxes() {
    // (not by keys: Esc in the spread-out grid only folds it back to the list now, and the replacement bar takes an
    // Enter as a pick - either way the Enter after it sent nothing and the sentence was dropped, #68; the symbol keyboard
    // too: its Enter typed a symbol into the text - switched from the taskbar, which closes nothing, /code-review)
    close_fill();
    if (symbol_page) {
        close_symbols();
        render();
    }
    if (repl_index >= 0) {
        repl_index = -1;
        leave_bar();
    }
    if (!candidates.empty()) close_candidates();
}

void Composer::close_candidates() {
    candidates.clear();
    cand_actions_.clear();
    cand_expanded = false;
    cand_first = 0;
    render();  // (the hint and the replacement bar come back)
}

// ---- the replacement bar -------------------------------------------------------------------

void Composer::replacement_bar(std::vector<ustr>& out_labels, std::vector<Action>& out_actions) {
    // other ways to read the keys from the caret, like the ASUS IME's bar. The caret is before
    // a key, and what is offered starts there whatever the text reads as now: each syllable
    // those keys make (the caret before the a of sugatau,4: 滅, across the 頁 after it), so
    // any split can be reached one syllable at a time. Before a character also: its bare
    // zhuyin, the first keys as typed with the rest a syllable, the keys with a tone mark,
    // and the keys as typed (cl3 shown as 好: ㄏㄠˇ, c襖, clˇ, cl3)
    const Token* tok = caret_token();
    if (!tok) return;
    std::vector<ustr> labels;
    std::vector<Action> actions;
    auto add = [&](const ustr& label, const Action& action) {
        if (!label.empty() && std::find(labels.begin(), labels.end(), label) == labels.end()) {
            labels.push_back(label);
            actions.push_back(action);
        }
    };
    auto add_all = [&](const std::vector<ustr>& ls, const std::vector<Action>& as) {
        for (size_t k = 0; k < ls.size(); ++k) add(ls[k], as[k]);
    };
    auto fix = [](int start, int end, const ustr& text) {
        Action a;
        a.type = "fix";
        a.start = start;
        a.end = end;
        a.text = text;
        return a;
    };
    int start = tok->start;
    int end = start + static_cast<int>(tok->raw.size());
    int from = tok_offset(start), to = tok_offset(end);
    ustr shown = composition.substr(from, to - from);
    if (tok->kind == Kind::Fix) {
        // (the · of a character's name (#14), a symbol joined to the text (#52): its key is none the user typed)
        if (tok->raw == std::string(1, NAME_MARK_KEY)) return;
        // back to the character the keys read as (ㄧㄝˋ -> 頁: the ASUS IME offers only
        // that), else to the keys as typed
        auto found = reads_as_chinese(start, start, end, {}, {}, false, {}, start);
        if (found && !phrase_candidates(found->second, lexicon_, &user).empty()) {
            Action back;
            back.type = "unfix";
            back.start = start;
            back.whole = false;
            add(preview(back, start, end), back);
        } else {
            Action typed;
            typed.type = "unfix";
            typed.start = start;
            typed.whole = true;
            add(as_typed(start, rstrip(tok->raw)), typed);
        }
        out_labels = labels;
        out_actions = actions;
        return;
    }
    std::vector<ustr> more_labels;
    std::vector<Action> more_actions;
    syllables_from(*caret_, *tok, more_labels, more_actions);
    if (tok->kind == Kind::Zh) {
        const std::string keys = tok->raw;
        add(tok->value, fix(start, end, tok->value));  // ㄏㄠˇ
        add_all(more_labels, more_actions);            // other lengths
        std::vector<ustr> split_labels;
        std::vector<Action> split_actions;
        splits(start, end, {}, {}, std::nullopt, split_labels, split_actions);  // c襖
        add_all(split_labels, split_actions);
        if (keys.back() != ' ' && table_.is_tone_key(keys.back())) {  // clˇ (not sue read as 你)
            ustr mark = as_typed(start, keys.substr(0, keys.size() - 1)) + table_.tone_mark(keys.back());
            add(mark, fix(start, end, mark));
        }
        Action r;  // cl3
        r.type = "raw";
        r.word = rstrip(keys);
        r.start = start;
        add(as_typed(start, rstrip(keys)), r);
    } else {
        int stop = start + static_cast<int>(rstrip(tok->raw).size());
        // a whole word whose keys are an unfinished syllable: its bare zhuyin first (a: ㄇ,
        // read as the word a after English), like the ASUS IME; a short one that spells no
        // syllable at all, its 注音文 (1j8: ㄅㄨㄚ, cc: ㄏㄏ)
        if (*caret_ == start) {
            std::string_view keys = std::string_view(raw).substr(start, stop - start);
            ustr sym;
            if (auto parsed = table_.parse_partial(keys)) sym = parsed->first;
            else if (may_be_zhuyin_text(start, keys)) sym = table_.bare(keys);
            if (!sym.empty()) {
                // (one key with a space typed after it: the space its first tone, gone with it - see engine/composer.py)
                int upto = stop;
                if (!key_sym(std::string(keys)).empty()) {
                    if (tok->raw == std::string(keys) + " ") upto = stop + 1;
                    for (auto& t : tokens)
                        if (t.start == stop && t.kind == Kind::Lit && t.raw == " ") upto = stop + 1;
                }
                add(sym, fix(start, upto, sym));
            }
            bool punct = keys.size() == 1 && zhuyin_punct(table_).count(keys[0]) &&
                         chinese_before(static_cast<size_t>(tok - tokens.data()));
            if (tok->kind == Kind::Partial && config.text("preview") == "zhuyin" && !punct) {
                // shown as zhuyin (su: ㄋㄧ): the keys as typed, or there is no way back to them
                // (not a punctuation key after Chinese, as in ↓: sent, it is the punctuation)
                Action r;
                r.type = "typed";
                r.word = std::string(keys);
                r.start = start;
                add(as_typed(start, r.word), r);
            }
        }
        add_all(more_labels, more_actions);  // 滅, 版, 搜
        // a tone key ending a word as its tone mark (the 3 of 103: ˇ, the 4 of dog4: ˋ), where
        // nothing else is offered: like the ASUS IME (not ㄔㄇ in sugata, nor ㄍ for an e)
        std::string keys = raw.substr(*caret_, std::max(0, stop - *caret_));
        ustr mark = keys.size() == 1 ? table_.tone_mark(keys[0]) : ustr();
        if (!mark.empty() && labels.empty()) add(mark, fix(*caret_, stop, mark));
    }
    for (size_t k = 0; k < labels.size(); ++k)
        if (labels[k] != shown) {
            out_labels.push_back(labels[k]);
            out_actions.push_back(actions[k]);
        }
}

void Composer::syllables_from(int c, const Token& tok, std::vector<ustr>& labels, std::vector<Action>& actions) const {
    // each syllable the keys from raw offset c make, whatever they read as now (they may
    // run on into the next character's keys); the label is its most common character.
    // Inside an English word or number, what is before the caret stays as typed.
    int keep = tok.kind != Kind::Zh && tok.start < c ? tok.start : -1;
    const int n = static_cast<int>(raw.size());
    for (int j = c + 2; j <= std::min(c + MAX_SYL_KEYS, n); ++j) {
        if (tok.kind == Kind::Zh && tok.start == c && j == tok.start + static_cast<int>(tok.raw.size()))
            continue;  // (the character there now)
        auto parsed = table_.parse_syllable(std::string_view(raw).substr(c, j - c));
        if (!parsed || !parsed->second) continue;
        if (phrase_candidates({parsed->first}, lexicon_, &user).empty()) continue;
        Action a;
        a.type = "syllable";
        a.start = c;
        a.end = j;
        a.force = keep;
        labels.push_back(preview(a, c, j));
        actions.push_back(a);
    }
}

ustr Composer::preview(const Action& action, int start, int end) const {
    // what raw[start:end] shows once the bar's action is picked: the character it becomes
    // with the rest read again (ㄧㄝˋ back is 頁 before 面, not 業), as the ASUS IME labels
    // it. Tried out on a copy.
    Composer sim(*this);
    sim.simulating_ = true;
    if (action.type == "syllable") {
        sim.pick_syllable(action);
    } else if (action.type == "plain") {  // (代碼記憶 left out there: what it read as before)
        sim.exact_.insert(action.start);
        sim.refresh();
    } else {  // unfix
        sim.fixed_.erase(action.start);
        if (auto_zhuyin_.count(action.start))  // (#104: as the pick marks it - findings #328)
            (action.whole ? sim.forced_ : sim.chinese_).insert(action.start);
        sim.refresh();
    }
    int from = sim.tok_offset(start), to = sim.tok_offset(end);
    return sim.composition.substr(from, to - from);
}

void Composer::forget_english_at(int c) {
    // a word read as English, picked as something else from its start (a syllable, its zhuyin): stop
    // guessing English there, as a pick from the list does ("chinese", whole). gj put back as typed once
    // (an English word from then on), 輸 picked from the bar again and again, and 輸入 came out gj 入 for
    // good. Not in a copy trying the pick out for the bar's label: it shares the user model
    if (simulating_) return;
    for (auto& t : tokens) {
        if (t.start != c) continue;
        if (t.kind == Kind::En) forget_english_word(t);
        break;
    }
}

void Composer::forget_english_word(const Token& tok) {
    // the English word of this token, as typed and as shown, is no English word of the user's. The token's
    // own keys, not the keys up to the next space: gjbj4 (gj入) and gj, have the word gj
    std::string word = rstrip(tok.raw);
    user.learn_english(word, false);
    user.learn_english(to_utf8(as_typed(tok.start, word)), false);
    user.save();
}

void Composer::pick_syllable(const Action& action) {
    // keys c..j are one syllable, read with the rest again (頁 + 面 can still be 頁面), its character as the bar
    // showed it kept from then on, unless what is typed after it makes a word with it (keep_picked_syllable); what is
    // before stays as typed if the caret was inside a word
    int c = action.start, j = action.end;
    if (action.force < 0) forget_english_at(c);
    keep_before_bar(action.force >= 0 ? action.force : c);
    int before = 0;
    for (auto& t : tokens)
        if (t.kind == Kind::Zh && t.start < c) ++before;
    Overrides kept;
    for (auto& [sp, v] : overrides_)
        if (sp.first + sp.second <= before) kept[sp] = v;
    overrides_ = std::move(kept);
    for (auto it = term_picks_.begin(); it != term_picks_.end();)  // (#32)
        it = it->first.first + it->first.second <= before ? std::next(it) : term_picks_.erase(it);
    forget_replaced(before);
    for (int x = c; x < j; ++x) {
        forced_.erase(x);
        literal_.erase(x);
    }
    for (int x = c + 1; x < j; ++x) {
        chinese_.erase(x);
        breaks_.erase(x);
    }
    chinese_.insert(c);
    if (j < static_cast<int>(raw.size())) breaks_.insert(j);
    if (action.force >= 0) {
        // (what is before stays as typed: marks from earlier picks there give way)
        for (int x = action.force; x < c; ++x) chinese_.erase(x);
        for (int x = action.force + 1; x <= c; ++x) breaks_.erase(x);
        forced_.insert(action.force);
        note_code_part(action.force, c);
        note_split(action.force, c, j);
    }
    Fixed fixed;
    for (auto& [a, v] : fixed_)
        if (v.first <= c || a >= j) fixed[a] = v;
    fixed_ = std::move(fixed);
    Fixed taken;
    for (auto& [a, v] : taken_)
        if (v.first <= c || a >= j) taken[a] = v;
    taken_ = std::move(taken);
    refresh();
    keep_picked_syllable(c);
    caret_past(j);
}

void Composer::keep_picked_syllable(int c) {
    // the character shown for the syllable picked from the bar at raw offset c stays (又gpt4, 赤 picked, then 我 made
    // 又gp斥我): kept as the bar keeps what is before it, not learned; but as SOFT: a word the syllables typed after it
    // make with it comes (又gp業 + 面 is 又gp頁面; overrides_shown)
    int k = 0;
    bool found = false;
    for (auto& t : tokens) {
        if (t.kind != Kind::Zh) continue;
        if (t.start == c) {
            found = true;
            break;
        }
        ++k;
    }
    if (!found) return;
    const std::vector<Segment> shown = segments_;
    for (auto& seg : shown)
        if (static_cast<int>(seg.phrase.size()) == seg.length && seg.start <= k && k < seg.start + seg.length)
            keep_as_shown(seg.start, seg.phrase, {k}, SOFT);
}

void Composer::pick_replacement(int i) {
    const Action action = repl_actions_[i];
    repl_index = -1;
    if (action.type == "fix") {
        forget_english_at(action.start);
        keep_before_bar(action.start);
        learn_zhuyin_text(action.text);
        int start = action.start, end = action.end;
        note_as_typed(start, end);
        {
            Fixed taken;
            for (auto& [a, v] : taken_)
                if (v.first <= start || a >= end) taken[a] = v;
            taken_ = std::move(taken);
        }
        int before = 0;
        for (auto& t : tokens)
            if (t.kind == Kind::Zh && t.start < start) ++before;
        Overrides kept;
        for (auto& [sp, v] : overrides_)
            if (sp.first + sp.second <= before) kept[sp] = v;
        overrides_ = std::move(kept);
        for (auto it = term_picks_.begin(); it != term_picks_.end();)  // (#32)
            it = it->first.first + it->first.second <= before ? std::next(it) : term_picks_.erase(it);
        forget_replaced(before);
        for (auto* marks : {&forced_, &chinese_, &literal_})
            for (int x = start; x < end; ++x) marks->erase(x);
        Fixed fixed;
        for (auto& [a, v] : fixed_)
            if (v.first <= start || a >= end) fixed[a] = v;
        fixed[start] = {end, action.text};
        fixed_ = std::move(fixed);
        refresh();
        caret_past(end);
        return;
    }
    if (action.type == "syllable") {
        pick_syllable(action);
        return;
    }
    if (action.type == "unfix") {
        keep_before_bar(action.start);
        int end = action.start;
        bool automatic = auto_zhuyin_.count(action.start) > 0;
        if (automatic) {  // (#104: marked as the keys or their character, forgotten when sent; the caret after them, #322)
            for (auto& t : tokens)
                if (t.start == action.start) end = action.start + static_cast<int>(t.raw.size());
        }
        if (auto it = fixed_.find(action.start); it != fixed_.end()) end = it->second.first;
        fixed_.erase(action.start);
        if (action.whole) {
            forced_.insert(action.start);
        } else if (automatic) {
            chinese_.insert(action.start);
        }
        refresh();
        caret_past(end);
        return;
    }
    // raw (the keys as typed): the same as from the candidate list
    cand_actions_ = {action};
    pick(0, true);
    if (action.type == "raw" || action.type == "typed")
        caret_past(action.start + static_cast<int>(action.word.size()));
}

void Composer::caret_past(int end) {
    // after a pick from the bar: on to the character after what was picked, like the
    // ASUS IME (its bar comes up there)
    caret_.reset();
    for (int p : stops())
        if (p >= end) {
            caret_ = p;
            break;
        }
    render();
}

bool Composer::key_bar(std::optional<char32_t> ch, const std::string& special) {
    // keys while in the replacement bar (after ↑): ← → choose, Enter takes it
    if (special == "LEFT") {
        repl_index = std::max(repl_index - 1, 0);
    } else if (special == "RIGHT") {
        repl_index = std::min(repl_index + 1, static_cast<int>(replacements.size()) - 1);
    } else if (special == "ENTER") {
        pick_replacement(repl_index);
        leave_bar();
    } else if (ch && *ch == ' ') {
        // (#68: Space picks nothing, the user 2026-11-24)
    } else {
        repl_index = -1;  // anything else leaves the bar
        leave_bar();
        if (special != "ESC" && special != "UP" && special != "DOWN") return key(ch, special);
    }
    return true;
}

bool Composer::bar_at_last() {
    // at the end, ↑ is the bar for the last character (吧 -> 187), if it has one
    if (tokens.empty() || (tokens.back().kind != Kind::Zh && tokens.back().kind != Kind::Fix)) return false;
    const Token* last = &tokens.back();
    auto hidden = [&](const Token& t) { return term_hidden_.count(t.start) > 0; };
    if (last->kind == Kind::Zh && hidden(*last))  // (inside a shorter Mainland word: its first, #32)
        for (auto it = tokens.rbegin(); it != tokens.rend(); ++it)
            if (it->kind == Kind::Zh && !hidden(*it)) {
                last = &*it;
                break;
            }
    caret_ = last->start;
    render();
    if (!replacements.empty()) return true;
    caret_.reset();
    render();
    return false;
}

void Composer::leave_bar() {
    if (bar_from_end_) {
        bar_from_end_ = false;
        caret_.reset();
        render();
    }
}

// ---- symbol keyboard -------------------------------------------------------------------

void Composer::open_symbols() {
    user.reload_symbols();  // (符號鍵盤自訂, #69: the settings may have saved a new table)
    symbol_page = 0;
    symbol_fresh_ = true;
    symbol_cursor = static_cast<int>(symbols::KEYS.find('1'));
    suggestions.clear();
    sugg_actions_.clear();
}

void Composer::close_symbols() {
    symbol_page.reset();
    suggest();
}

void Composer::type_symbol(const ustr& sym, bool stay, bool join, bool hold) {
    // the text typed so far goes out first, then the symbol (快速填入 closes too); the symbol keyboard closes unless stay
    // (符號鍵盤選完不關, #49); join (Ctrl + a mark, the symbol keyboard: #52): with text being typed it joins it instead
    fill_.reset();
    bool japanese = join && japanese_side();
    ustr shown = join && !japanese ? remembered(sym) : sym;  // (標點記憶, #83: the symbol keyboard's marks and Ctrl + a mark)
    if (!stay) close_symbols();
    else symbol_fresh_ = false;  // (something went out: no longer new, Space is a space - not 快速填入)
    if (join && (!raw.empty() || hold)) {  // (hold: a symbol picked from the keyboard, #82 / Issue #11: kept with nothing typed too)
        // (#97, the user 2026-11-29: the closing mark right after its opening bracket goes in as Tab's, the caret between)
        if (!raw.empty())
            if (auto cb = closing_bracket(); cb && (*cb == shown || *cb == sym)) {  // (findings #338)
                close_between(*cb);
                return;
            }
        join_symbol(shown, sym, japanese);
        return;
    }
    ustr before;
    if (!raw.empty()) {
        auto keep = std::make_pair(symbol_page, symbol_cursor);
        do_commit();
        before = commit;
        if (stay) std::tie(symbol_page, symbol_cursor) = keep;  // (sending clears the input, the keyboard with it)
    }
    context_word_.reset();
    ja_context_ = -1;
    ja_lm_context_.clear();
    ja_sent_ = japanese;  // (a Japanese-side mark: what follows is still that side, findings #189)
    if (auto side = text_side(shown, japanese); !side.empty()) sent_side_ = side;  // (#112)
    sent_open_ = still_open(sent_open_, shown);  // (#112, findings #394)
    sent_tail_ = !shown.empty() && is_han(shown.back()) ? shown.back() : 0;  // (#98)
    after_english_ = false;
    sent({shown});  // (its Chinese, if any, is what is right before the caret now: #37)
    commit = before + shown;
    touch_mark(sym, shown);  // (sent as remembered: used, #78)
}

void Composer::join_symbol(const ustr& sym, const std::optional<ustr>& def, bool japanese) {
    // a symbol into the text being typed, at the caret, as a mark typed there (#52): a NAME_MARK_KEY shown as it - no
    // syllable, so the picks stay; what is before it can still be picked, Enter sends all (engine/composer.py)
    commit.clear();
    last_commit_.reset();
    ready_for_key(true);  // (the list open in the middle: at the end, not before the character being picked)
    int at = caret_ ? *caret_ : static_cast<int>(raw.size());
    keep_picks_around(at, [&] {
        insert_key(std::string(1, NAME_MARK_KEY));
        fixed_[at] = {at + 1, sym};
        if (japanese) mark_from_[at] = {at + 1, sym, sym, "ja"};  // (the Japanese side: neither holds nor learns, #186)
        else if (def && *def != sym) mark_from_[at] = {at + 1, *def, sym, "mem"};  // (標點記憶, #83: typed as remembered)
    });
    auto_commit();
}

void Composer::keep_picks_around(int at, const std::function<void()>& edit) {
    // edit() puts a mark in at raw offset at (a NAME_MARK_KEY shown as a symbol, #52) or takes the one there out: no
    // syllable, so the picks stay, following their keys - not one reaching across it; 簡體輸出's picks too; what Tab
    // replaced before it can still come back while what is before it reads as it did (engine/composer.py)
    auto [starts, overrides] = picks_by_key();
    auto across = [&](const std::pair<int, int>& sp) {
        return sp.first + sp.second <= static_cast<int>(starts.size()) && starts[sp.first] < at &&
               at <= starts[sp.first + sp.second - 1];
    };
    for (auto it = overrides.begin(); it != overrides.end();)
        it = across(it->first) || (it->second.kept && !by_bar(it->second.by) && across(it->second.by))
                 ? overrides.erase(it)
                 : std::next(it);
    TermPicks terms;
    for (auto& [sp, v] : term_picks_)
        if (!across(sp)) terms[sp] = v;
    const int size = static_cast<int>(raw.size());
    edit();
    std::vector<int> head;  // (the syllables before the mark)
    for (int s : starts)
        if (s < at) head.push_back(s);
    const int before = static_cast<int>(head.size());
    auto replaced = replaced_;  // (splice cut them at it)
    for (auto it = replaced.begin(); it != replaced.end();)
        it = it->first.first + it->first.second <= before ? std::next(it) : replaced.erase(it);
    refresh();
    std::vector<int> moved = starts;
    for (int& s : moved)
        if (s >= at) s += static_cast<int>(raw.size()) - size;
    term_picks_ = renumber(moved, {}, &terms).second;
    picks_back({moved, overrides});  // (read again with them all)
    std::vector<int> now_head;
    for (auto& t : tokens)
        if (t.kind == Kind::Zh && t.start < at) now_head.push_back(t.start);
    if (now_head == head) replaced_ = std::move(replaced);
}

void Composer::ready_for_key(bool to_end) {
    // before a key goes into the text being typed: the list closes (to_end: the key goes at the end, not before the
    // character being picked) and the replacement bar is left (from the end: back there)
    if (!candidates.empty()) {
        close_candidates();
        if (to_end) caret_.reset();
    }
    if (repl_index >= 0) {
        repl_index = -1;
        leave_bar();
    }
}

int Composer::insert_key(const std::string& key) {
    // key into the text being typed at the caret (or the end), like a key typed there (splice: the picks after it
    // go): where it went; the caret goes on after it
    int at = caret_ ? *caret_ : static_cast<int>(raw.size());
    splice(at, at, key);
    int after = at + static_cast<int>(key.size());
    if (caret_) {
        if (after < static_cast<int>(raw.size())) caret_ = after;
        else caret_.reset();
    }
    return at;
}

bool Composer::key_symbols(std::optional<char32_t> ch, const std::string& special) {
    bool fresh = symbol_fresh_;
    symbol_fresh_ = false;
    if (fresh && ch && *ch == U' ') {  // Space first: 快速填入 (#21)
        close_symbols();
        open_fill();
        return true;
    }
    // Enter types the symbol at the arrows' cursor, Space a space (the user 2026-11-17); with 符號鍵盤選完不關 (#49) it
    // stays open, Esc (or ×) closes it and Backspace is the app's (the text being typed first) - engine/composer.py
    bool stay = config.flag("symbols_stay_open");
    // (符號鍵盤自訂, #69: the table saved while the keyboard is up is read at the next key, the page kept in range - at
    // every key: the engine process serves every program with a composer each over one UserModel, and another one may
    // have read the new table first, findings #125)
    user.reload_symbols();
    symbol_page = std::min(*symbol_page, user.symbols.count() - 1);
    const symbols::SymbolTable& table = user.symbols;
    int pages = table.count();
    if (ch && *ch == ' ') {
        type_symbol(config.text("space") == "full" || config.flag("full_width") ? FULL_SPACE : U" ", stay, true);
    } else if (ch) {
        auto i = symbols::key_index(*ch);
        ustr sym = i ? table.symbol(*symbol_page, *i) : ustr();
        if (!sym.empty()) type_symbol(sym, stay, true, true);  // (an empty key types nothing: keyboard and text stay)
    } else if (special == "BACK" && stay) {
        return key_special("BACK");  // (false with nothing typed: the app deletes a character)
    } else if (special == "ESC" || special == "BACK") {
        close_symbols();
    } else if (special == "ENTER") {
        ustr sym = table.symbol(*symbol_page, symbol_cursor);
        if (!sym.empty()) type_symbol(sym, stay, true, true);
    } else if (special == "TAB" || special == "PGDN") {
        symbol_page = (*symbol_page + 1) % pages;
    } else if (special == "STAB" || special == "PGUP") {
        symbol_page = (*symbol_page - 1 + pages) % pages;
    } else if (special == "LEFT" || special == "RIGHT" || special == "UP" || special == "DOWN") {
        symbol_cursor = symbols::neighbour(symbol_cursor, special);
    }
    return true;
}

void Composer::open_fill() {
    user.reload_quick_fill();
    fill_ = Fill{user.quick_fill, "", 0};
    suggestions.clear();
    sugg_actions_.clear();
}

void Composer::close_fill() {
    // (nothing when it is not open; else drawn again, the replacement bar too: see engine/composer.py close_fill)
    if (!fill_) return;
    fill_.reset();
    render();
}

std::vector<std::pair<ustr, ustr>> Composer::fill_matches() const {
    std::vector<std::pair<ustr, ustr>> out;
    if (!fill_) return out;
    std::string typed = lower(fill_->typed);
    for (auto& item : fill_->items)
        if (starts_with(lower(to_utf8(item.second)), typed)) out.push_back(item);
    return out;
}

std::optional<Composer::FillShown> Composer::fill_shown() const {
    if (!fill_) return std::nullopt;
    return FillShown{fill_->typed, fill_matches(), fill_->index};
}

void Composer::pick_fill(int i) {
    LmAction action(lm_action_depth_);
    auto matches = fill_matches();
    if (i < 0 || i >= static_cast<int>(matches.size())) return;
    fill_.reset();
    type_symbol(matches[i].first);
}

bool Composer::key_fill(std::optional<char32_t> ch, const std::string& special) {
    // letters and digits narrow it, Backspace takes one back (nothing typed: closes it), up and down move,
    // Enter sends, Esc goes back to the symbol keyboard it was opened from (#68; see engine/composer.py _key_fill)
    Fill& f = *fill_;
    if (ch && *ch < 0x80 && (is_alpha(static_cast<char>(*ch)) || is_digit(static_cast<char>(*ch)))) {
        f.typed.push_back(static_cast<char>(*ch));
        f.index = 0;
    } else if (special == "BACK") {
        if (!f.typed.empty()) {
            f.typed.pop_back();
            f.index = 0;
        } else {
            close_fill();
        }
    } else if (special == "UP" || special == "DOWN") {
        int n = static_cast<int>(fill_matches().size());
        f.index = std::max(0, std::min(n - 1, f.index + (special == "DOWN" ? 1 : -1)));
    } else if (special == "ENTER") {
        pick_fill(f.index);
    } else if (special == "ESC") {
        // (#68: back to the box it was opened from - the symbol keyboard, just opened: Space as its first key)
        close_fill();
        open_symbols();
    }
    return true;
}

void Composer::pick(int i, bool from_bar) {
    if (cand_actions_[i].type == "punct") {  // (#53: a mark from its row - nothing else to do, nothing learned)
        swap_punct(cand_actions_[i]);
        return;
    }
    if (cand_actions_[i].type == "ja") {  // (中日混打, #36: a Japanese 文節 picked - nothing learned in this plan)
        pick_ja(cand_actions_[i]);
        return;
    }
    settle_soft();
    Action action = cand_actions_[i];
    std::optional<ustr> term;  // 簡體輸出 (#32): what is shown for the phrase picked
    if (action.type == "term") {
        term = action.term;
        action.type = "phrase";
    } else if (action.type == "phrase" && user.simplified) {
        term = action.text;  // (the Taiwan phrase itself: shown so, its Mainland word forgotten once sent)
    }
    std::optional<std::pair<int, int>> picked;  // (first syllable, count) of a phrase picked from the list
    const std::vector<Segment> shown_then = segments_;  // when the user picked: what comes before stays (keep_before)
    const FragmentsBefore before_fragments = fragments_before();  // (#80 改了就忘)
    const auto before_contexts = context_pins_by_key();  // (#98: a spelling shown between its neighbours, picked away)
    loose_words_.clear();  // (#60: what this pick's keeping frees, from the first keeping to the one after the refresh)
    if (action.type == "phrase") {
        int s = action.s, l = action.l;
        std::map<int, char32_t> shown;
        for (auto& seg : segments_)
            if (static_cast<int>(seg.phrase.size()) == seg.length)
                for (int k = 0; k < seg.length; ++k) shown[seg.start + k] = seg.phrase[k];
        ustr there;
        for (int k = s; k < s + l; ++k)
            if (auto it = shown.find(k); it != shown.end()) there += it->second;
        const ustr* written = lexicon_.name_written(action.text);
        // (what is there already: nothing to do - but a character's name shown without its ·, #14; a Mainland
        // word picked: the phrase made one piece, whatever is there, so the word has a place, #32)
        bool piece = false;
        for (auto& seg : segments_)
            if (seg.start == s && seg.length == l && seg.phrase == action.text) piece = true;
        // (and what 注音自動校正 read otherwise than typed: the guess picked is kept as picked, #61 -
        // engine/composer.py _guessed)
        bool guessed = false;
        if (table_.autocorrect) {
            int k = 0;
            for (auto& t : tokens)
                if (t.kind == Kind::Zh) {
                    if (k >= s && k < s + l && !t.corrected.empty()) guessed = true;
                    ++k;
                }
        }
        if (there != action.text || written || (term && *term != action.text && !piece) || guessed) {
            Overrides kept;  // drop overrides overlapped by the new pick, and what an earlier pick there kept
            for (auto& [sp, v] : overrides_)
                if ((sp.first + sp.second <= s || sp.first >= s + l) &&
                    (!v.kept || v.by.first + v.by.second <= s || v.by.first >= s + l))
                    kept[sp] = v;
            kept[{s, l}] = {std::vector<ustr>(readings.begin() + s, readings.begin() + s + l), action.text};
            overrides_ = std::move(kept);
            put_back();  // (before the pick keeps what is around it: a pick again, not kept)
            drop_orphans();
            keep_rest(s, l);
            keep_before(s, l, shown_then, false);
            if (written && overrides_.count({s, l})) dot_name(s, l, *written);
        }
        picked = {s, l};
        if (term) {
            term_picks_[{s, l}] = {action.text, *term};
            render();
        }
    } else if (action.type == "chinese") {
        chinese_.insert(action.start);
        for (int x : action.unchinese) chinese_.erase(x);
        chinese_.insert(action.start);
        for (int x : action.unlit) literal_.erase(x);
        for (int x : action.unforce) forced_.erase(x);
        if (action.force >= 0) {  // cut in two: the first part stays as typed
            forced_.insert(action.force);
            note_code_part(action.force, action.start);
        }
        if (action.whole) {  // stop guessing English here
            for (auto& t : tokens)
                if (t.start == action.start) {
                    forget_english_word(t);
                    break;
                }
        }
        refresh();
        // (numbered by the tokens now: the model may split English before it otherwise than tokenize, #55)
        int first = action.first;
        int n = 0;
        for (auto& t : tokens)
            if (t.kind == Kind::Zh) {
                if (t.start == action.start) {
                    first = n;
                    break;
                }
                ++n;
            }
        overrides_[{first, static_cast<int>(action.readings.size())}] = {action.readings, action.text};
        picked = {first, static_cast<int>(action.readings.size())};
        keep_before(picked->first, picked->second, shown_then, false);
    } else if (action.type == "tone") {
        // another tone of a syllable 注音自動校正 put a tone in: the pick, on that reading
        int s = action.s;
        Overrides kept;
        for (auto& [sp, v] : overrides_)
            if ((sp.first + sp.second <= s || sp.first >= s + 1) &&
                (!v.kept || v.by.first + v.by.second <= s || v.by.first >= s + 1))
                kept[sp] = v;
        kept[{s, 1}] = {std::vector<ustr>{action.reading}, action.text};
        overrides_ = std::move(kept);
        readings[s] = action.reading;  // (what the rest makes a word with: 有形, not 有行; refresh keeps it)
        put_back();
        drop_orphans();
        keep_rest(s, 1);
        keep_before(s, 1, shown_then, false);
        picked = {s, 1};
    } else if (action.type == "exact") {
        note_as_typed(action.start);
        taken_.erase(action.start);
        exact_.insert(action.start);
        refresh();
        overrides_[{action.s, 1}] = {std::vector<ustr>{readings[action.s]}, action.text};
        picked = {action.s, 1};
        keep_before(action.s, 1, shown_then, false);
    } else if (action.type == "plain") {
        // 代碼記憶 left out for these keys: read as before it learned them (mp3: 允), then this character
        auto before = picks_by_key();
        exact_.insert(action.start);
        pending_[action.start] = {action.word, U""};
        refresh();
        picks_back(before);
        if (!action.text.empty()) {
            int s = 0;
            for (auto& t : tokens)
                if (t.kind == Kind::Zh && t.start < action.start) ++s;
            if (s < static_cast<int>(readings.size())) {
                overrides_[{s, 1}] = {std::vector<ustr>{readings[s]}, action.text};
                picked = {s, 1};
                keep_before(s, 1, shown_then, false);
            }
        }
    } else if (action.type == "taken") {
        // 注音自動校正 the user asked for: these keys are this syllable (si3: ㄋㄧˇ), then this character
        int start = action.start, end = action.end;
        for (int x = start; x < end; ++x) forced_.erase(x);
        Fixed taken;
        for (auto& [a, v] : taken_)
            if (v.first <= start || a >= end) taken[a] = v;
        taken[start] = {end, action.reading};
        taken_ = std::move(taken);
        pending_[start] = {raw.substr(start, end - start), action.reading};
        auto before = picks_by_key();
        refresh();
        picks_back(before);
        int s = 0;
        for (auto& t : tokens)
            if (t.kind == Kind::Zh && t.start < start) ++s;
        overrides_[{s, 1}] = {std::vector<ustr>{action.reading}, action.text};
        picked = {s, 1};
        keep_before(s, 1, shown_then, false);
    } else if (action.type == "syllable") {
        candidates.clear();
        cand_actions_.clear();
        pick_syllable(action);
        return;
    } else if (action.type == "name") {  // (a character's name from the list: as Tab writes it)
        candidates.clear();
        cand_actions_.clear();
        take_name(action);
        caret_.reset();
    } else if (action.type == "zhuyin_back") {  // (#104: 好ㄉ back to 好2 - forgotten when sent, as from the bar)
        candidates.clear();
        cand_actions_.clear();
        int upto = 0;
        for (auto& t : tokens)
            if (t.kind == Kind::Zh && t.start < action.start) ++upto;
        settle_custom(upto);  // (findings #340 #347)
        auto it = auto_zhuyin_.find(action.start);
        bool typed = it == auto_zhuyin_.end() || !std::get<2>(it->second).empty();
        (typed ? forced_ : chinese_).insert(action.start);
        if (it != auto_zhuyin_.end() && !std::get<3>(it->second).empty()) {
            // (a mark goes back as it was shown, the label - 好， 好、 - not as the key typed: findings #428; to 標點記憶
            // the mark typed there, its default and side kept - findings #429)
            const ustr& back = std::get<2>(it->second);
            fixed_[action.start] = {action.start + 1, back};
            mark_from_[action.start] = {action.start + 1, std::get<4>(it->second), back, std::get<3>(it->second)};
        }
        refresh();
    } else if (action.type == "bare" || action.type == "shortcut") {
        ustr word_key, word;  // (#104: learned once the text before it went out as it was shown - findings #327)
        if (action.type == "bare") {
            learn_zhuyin_text(action.text);
            if (!zhuyin_word_to_learn(action.start, action.text, word_key, word)) word_key.clear();
        }
        int start = action.start;
        raw = raw.substr(0, start);
        for (auto* set : {&forced_, &chinese_, &breaks_, &exact_, &literal_, &caps_}) {
            std::set<int> kept;
            for (int x : *set)
                if (x < start) kept.insert(x);
            *set = kept;
        }
        candidates.clear();
        cand_actions_.clear();
        refresh();
        ustr before;
        if (!raw.empty()) {
            do_commit();
            before = commit;
        }
        if (!word_key.empty()) {
            user.learn_phrase(word_key, word);
            user.save();
        }
        last_commit_.reset();
        this->sent({action.text});  // (sent right before the caret: 接續前文選字 reads it, in Traditional, #37)
        if (auto side = text_side(action.text, false); !side.empty()) sent_side_ = side;  // (#112, findings #390)
        sent_open_ = still_open(sent_open_, action.text);  // (#112, findings #394)
        sent_tail_ = !action.text.empty() && is_han(action.text.back()) ? action.text.back() : 0;  // (#98)
        ustr sent = action.text;
        if (action.type == "shortcut" && user.simplified) sent = lexicon_.script().to_simplified(sent);  // (#32)
        commit = before + sent;
        return;
    } else if (action.type == "raw" || action.type == "typed") {
        // (typed: an unfinished syllable shown as zhuyin put back as its keys, this once - su learned
        // as an English word, 1j as a code of 代碼記憶, would show as the keys from then on, before
        // the tone is typed)
        keep_before_bar(action.start);
        if (action.type == "raw") note_split_back(action.start);
        // (#115 findings #438: a key pressed with a syllable's put back - a片 of aqu04 read 面 - is as typed, the letter and
        // the syllable after it, no code like mp3: noted so, learned twice it stays, as e; of e;e; - engine/composer.py)
        bool stray = false;
        for (auto& t : tokens)
            if (t.start == action.start && t.kind == Kind::Zh && t.corrected == "stray") stray = true;
        if (action.type == "raw" && (stray || !note_code(action.start))) note_as_typed(action.start);
        taken_.erase(action.start);
        forced_.insert(action.start);
        if (action.type == "raw" && all_alpha(action.word)) {
            user.learn_english(action.word, true);
            user.save();
        }
    }
    candidates.clear();
    cand_actions_.clear();
    refresh();
    if (picked) {
        auto it = overrides_.find(*picked);
        if (it != overrides_.end() && !it->second.kept) keep_before(picked->first, picked->second, segments_, true);
    }
    if (picked) forget_fragments(*picked, before_fragments);  // (#80 改了就忘)
    if (picked && !before_contexts.empty()) forget_contexts(before_contexts, *picked);  // (#98)
    if (picked && caret_ && !from_bar) {
        // the caret goes on past the word just changed (實作|頁面), like the ASUS IME
        std::vector<const Token*> zh;
        for (auto& t : tokens)
            if (t.kind == Kind::Zh) zh.push_back(&t);
        int k = picked->first + picked->second - 1;
        if (k < static_cast<int>(zh.size())) {
            int end = zh[k]->start + static_cast<int>(zh[k]->raw.size());
            if (end < static_cast<int>(raw.size())) caret_ = end;
            else caret_.reset();
            render();
        }
    }
    auto_commit();
}

// ---- commit ----------------------------------------------------------------------------

void Composer::learn_overrides() {
    // remember each pick; picks side by side (華 + 碩) also as one new phrase
    std::vector<std::tuple<int, std::vector<ustr>, ustr>> group;
    for (auto& [span, v] : overrides_) {
        if (v.kept) continue;
        user.learn_phrase(join(v.first, U'-'), v.second);
        if (!group.empty() && std::get<0>(group.back()) + static_cast<int>(std::get<1>(group.back()).size()) != span.first) {
            learn_group(group);
            group.clear();
        }
        group.emplace_back(span.first, v.first, v.second);
    }
    learn_group(group);
}

void Composer::drop_context_neighbours() {
    // findings #423: a neighbour pinned beside a context.json spelling (#419) is no spelling of its own: before a pick
    // keeps what was shown it goes, and the pick keeps it as any character shown, checked there (keep_rest, keep_before) -
    // turned into the pick's keeping with the spelling, it skipped those checks (engine/composer.py)
    for (auto it = overrides_.begin(); it != overrides_.end();) {
        bool spelling = false;
        for (auto& [span, kx] : context_keys_)
            if (span.first <= it->first.first && it->first.first + it->first.second <= span.first + span.second)
                spelling = true;
        if (it->second.kept && it->second.by == CONTEXT && !spelling)
            it = overrides_.erase(it);
        else
            ++it;
    }
}

void Composer::keep_rest(int s, int l) {
    // a pick that broke a word (麽 for the 麼 of 什麼) leaves the rest of it as it was (什), not
    // guessed again on its own (神): kept, like a pick, but nothing the user taught, and only as long
    // as that pick is there. Where the rest makes a word with the pick in it, that word comes (時 in
    // 事實: 適時; 紀 in 記錄: 紀錄); not one without it (玟 in 原住民: 原住玟, not 原著玟).
    drop_context_neighbours();
    std::set<int> in_word;
    for (auto& seg : convert_all())
        if (seg.length > 1 && seg.start < s + l && s < seg.start + seg.length)
            for (int k = seg.start; k < seg.start + seg.length; ++k) in_word.insert(k);
    for (auto& seg : segments_) {
        int a = seg.start, b = seg.length;
        if (static_cast<int>(seg.phrase.size()) != b || !(a < s + l && s < a + b) || (s <= a && a + b <= s + l))
            continue;
        for (int k = a; k < a + b; ++k) {
            if ((s <= k && k < s + l) || in_word.count(k)) continue;
            bool covered = false;
            for (auto& [span, _] : overrides_)
                if (span.first <= k && k < span.first + span.second) covered = true;
            if (covered) continue;
            ustr ch(1, seg.phrase[k - a]);
            bool single = false;
            for (auto& [w, _] : lexicon_.lookup({readings[k]}))
                if (w == ch) single = true;
            if (single) overrides_[{k, 1}] = Pin{{readings[k]}, ch, true, {s, l}};
        }
    }
}

namespace {
// what a record holds from syllable `before` on is forgotten: those places move
Replaced cut_record(const Replaced& record, int before) {
    Replaced out;
    std::set<std::pair<int, int>> gone;
    for (auto& [sp, v] : record.was) {
        if (sp.first + sp.second <= before) out.was[sp] = v;
        else gone.insert(sp);
    }
    for (auto& [sp, r] : record.earlier)
        if (out.was.count(sp)) out.earlier[sp] = cut_record(r, before);
    for (auto& sp : gone) {  // (in the order of their places)
        auto it = record.earlier.find(sp);
        if (it == record.earlier.end()) continue;
        // an earlier Tab's word is cut: what it had replaced in turn takes its place here, and what
        // it kept goes (私鑰匙圈, 匙 deleted: 私鑰 was two records down)
        Replaced lower = cut_record(it->second, before);
        Overrides left;
        for (auto& [k, v] : out.was)
            if (!v.kept || v.by != sp) left[k] = v;
        out.was = std::move(left);
        for (auto& [k, v] : lower.was) out.was[k] = v;
        for (auto& [k, r] : lower.earlier) out.earlier[k] = r;
    }
    std::map<std::pair<int, int>, Replaced> held;
    for (auto& [sp, r] : out.earlier)
        if (out.was.count(sp)) held[sp] = r;
    out.earlier = std::move(held);
    return out;
}
}  // namespace

void Composer::forget_replaced(int before) {
    // an edit from syllable `before` on: what stands before it can still come back (私鑰匙, Delete
    // before 匙: 私鑰, as Backspace after it). See engine/composer.py.
    std::map<std::pair<int, int>, Replaced> left;
    for (auto& [span, record] : replaced_) {
        Replaced r = cut_record(record, before);
        if (!r.was.empty()) left[span] = std::move(r);
    }
    replaced_ = std::move(left);
}

void Composer::put_back() {
    // a word Tab fixed over a pick (私鑰 picked, Tab: 鑰匙) is gone - its character deleted, or picked
    // over: the pick is back as it was (it was guessed again: 斯要). What that word kept goes with it;
    // what it took the place of comes back where the syllables are still those and nothing else holds
    // them, the words of earlier Tabs with what they replaced in turn. See engine/composer.py.
    std::vector<std::pair<int, int>> spans;
    for (auto& [span, _] : replaced_) {
        auto it = overrides_.find(span);
        if (it == overrides_.end() || it->second.kept) spans.push_back(span);
    }
    for (auto& span : spans) {
        Replaced rec = std::move(replaced_[span]);
        replaced_.erase(span);
        Overrides kept;
        for (auto& [sp, v] : overrides_)
            if (!v.kept || v.by != span) kept[sp] = v;
        overrides_ = std::move(kept);
        for (auto& [sp, v] : rec.was) {
            int a = sp.first, b = sp.second;
            if (a + b > static_cast<int>(readings.size())) continue;
            if (std::vector<ustr>(readings.begin() + a, readings.begin() + a + b) != v.first) continue;
            bool held = false;
            for (auto& [x, _] : overrides_)
                if (x.first < a + b && a < x.first + x.second) held = true;
            if (held) continue;
            overrides_[sp] = v;
            if (auto it = rec.earlier.find(sp); it != rec.earlier.end()) replaced_[sp] = std::move(it->second);
        }
    }
}

void Composer::keep_before(int s, int l, const std::vector<Segment>& shown, bool own) {
    // a pick fixes what was shown before it as well (shown: the segments then): the user chose it
    // looking at them, and converting again around the pick changed them (已經選好的自, 字 picked:
    // 以精選好的字). Kept like the rest of a word a pick broke (keep_rest). What makes a word with
    // the pick comes as that word (夏在, 載 picked: 下載) and is kept once that is settled (own).
    // See engine/composer.py.
    if (!own) drop_context_neighbours();  // (findings #423)
    settle_custom(s);  // (findings #340 #347)
    // (#60: nor a word with a syllable 注音自動校正 swapped within SWAP_WINDOW before the pick, or one a pick undid:
    // judged again with the pick, the whole word is written again - 台北市信義區, 趨 picked: 現役 if 信 goes back,
    // never 現義; an undone one kept never came back: 正在下載並, 仔 then 載 picked, stayed 鎮)
    // After the refresh (own), only what a pick undid stays loose, with the word it made at the pick (light, 例如英雄連,
    // 聯 picked: 因 熊); a swap that stood keeps its word as shown at the pick (耀 picked: 應該). A pick's earlier keeping,
    // or keep_rest's, holds a loose syllable no more (應該向事件, 果 then 項 picked). engine/composer.py
    std::set<int> loose;
    std::vector<Segment> stood;
    {
        std::set<int> base;
        int z = 0;
        for (auto& t : tokens) {
            if (t.kind != Kind::Zh) continue;
            if (z >= std::max(0, s - SWAP_WINDOW) && z < s && (own ? t.undone : (t.corrected == "valid" || t.undone)))
                base.insert(z);
            ++z;
        }
        auto overlaps = [](const Segment& seg, const std::set<int>& at) {
            for (int x : at)
                if (seg.start <= x && x < seg.start + seg.length) return true;
            return false;
        };
        loose = base;
        if (!own) {
            loose_words_.clear();
            for (auto& seg : shown)
                if (static_cast<int>(seg.phrase.size()) == seg.length && overlaps(seg, base)) loose_words_.push_back(seg);
        }
        for (auto& seg : shown)
            if (overlaps(seg, base))
                for (int k = seg.start; k < seg.start + seg.length; ++k) loose.insert(k);
        if (own) {
            for (auto& seg : loose_words_)
                if (overlaps(seg, base))
                    for (int k = seg.start; k < seg.start + seg.length; ++k) loose.insert(k);
            for (auto& seg : loose_words_)
                if (!overlaps(seg, loose)) stood.push_back(seg);
            loose_words_.clear();
        } else {
            for (auto it = overrides_.begin(); it != overrides_.end();) {
                bool hit = false;
                for (int k = it->first.first; k < it->first.first + it->first.second; ++k)
                    if (loose.count(k)) hit = true;
                if (it->second.kept && hit)
                    it = overrides_.erase(it);
                else
                    ++it;
            }
            // (#98, findings #398: a spelling shown between its neighbours before the pick stays as shown, kept by it)
            hold_contexts(s);
            for (auto& [sp, v] : overrides_)
                if (v.kept && v.by == CONTEXT && sp.first + sp.second <= s) v.by = {s, l};
        }
    }
    for (auto& seg : stood) {
        std::vector<int> where;
        for (int k = seg.start; k < std::min(seg.start + seg.length, s); ++k) where.push_back(k);
        keep_as_shown(seg.start, seg.phrase, where, {s, l});
    }
    std::set<int> in_word;
    if (!own) {
        auto now = convert_all();
        std::map<int, char32_t> chars;
        for (auto& seg : now) {
            if (seg.length > 1 && seg.start < s + l && s < seg.start + seg.length)
                for (int k = seg.start; k < seg.start + seg.length; ++k) in_word.insert(k);
            if (static_cast<int>(seg.phrase.size()) == seg.length)
                for (int k = 0; k < seg.length; ++k) chars[seg.start + k] = seg.phrase[k];
        }
        // (and a word the dictionary reads with another tone: ㄒㄧㄚˋ ㄗㄞˋ, 載 picked, is 下載. Kept as
        // that word here: 鐸之, 汁 picked, is 多汁, not 奪汁 guessed again)
        // (#106: the other-tone words are looked for in what is guessed without the reading share, as before it - 多 typed
        // ㄉㄨㄛˊ is a rare reading the share keeps out of the pair, and 鐸之, 汁 picked, is 多汁 as in 3.3.1; anything else
        // as in 3.3.1 too: 人士, 事 picked, stays 人事, findings #367. Guessed again only where such a word has a reading
        // the share takes, so picks stay as quick - engine/composer.py)
        bool plain = false;
        for (auto [a, b] : runs_)
            for (int x = a; x < std::min(s, b) && !plain; ++x)
                for (int e = std::max(x + 2, s + l); e <= std::min(b, x + MAX_PHRASE_LEN) && !plain; ++e)
                    plain = lexicon_.other_tone_shares(std::vector<ustr>(readings.begin() + x, readings.begin() + e));
        if (plain) {
            struct ShareOff {  // (back on however convert_all leaves)
                const Lexicon& lex;
                explicit ShareOff(const Lexicon& l) : lex(l) { lex.share_off(true); }
                ~ShareOff() { lex.share_off(false); }
            } off(lexicon_);
            chars.clear();
            for (auto& seg : convert_all())
                if (static_cast<int>(seg.phrase.size()) == seg.length)
                    for (int k = 0; k < seg.length; ++k) chars[seg.start + k] = seg.phrase[k];
        }
        for (auto [a, b] : runs_)
            for (int x = a; x < std::min(s, b); ++x)
                for (int e = std::max(x + 2, s + l); e <= std::min(b, x + MAX_PHRASE_LEN); ++e) {
                    ustr text;
                    for (int k = x; k < e; ++k)
                        if (auto it = chars.find(k); it != chars.end()) text += it->second;
                    if (static_cast<int>(text.size()) != e - x) continue;
                    if (!lexicon_.reads_with_other_tones(
                            std::vector<ustr>(readings.begin() + x, readings.begin() + e), text))
                        continue;
                    for (int k = x; k < s; ++k) {
                        bool covered = false;
                        for (auto& [span, _] : overrides_)
                            if (span.first <= k && k < span.first + span.second) covered = true;
                        ustr ch(1, chars[k]);
                        if (!covered && !loose.count(k) && lexicon_.has({readings[k]}, ch))
                            overrides_[{k, 1}] = Pin{{readings[k]}, ch, true, {s, l}};
                    }
                }
    }
    for (auto& seg : shown) {
        int a = seg.start, b = seg.length;
        if (static_cast<int>(seg.phrase.size()) != b || a >= s || (a + b > s && !own)) continue;
        bool swapped_in = false;
        for (int k : loose)
            if (a <= k && k < a + b) swapped_in = true;
        if (swapped_in) continue;
        std::vector<int> where;
        for (int k = a; k < std::min(a + b, s); ++k)
            if (!in_word.count(k)) where.push_back(k);
        keep_as_shown(a, seg.phrase, where, {s, l});
    }
}

void Composer::keep_as_shown(int a, const ustr& q, const std::vector<int>& where, std::pair<int, int> by) {
    // each character alone where the dictionary has them all so; else the whole word, if the search
    // can write it there (a candidate of its syllables: not 會勘 with 勘 of the personal dictionary
    // put in by repick - the keys came out as zhuyin); else the characters that can be kept alone
    int b = static_cast<int>(q.size());
    std::vector<int> free, alone;
    for (int k : where) {
        bool covered = false;
        for (auto& [span, _] : overrides_)
            if (span.first <= k && k < span.first + span.second) covered = true;
        if (!covered) free.push_back(k);
    }
    if (free.empty()) return;
    for (int k : free)
        if (lexicon_.has({readings[k]}, ustr(1, q[k - a]))) alone.push_back(k);
    if (alone.size() < free.size() && static_cast<int>(free.size()) == b && b > 1) {
        std::vector<ustr> rds(readings.begin() + a, readings.begin() + a + b);
        for (auto& [p, _] : phrase_candidates(rds, lexicon_, &user, true))
            if (p == q) {
                overrides_[{a, b}] = Pin{rds, q, true, by};
                return;
            }
    }
    for (int k : alone) overrides_[{k, 1}] = Pin{{readings[k]}, ustr(1, q[k - a]), true, by};
}

void Composer::keep_before_bar(int start) {
    // a pick from the bar above the text (how the keys from `start` are read): what is shown before
    // them stays, as before a pick from the candidates. Called before the keys are read again.
    drop_context_neighbours();  // (findings #423)
    settle_soft();
    int before = 0;
    for (auto& t : tokens)
        if (t.kind == Kind::Zh && t.start < start) ++before;
    settle_custom(before);  // (findings #340 #347)
    {  // (a pick or a word of Tab's on those keys goes with them: what it kept before them is the
       // bar's now, and so is its own part before them - 逐字編及, the bar on 及: 逐字邊)
        Overrides kept;
        for (auto& [sp, v] : overrides_)
            if (!(sp.first < before && before < sp.first + sp.second)) kept[sp] = v;
        overrides_ = std::move(kept);
        // (a word of Tab's among them: the pick it had replaced is back first, a pick again)
        forget_replaced(before);
        put_back();
        std::set<std::pair<int, int>> going;
        for (auto& [sp, _] : overrides_)
            if (sp.first + sp.second > before) going.insert(sp);
        for (auto& [sp, v] : overrides_)
            if (v.kept && going.count(v.by)) v.by = BAR;
        // (#98, findings #398: a spelling shown between its neighbours before those keys stays, kept by the bar)
        hold_contexts(before);
        for (auto& [sp, v] : overrides_)
            if (v.kept && v.by == CONTEXT && sp.first + sp.second <= before) v.by = BAR;
    }
    const std::vector<Segment> shown = segments_;
    for (auto& seg : shown) {
        int a = seg.start, b = seg.length;
        if (static_cast<int>(seg.phrase.size()) != b || a >= before) continue;
        std::vector<int> where;  // (of the word those keys are in, the part before them)
        for (int k = a; k < std::min(a + b, before); ++k) where.push_back(k);
        keep_as_shown(a, seg.phrase, where, BAR);
    }
}

void Composer::drop_orphans() {
    // kept characters go with the pick that kept them - unless another pick stands after them
    // still: they go on with the nearest (see engine/composer.py)
    Overrides kept;
    for (auto& [span, v] : overrides_) {
        auto by = overrides_.find(v.by);
        if (!v.kept || by_bar(v.by) || (by != overrides_.end() && !by->second.kept)) {
            kept[span] = v;
            continue;
        }
        for (auto& [sp, w] : overrides_)  // (in order of their places: the first is the nearest)
            if (!w.kept && sp.first >= span.first + span.second) {
                Pin pin = v;
                pin.by = sp;
                kept[span] = pin;
                break;
            }
    }
    overrides_ = std::move(kept);
}

// syllable index -> the character there, for the pieces written out
static std::map<int, char32_t> chars_of(const std::vector<Segment>& segments) {
    std::map<int, char32_t> out;
    for (auto& seg : segments)
        if (static_cast<int>(seg.phrase.size()) == seg.length)
            for (int k = 0; k < seg.length; ++k) out[seg.start + k] = seg.phrase[k];
    return out;
}

std::string Composer::context_around(int s, int e, const std::map<int, char32_t>& chars) const {
    // #98: the neighbours of syllables s..e-1 for context.json - the character before (at the buffer's start the last
    // one sent) and after, each a Chinese character of the same run; ^ / $ otherwise (engine/composer.py _context_around)
    const std::pair<int, int>* run = nullptr;
    for (auto& r : runs_)
        if (r.first <= s && s < r.second) {
            run = &r;
            break;
        }
    if (!run) return "^$";
    char32_t left = 0, right = 0;
    if (s > run->first) {
        if (auto it = chars.find(s - 1); it != chars.end()) left = it->second;
    } else if (run->first == 0 && !tokens.empty() && tokens.front().kind == Kind::Zh) {
        left = sent_tail_;
    }
    if (e < run->second)
        if (auto it = chars.find(e); it != chars.end()) right = it->second;
    std::string out = left && is_han(left) ? to_utf8(ustr(1, left)) : std::string("^");
    out += right && is_han(right) ? to_utf8(ustr(1, right)) : std::string("$");
    return out;
}

bool Composer::pin_contexts() {
    // #98 (the user 2026-11-30: E3): a spelling learned across words shown where the dictionary's word reads with the
    // neighbours it was learned with, no model asked; pinned as pin_kept pins (KEPT, CONTEXT), not a pick
    // (engine/composer.py _pin_contexts)
    context_keys_.clear();
    auto& memory = user.contexts;
    if (memory.size() == 0) return false;
    auto chars = chars_of(segments_);
    std::set<int> taken;
    for (auto& [span, v] : overrides_)
        for (int k = span.first; k < span.first + span.second; ++k) taken.insert(k);
    bool pinned = false;
    const std::vector<Segment> segs = segments_;
    for (auto& seg : segs) {
        int s = seg.start, l = seg.length;
        if (l < 2 || static_cast<int>(seg.phrase.size()) != l) continue;
        bool busy = false;
        for (int k = s; k < s + l; ++k)
            if (taken.count(k)) busy = true;
        if (busy) continue;
        std::vector<ustr> rd(readings.begin() + s, readings.begin() + s + l);
        std::string key = to_utf8(join(rd, U'-')) + "|" + context_around(s, s + l, chars);
        auto x = memory.choice(key);
        if (!x || *x == seg.phrase || static_cast<int>(x->size()) != l) continue;
        std::vector<ustr> cs;
        for (char32_t ch : *x) cs.push_back(ustr(1, ch));
        PinWay way = pin_way(rd, cs);
        if (way == PinWay::Chars) {
            for (int k = 0; k < l; ++k)
                overrides_[{s + k, 1}] = Pin{{rd[static_cast<size_t>(k)]}, ustr(1, (*x)[static_cast<size_t>(k)]), true, CONTEXT};
        } else if (way == PinWay::Phrase) {
            overrides_[{s, l}] = Pin{rd, *x, true, CONTEXT};
        } else {
            continue;
        }
        context_keys_[{s, l}] = {key, *x};
        pinned = true;
    }
    // (findings #419: the neighbours it was learned with stay as shown - read again with it, 蔣 of 蔣冠霆 turned 獎 and the
    // place no longer read 蔣＿＿; a Chinese character of the same run where nothing else is pinned - engine/composer.py)
    std::set<int> covered;
    for (auto& [span, v] : overrides_)
        for (int k = span.first; k < span.first + span.second; ++k) covered.insert(k);
    for (auto& [span, kx] : context_keys_) {
        int s = span.first, l = span.second;
        const std::pair<int, int>* run = nullptr;
        for (auto& r : runs_)
            if (r.first <= s && s < r.second) {
                run = &r;
                break;
            }
        for (int k : {s - 1, s + l}) {
            auto it = chars.find(k);
            if (run && run->first <= k && k < run->second && !covered.count(k) && it != chars.end() &&
                is_han(it->second)) {
                overrides_[{k, 1}] = Pin{{readings[static_cast<size_t>(k)]}, ustr(1, it->second), true, CONTEXT};
                covered.insert(k);
            }
        }
    }
    return pinned;
}

std::vector<std::tuple<int, int, std::string, ustr>> Composer::context_pins_by_key() const {
    // #98: the places noted, by the raw offset of their first syllable (a pick may number them otherwise); then those held
    // while a pick or the bar beside them keeps them as shown, still showing the spelling (findings #404)
    std::vector<int> starts;
    for (auto& t : tokens)
        if (t.kind == Kind::Zh) starts.push_back(t.start);
    std::vector<std::tuple<int, int, std::string, ustr>> out;
    std::set<std::tuple<int, int, std::string>> have;
    for (auto& [span, kx] : context_keys_)
        if (span.first < static_cast<int>(starts.size())) {
            int a = starts[static_cast<size_t>(span.first)];
            out.emplace_back(a, span.second, kx.first, kx.second);
            have.insert({a, span.second, kx.first});
        }
    if (context_held_.empty()) return out;
    auto chars = chars_of(segments_);
    std::set<int> kept;  // (each syllable of a held place kept by a pick or the bar - findings #406, #408)
    for (auto& [sp, v] : overrides_)
        if (v.kept && (v.by == BAR || !by_bar(v.by)))
            for (int k = sp.first; k < sp.first + sp.second; ++k) kept.insert(k);
    for (auto& [at, kx] : context_held_) {
        auto [a, l] = at;
        if (have.count({a, l, kx.first})) continue;
        auto it = std::find(starts.begin(), starts.end(), a);
        if (it == starts.end()) continue;
        int s = static_cast<int>(it - starts.begin());
        bool all_kept = true;
        for (int k = s; k < s + l; ++k)
            if (!kept.count(k)) all_kept = false;
        if (!all_kept) continue;
        ustr cur;
        for (int k = s; k < s + l; ++k)
            if (auto c = chars.find(k); c != chars.end()) cur += c->second;
        if (cur == kx.second) out.emplace_back(a, l, kx.first, kx.second);
    }
    return out;
}

void Composer::hold_contexts(int end) {
    // #98 (findings #404): the places noted before syllable end, held by raw offset as a pick or the bar after them keeps
    // them as shown (engine/composer.py _hold_contexts)
    std::vector<int> starts;
    for (auto& t : tokens)
        if (t.kind == Kind::Zh) starts.push_back(t.start);
    for (auto& [span, kx] : context_keys_)
        if (span.first + span.second <= end && span.first < static_cast<int>(starts.size()))
            context_held_[{starts[static_cast<size_t>(span.first)], span.second}] = kx;
}

void Composer::note_contexts() {
    // #98 (findings #399): every stretch shown as a spelling context.json remembers with its neighbours there, counting at
    // all (a word everywhere by E3 was picked once in each of its places), noted with its key, so a pick on it forgets it
    // there; the pinned ones are noted already (engine/composer.py _note_contexts)
    auto& memory = user.contexts;
    if (memory.size() == 0) return;
    auto chars = chars_of(segments_);
    for (auto [a, b] : runs_)
        for (int s = a; s < b; ++s)
            for (int e = s + 2; e <= std::min(b, s + MAX_PHRASE_LEN); ++e) {
                bool shown = true;
                for (int k = s; k < e; ++k)
                    if (!chars.count(k)) shown = false;
                if (!shown) break;
                if (context_keys_.count({s, e - s})) continue;
                std::string head = to_utf8(join(std::vector<ustr>(readings.begin() + s, readings.begin() + e), U'-'));
                if (!memory.has_prefix(head + "|")) continue;
                ustr text;
                for (int k = s; k < e; ++k) text += chars[k];
                std::string key = head + "|" + context_around(s, e, chars);
                if (memory.count(key, text) > 0) context_keys_[{s, e - s}] = {key, text};
            }
}

std::vector<CorrectionMemory::Change> Composer::touch_contexts(int end) {
    // #98 (findings #400, #403, #78): a spelling the memory shows between its neighbours (its choice there: a CONTEXT pin,
    // or one a pick or the bar after it keeps as shown) sent as shown is used - its day today; end: the syllables sent;
    // what it changed, for undo (engine/composer.py _touch_contexts)
    std::map<int, int> index;
    int n = 0;
    for (auto& t : tokens)
        if (t.kind == Kind::Zh) index[t.start] = n++;
    std::vector<CorrectionMemory::Change> out;
    for (auto& [a, l, key, x] : context_pins_by_key()) {  // (held ones too - findings #404)
        auto it = index.find(a);
        if (it == index.end() || it->second + l > end) continue;
        auto choice = user.contexts.choice(key);
        if (!choice || *choice != x) continue;
        auto changes = user.contexts.touch(key, x);
        out.insert(out.end(), changes.begin(), changes.end());
    }
    return out;
}

void Composer::forget_contexts(const std::vector<std::tuple<int, int, std::string, ustr>>& before,
                               std::pair<int, int> picked) {
    // #98: a spelling shown between its neighbours that a pick on it changed is forgotten there; a pick beside it leaves
    // it (findings #398) (engine/composer.py _forget_contexts)
    std::map<int, int> starts;
    int n = 0;
    for (auto& t : tokens)
        if (t.kind == Kind::Zh) starts[t.start] = n++;
    auto now = chars_of(segments_);
    bool gone = false;
    auto [ps, pl] = picked;
    for (auto& [start, l, key, x] : before) {
        auto it = starts.find(start);
        if (it == starts.end()) continue;
        int s = it->second;
        if (!(s < ps + pl && ps < s + l)) continue;
        ustr cur;
        for (int k = s; k < s + l; ++k)
            if (auto c = now.find(k); c != now.end()) cur += c->second;
        if (cur != x) gone = user.contexts.forget_choice(key, x) || gone;
    }
    if (gone) user.contexts.save();
}

void Composer::learn_broken_words(const std::vector<Segment>& before) {
    // a pick inside a word (不 in 部隊, 覺 in 發掘): the word as it now reads is learned too, or next
    // time the dictionary's wins again (picking 不 or 覺, each the usual character of its syllable,
    // teaches nothing else) - if it is a word the dictionary has (發覺, 不行; also with other tones:
    // 下載 is ㄗㄞˇ there, typed ㄗㄞˋ it reads 下在), or the rest of it
    // followed the pick by itself (隊 became 對: 不對). What is no word of the dictionary (你郝 for
    // 郝 picked in 你好, a name; 去試 for 試 picked in 去世一下) is half learned: a word the second
    // time it is sent so, forgotten when the old character is picked back. Nothing for a pick
    // reaching out of the word (天天 in 今天天氣). If the user had picked the old word before
    // (部隊), that no longer counts: the latest correction wins; a word only the user taught (巴西
    // for ㄅㄚ ㄒㄧ˙) is forgotten. before: what it would be without the picks.
    auto now = chars_of(segments_);
    std::set<std::pair<ustr, ustr>> halved;  // (once a sentence: a word the second time it is sent so)
    std::set<std::pair<std::string, ustr>> halved_here;  // (#98: once a sentence in each place)
    contexts_learned_.clear();
    for (auto& seg : before) {
        int s = seg.start, l = seg.length;
        if (l < 2 || static_cast<int>(seg.phrase.size()) != l) continue;
        std::set<int> picked;
        bool out = false;
        int spans = 0;
        for (auto& [span, v] : overrides_) {
            int a = span.first, b = span.second;
            if (v.kept || !(a < s + l && s < a + b)) continue;
            ++spans;
            if (a < s || a + b > s + l) out = true;  // a pick reaching out of it
            for (int k = a; k < a + b; ++k) picked.insert(k);
        }
        if (!spans || out) continue;  // no pick in it, or one reaching out of it
        ustr text;
        for (int k = s; k < s + l; ++k)
            if (auto it = now.find(k); it != now.end()) text += it->second;
        if (static_cast<int>(text.size()) != l || text == seg.phrase) continue;
        std::vector<ustr> rd(readings.begin() + s, readings.begin() + s + l);
        ustr key = join(rd, U'-');
        if (static_cast<int>(picked.size()) == l) {
            // all of it picked: learn_overrides has it; picked a character at a time (不 + 對),
            // it is a correction of the word too
            if (spans > 1) user.forget_phrase(key, seg.phrase);
            continue;
        }
        bool followed = false;
        for (int k = s; k < s + l; ++k)
            if (!picked.count(k) && text[k - s] != seg.phrase[k - s]) followed = true;
        if (!followed && !lexicon_.has(rd, text) && !lexicon_.reads_with_other_tones(rd, text)) {
            // (what it now reads is half learned, a word the second time - as a pair, learn_pairs -
            // whether the old word was the user's or the dictionary's: 試 picked in 去世一下 taught
            // only the character, and 去世 came again however often)
            // (#98, the user 2026-11-28: with the characters around it, shown only between them again - not into
            // user.json, where 測是 of 當時測｜是可以 came everywhere: beta測是幾個版本)
            if (user.phrase_count(key, text) < 1) {
                std::string ctx_key = to_utf8(key) + "|" + context_around(s, s + l, now);
                if (halved_here.insert({ctx_key, text}).second) {
                    auto changes = user.contexts.record(ctx_key, text);
                    contexts_learned_.insert(contexts_learned_.end(), changes.begin(), changes.end());
                    // (E3, the user 2026-11-30: picked in CONTEXT_SPREAD different neighbours - a word everywhere, as
                    // 3.3.1 learned it)
                    if (user.contexts.places(to_utf8(key) + "|", text) >= static_cast<size_t>(CONTEXT_SPREAD))
                        user.learn_phrase(key, text);
                }
            }
            // the old word as the user taught it no longer counts: one only the user taught at once,
            // one of the dictionary when the new one is a word (去世 picked back once kept its bonus,
            // and 去試 never came again however often 試 was picked) - not for a pick made once (霧 in
            // 事物, picked whole before: 事物 stays, not 事務 again) - or when what it now reads is what
            // is written there without it (#105: 選字 learned from 字 picked in 選｜自, 自 picked back
            // once: 選自 again, as it was learned with one pick)
            if (!lexicon_.has(rd, seg.phrase) || user.phrase_count(key, text) >= 1 ||
                written_without(rd, key, seg.phrase, text))
                user.forget_phrase(key, seg.phrase);
            continue;
        }
        user.learn_phrase(key, text);
        user.forget_phrase(key, seg.phrase);
    }
}

bool Composer::written_without(const std::vector<ustr>& rd, const ustr& key, const ustr& phrase, const ustr& text) {
    // these syllables, alone, are written text when the user had not taught phrase (learn_broken_words, #105: 選字
    // taught, 選自 without it - not 事霧 for 事物 taught: 事務 without it). Its count set to nothing for the while (not
    // forget_phrase: Simplified mode's memory stays as it is), put back after.
    if (!user.learned(key, phrase)) return false;
    auto* bucket = user.phrases.find(key);
    const double* stored = bucket ? bucket->find(phrase) : nullptr;
    if (!stored) return false;
    double saved = *stored;
    bucket->set(phrase, 0);
    ustr written;
    for (auto& seg : convert(rd, lexicon_, &user, {}, bigram_, std::nullopt)) written += seg.phrase;
    user.phrases[key].set(phrase, saved);
    return written == text;
}

void Composer::learn_tone_variant_words(const std::vector<Segment>& before) {
    // a pick that makes, with the characters beside it, a word the dictionary writes with other
    // tones (載 for the 在 of 下|在 or 我下|在: 下載 is ㄒㄧㄚˋ ㄗㄞˇ there; 教育部 reads ㄗㄞˋ): the
    // word is learned for the syllables typed, or next time 下在 comes again, however often 載 is
    // picked (在 stays the usual ㄗㄞˋ). Each stretch of the sentence holding a pick, picks wholly
    // inside it and not all of it picked (learn_overrides has those); a stretch that was one word
    // is learn_broken_words'. Not for a pick that makes a word as typed in some stretch (工 in
    // 打公作 is for 打工: no 工作 for ㄍㄨㄥ ㄗㄨㄛ). before: what it would be without the picks.
    std::set<std::pair<int, int>> words;
    for (auto& seg : before)
        if (seg.length > 1) words.insert({seg.start, seg.length});
    auto was = chars_of(before), now = chars_of(segments_);
    std::vector<std::pair<int, int>> picks;
    for (auto& [span, v] : overrides_)
        if (!v.kept) picks.push_back(span);
    struct Found {
        int s, e;
        std::vector<std::pair<int, int>> inside;
        ustr text;
    };
    std::vector<Found> found;
    std::set<std::pair<int, int>> explained;
    for (auto [a, b] : runs_) {
        for (int s = a; s < b; ++s) {
            for (int e = s + 2; e <= std::min(b, s + MAX_PHRASE_LEN); ++e) {
                bool gap = false;
                for (int k = s; k < e; ++k)
                    if (!now.count(k) || !was.count(k)) gap = true;
                if (gap) break;
                std::vector<std::pair<int, int>> inside;
                bool out = false;
                int picked = 0;
                for (auto [x, y] : picks) {
                    if (!(x < e && s < x + y)) continue;
                    inside.push_back({x, y});
                    if (x < s || x + y > e) out = true;
                    picked += y;
                }
                if (inside.empty() || out) continue;
                std::vector<ustr> rd(readings.begin() + s, readings.begin() + e);
                ustr text;
                for (int k = s; k < e; ++k) text += now[k];
                if (lexicon_.has(rd, text))
                    explained.insert(inside.begin(), inside.end());
                else if (!words.count({s, e - s}) && picked < e - s && lexicon_.reads_with_other_tones(rd, text))
                    found.push_back({s, e, inside, text});
            }
        }
    }
    for (auto& f : found) {
        bool skip = false;
        for (auto& x : f.inside)
            if (explained.count(x)) skip = true;
        if (skip) continue;
        std::vector<ustr> rd(readings.begin() + f.s, readings.begin() + f.e);
        ustr key = join(rd, U'-'), old;
        for (int k = f.s; k < f.e; ++k) old += was[k];
        user.learn_phrase(key, f.text);
        user.forget_phrase(key, old);
    }
}

void Composer::learn_pairs(const std::vector<Segment>& before) {
    // a character picked beside a character on its own, the two no word of the dictionary (繪 after
    // 重, 重會 written: 重繪): half a pick of the pair, so the second time it is a word - a pick
    // alone never beats a common homophone picked a few times too (會), and nothing knows what it
    // was picked beside. One pair a pick, with the character on the left if it is on its own, else
    // the one on the right (重繪了: 重繪, never 繪了 too - 了 is on its own almost always, 我會了 would
    // turn 我繪了). Once a sentence; only a pick that changed the character (not one just looked
    // at); not a name picked once (你郝), nor a pick inside a word or next to a character of one
    // (自訂 + 蟲: no 訂蟲); not where both are picked (learn_group). The pair is learned for good as
    // any word (corrected back, it is forgotten: learn_broken_words). A pick that joins it with
    // characters on their own into a word of the dictionary (#105: 選｜自, 字 picked, reads 選字)
    // teaches that word, a whole pick as one picked from the list (else nothing did, and 選｜自 came
    // again however often 字 was picked): every other character of the word on its own before and not
    // picked, any length, once a sentence. before: what it would be without the picks.
    std::set<int> alone, now, picked;
    for (auto& seg : before)
        if (seg.length == 1 && seg.phrase.size() == 1) alone.insert(seg.start);
    for (auto& seg : segments_)
        if (seg.length == 1 && seg.phrase.size() == 1) now.insert(seg.start);
    for (auto& [span, v] : overrides_)
        if (!v.kept)
            for (int k = span.first; k < span.first + span.second; ++k) picked.insert(k);
    auto chars = chars_of(segments_), was = chars_of(before);
    std::set<std::pair<ustr, ustr>> done;
    for (auto& [span, v] : overrides_) {
        int s = span.first;
        if (v.kept || span.second != 1 || !alone.count(s)) continue;
        if (auto w = was.find(s), c = chars.find(s); w != was.end() && c != chars.end() && w->second == c->second)
            continue;
        if (!now.count(s)) {
            // (#105: the word of the dictionary it is in now, its other characters each on their own before)
            const Segment* seg = nullptr;
            for (auto& g : segments_)
                if (g.start <= s && s < g.start + g.length) seg = &g;
            if (!seg || seg->length < 2 || static_cast<int>(seg->phrase.size()) != seg->length) continue;
            bool loose = true;
            for (int k = seg->start; k < seg->start + seg->length; ++k)
                if (k != s && (!alone.count(k) || picked.count(k))) loose = false;
            bool in_run = false;
            for (auto& [x, y] : runs_)
                if (x <= seg->start && seg->start + seg->length <= y) in_run = true;
            if (!loose || !in_run) continue;
            std::vector<ustr> rd(readings.begin() + seg->start, readings.begin() + seg->start + seg->length);
            ustr key = join(rd, U'-');
            if (done.count({key, seg->phrase}) || !lexicon_.has(rd, seg->phrase)) continue;
            done.insert({key, seg->phrase});
            user.learn_phrase(key, seg->phrase);
            continue;
        }
        std::optional<std::pair<int, int>> pair;
        for (auto [a, b] : {std::pair<int, int>{s - 1, s}, std::pair<int, int>{s, s + 1}}) {
            int other = b == s ? a : b;
            bool in_run = false;
            for (auto& [x, y] : runs_)
                if (x <= a && b < y) in_run = true;
            if (!picked.count(other) && alone.count(other) && now.count(other) && in_run) {
                pair = {a, b};
                break;
            }
        }
        if (!pair) continue;
        auto [a, b] = *pair;
        std::vector<ustr> rd(readings.begin() + a, readings.begin() + b + 1);
        ustr text{chars.at(a), chars.at(b)};
        ustr key = join(rd, U'-');
        if (done.count({key, text}) || lexicon_.has(rd, text) || lexicon_.reads_with_other_tones(rd, text) ||
            user.phrase_count(key, text) >= 1)
            continue;
        done.insert({key, text});
        user.learn_half(key, text);
    }
}

void Composer::learn_spans(const std::vector<Segment>& before) {
    // characters picked a little apart in one stretch, what is between them right as it was (the 沈
    // and the 睿 of 沈家睿): what is written from the first to the last of them - SPAN_MAX characters
    // at most - is half a pick of a word, so a word the second time it is sent so. Each alone was
    // learned as a character (沈) and as a pair with its neighbour (家睿), never the name. Only single
    // characters picked, one of them at least changed (not all just looked at); not where every
    // character of it is picked (learn_group has it at once), nor what the dictionary has or the
    // user taught already; once a sentence. Every character of it on its own, in no word, as the
    // characters of a name are: with a word among them what was learned were pieces of sentences
    // (帶入注 of 帶入注音, 語料裡, 介面畫 - measured). before: what it would be without the picks.
    auto chars = chars_of(segments_), was = chars_of(before);
    std::set<int> single;
    for (auto& seg : segments_)
        if (seg.length == 1 && seg.phrase.size() == 1) single.insert(seg.start);
    std::set<std::pair<ustr, ustr>> done;
    for (auto& [x, y] : runs_) {
        std::vector<int> picks;
        for (auto& [span, v] : overrides_)
            if (!v.kept && span.second == 1 && x <= span.first && span.first < y) picks.push_back(span.first);
        if (picks.size() < 2) continue;
        int a = picks.front(), b = picks.back();
        if (b - a + 1 > SPAN_MAX || static_cast<int>(picks.size()) == b - a + 1) continue;
        bool wide = false;  // (a word picked whole among them: its own pick)
        for (auto& [span, v] : overrides_)
            if (!v.kept && span.second > 1 && span.first < b + 1 && a < span.first + span.second) wide = true;
        if (wide) continue;
        bool changed = false, whole = true;
        for (int k : picks) {
            auto w = was.find(k), c = chars.find(k);
            if (w == was.end() || c == chars.end() || w->second != c->second) changed = true;
        }
        for (int k = a; k <= b; ++k)
            if (!single.count(k)) whole = false;
        if (!changed || !whole) continue;
        std::vector<ustr> rd(readings.begin() + a, readings.begin() + b + 1);
        ustr text;
        for (int k = a; k <= b; ++k) text.push_back(chars.at(k));
        ustr key = join(rd, U'-');
        if (!like_a_name(lexicon_, rd, text) || done.count({key, text}) || lexicon_.has(rd, text) ||
            lexicon_.reads_with_other_tones(rd, text) || user.phrase_count(key, text) >= 1)
            continue;
        done.insert({key, text});
        user.learn_half(key, text);
    }
}

void Composer::learn_beside_words(const std::vector<Segment>& before) {
    // a character picked right beside a word the user taught, no word of the dictionary (沈 before
    // 家睿, learned from picks of 睿): half a pick of the two together, so a word the second time. The
    // pair rule leaves a pick next to a word alone (learn_pairs), so 沈 was learned as a character
    // only, and 審家睿 came again however often it was picked. Only a pick that changed the
    // character, on its own before and now; the word after it first, else the one before it;
    // SPAN_MAX characters at most; once a sentence. before: what it would be without the picks.
    std::set<int> alone;
    for (auto& seg : before)
        if (seg.length == 1 && seg.phrase.size() == 1) alone.insert(seg.start);
    auto chars = chars_of(segments_), was = chars_of(before);
    std::vector<const Segment*> words;
    for (auto& seg : segments_)
        if (seg.length > 1 && static_cast<int>(seg.phrase.size()) == seg.length) words.push_back(&seg);
    std::set<std::pair<ustr, ustr>> done;
    for (auto& [span, v] : overrides_) {
        int s = span.first;
        if (v.kept || span.second != 1 || !alone.count(s) || !chars.count(s)) continue;
        if (auto w = was.find(s); w != was.end() && w->second == chars.at(s)) continue;
        bool single = false;  // (else part of a word now)
        for (auto& seg : segments_)
            if (seg.start == s && seg.length == 1) single = true;
        if (!single) continue;
        // (the word after it first, then the others in their order)
        std::vector<const Segment*> order;
        for (auto* w : words)
            if (w->start == s + 1) order.push_back(w);
        for (auto* w : words)
            if (w->start != s + 1) order.push_back(w);
        for (auto* w : order) {
            int a = w->start, b = w->length;
            if (a != s + 1 && a + b != s) continue;
            int first = std::min(a, s);
            bool in_run = false;
            for (auto& [x, y] : runs_)
                if (x <= first && first + b + 1 <= y) in_run = true;
            if (b + 1 > SPAN_MAX || !in_run) continue;
            std::vector<ustr> word_rd(readings.begin() + a, readings.begin() + a + b);
            if (lexicon_.has(word_rd, w->phrase) || !user.learned(join(word_rd, U'-'), w->phrase)) continue;
            std::vector<ustr> rd(readings.begin() + first, readings.begin() + first + b + 1);
            ustr text = a == s + 1 ? ustr(1, chars.at(s)) + w->phrase : w->phrase + ustr(1, chars.at(s));
            ustr key = join(rd, U'-');
            if (!like_a_name(lexicon_, rd, text) || done.count({key, text}) || lexicon_.has(rd, text) ||
                lexicon_.reads_with_other_tones(rd, text) || user.phrase_count(key, text) >= 1)
                break;
            done.insert({key, text});
            user.learn_half(key, text);
            break;
        }
    }
}

void Composer::learn_what_learning_changed(const OrderedMap<ustr, OrderedMap<ustr, double>>& old_phrases) {
    // a word learned in this sentence turns a character right beside it into another one the next
    // time the same keys are typed (家睿 learned from picks of 睿: 沈家睿, just sent, reads 審家睿 from
    // then on - the word leaves 沈 on its own, and on its own it is 審): the character and the word
    // are learned together as they were sent, so what the user saw and sent stays. Seen by reading
    // the sentence again, without the picks, with what was just learned; only for a word that
    // became one now, a character on its own beside it in the same stretch, SPAN_MAX characters at
    // most, no word of the dictionary. old_phrases: as they were before this sentence taught anything.
    std::vector<std::pair<std::vector<ustr>, ustr>> fresh;
    for (auto& [key, bucket] : user.phrases) {
        if (key.find(U'-') == ustr::npos) continue;
        std::vector<ustr> rd = split(key, U'-');
        const auto* old_bucket = old_phrases.find(key);
        for (auto& [phrase, count] : bucket) {
            const double* old = old_bucket ? old_bucket->find(phrase) : nullptr;
            if (count >= 1 && (old ? *old : 0.0) < 1 && phrase.size() == rd.size()) fresh.push_back({rd, phrase});
        }
    }
    if (fresh.empty()) return;
    auto sent = chars_of(segments_);
    std::set<int> single;
    for (auto& seg : segments_)
        if (seg.length == 1 && seg.phrase.size() == 1) single.insert(seg.start);
    std::optional<std::map<int, char32_t>> again;
    const int n_readings = static_cast<int>(readings.size());
    for (auto& [rd, phrase] : fresh) {
        const int l = static_cast<int>(rd.size());
        for (int a = 0; a + l <= n_readings; ++a) {
            bool here = true;
            for (int k = 0; here && k < l; ++k) {
                auto c = sent.find(a + k);
                if (readings[a + k] != rd[k] || c == sent.end() || c->second != phrase[k]) here = false;
            }
            if (!here) continue;
            if (!again) {
                Overrides none;
                again = chars_of(convert_all(&none));
            }
            std::optional<std::pair<int, int>> run;
            for (auto& [x, y] : runs_)
                if (!run && x <= a && a + l <= y) run = std::pair<int, int>{x, y};
            if (!run) continue;
            // (the character before the word only, the family name: the one after it changing - 慢 after a
            // learned 鐘變 - made 鐘變慢, and 過程中變慢了 read 過程鐘變慢了)
            int first = a, last = a + l - 1, n = a - 1;
            if (auto now = again->find(n);
                run->first <= n && single.count(n) && now != again->end() && now->second != sent.at(n))
                first = n;
            if (last - first + 1 == l || last - first + 1 > SPAN_MAX) continue;
            std::vector<ustr> span(readings.begin() + first, readings.begin() + last + 1);
            ustr text;
            for (int k = first; k <= last; ++k) text.push_back(sent.at(k));
            ustr key = join(span, U'-');
            if (like_a_name(lexicon_, span, text) && !lexicon_.has(span, text) && user.phrase_count(key, text) < 1)
                user.learn_phrase(key, text);
        }
    }
}

void Composer::learn_group(const std::vector<std::tuple<int, std::vector<ustr>, ustr>>& group) {
    if (group.size() < 2) return;
    std::vector<ustr> rds;
    ustr phrase;
    for (auto& [_, rd, p] : group) {
        rds.insert(rds.end(), rd.begin(), rd.end());
        phrase += p;
    }
    if (static_cast<int>(rds.size()) <= MAX_PHRASE_LEN) user.learn_phrase(join(rds, U'-'), phrase);
}

void Composer::do_commit() {
    Undo undo{raw, forced_, chinese_, literal_, caps_, overrides_, digits_as_zhuyin_, context_word_, after_english_,
              fixed_, breaks_};
    undo.exact = exact_;
    undo.lm_context = lm_context_;
    undo.lm_units = lm_units_;
    undo.ja_context = ja_context_;
    undo.ja_sent = ja_sent_;
    undo.sent_side = sent_side_;  // (#112)
    undo.sent_open = sent_open_;  // (#112, findings #394)
    undo.sent_tail = sent_tail_;  // (#98)
    undo.context_held = context_held_;  // (#98, findings #407)
    undo.ja_predicted = ja_predicted_;  // (findings #202)
    undo.ja_lm_context = ja_lm_context_;
    undo.ja_pins = ja_pins_;
    for (auto& t : tokens)
        if (t.kind == Kind::Zh) undo.syllables.push_back({t.start, t.raw});
    undo.taken = taken_;
    undo.pending = pending_;
    undo.term_picks = term_picks_;
    user.simp_dropped.clear();  // (what a pick in Traditional mode takes of Simplified mode's memory, #32)
    undo.terms = learn_terms(false);  // (saved with the picks below: one save a commit, #32)
    undo.mark_from = mark_from_;
    undo.pair_from = pair_from_;
    // (#78: what is sent as the memory had it is used - before the picks below learn, so undo puts back in turn)
    undo.touched = user.touch_phrases(sent_units(static_cast<int>(raw.size())));
    bool zhuyin_words = learn_sent_zhuyin_words(static_cast<int>(raw.size()));  // (#104)
    zhuyin_words = forget_sent_zhuyin_words(static_cast<int>(raw.size())) || zhuyin_words;
    if ((!undo.terms.empty() || !undo.touched.empty() || zhuyin_words) && overrides_.empty()) user.save();
    if (!overrides_.empty()) {
        undo.contexts = touch_contexts(static_cast<int>(readings.size()));  // (#98, findings #400: before the picks learn)
        auto old_phrases = user.phrases;
        auto old_used = user.phrase_used;
        Overrides none;
        auto before = convert_all(&none);
        learn_broken_words(before);
        undo.contexts.insert(undo.contexts.end(), contexts_learned_.begin(), contexts_learned_.end());  // (#98)
        if (!undo.contexts.empty()) user.contexts.save();
        learn_tone_variant_words(before);
        learn_overrides();
        learn_pairs(before);
        learn_spans(before);
        learn_beside_words(before);
        learn_what_learning_changed(old_phrases);
        undo.learned = user.phrases_changed(old_phrases, old_used);
        user.save();
    }
    const Token* last = tokens.empty() ? nullptr : &tokens.back();
    if (ja_ && last && last->kind == Kind::En) {
        ja_finishing_ = true;  // (中日混打: the romaji still pending at the end made kana - kon: こん, #36)
        render();
        last = tokens.empty() ? nullptr : &tokens.back();
    }
    ustr text = composition;
    auto zp = zhuyin_punct(table_);
    if (last && last->kind == Kind::Partial && last->raw.size() == 1 && zp.count(last->raw[0]) &&
        chinese_before(tokens.size() - 1)) {
        // "你好," + Enter: the comma was never going to be ㄝ
        size_t shown = config.text("preview") == "zhuyin" ? last->value.size() : last->raw.size();
        text = text.substr(0, text.size() - shown) + lit_text(zp[last->raw[0]], last->raw, last);
    }
    remember(unpasted(text));
    // what is sent ends the sentence: the English at its end is not the next one's (Codex + Enter,
    // then co nk4 is 黑色, not co 色; look up 還是 reads its look within the sentence)
    after_english_ = false;
    if (last && last->kind == Kind::Zh && !segments_.empty()) context_word_ = segments_.back().phrase;
    else context_word_.reset();
    ja_context_ = ja_context_after(last);  // (中日混打, plan 5)
    ja_sent_ = ends_japanese(last);
    if (auto side = text_side(text, ja_sent_); !side.empty()) sent_side_ = side;  // (#112)
    sent_open_ = still_open(sent_open_, text);  // (#112, findings #394)
    sent_tail_ = 0;  // (#98: as converted, Traditional)
    if (last && last->kind == Kind::Zh && !segments_.empty() && !segments_.back().phrase.empty() &&
        is_han(segments_.back().phrase.back()))
        sent_tail_ = segments_.back().phrase.back();
    ja_lm_context_ = ja_lm_after(last);    // (plan 5b)
    {  // (接續前文選字, #37)
        std::vector<ustr> phrases;
        for (auto& seg : segments_) phrases.push_back(seg.phrase);
        ustr units = token_units();
        sent(phrases, &units);
    }
    undo.corrected = touch_corrections(static_cast<int>(raw.size()));
    {
        auto learned = learn_corrections(static_cast<int>(raw.size()));
        undo.corrected.insert(undo.corrected.end(), learned.begin(), learned.end());
    }
    undo.marks = learn_marks(static_cast<int>(raw.size()));  // (標點記憶, #83)
    undo.ja_learned = ja_learn(static_cast<int>(raw.size()), &undo.ja_picked);  // (中日混打's phrases and picks)
    undo.fragments = learn_fragments(static_cast<int>(raw.size()));  // (#80: for Tab)
    undo.dropped = user.simp_dropped;
    clear_input();
    commit = text;
    last_commit_ = std::make_pair(text, undo);
}

std::vector<Composer::TermChange> Composer::learn_terms(bool save, std::optional<int> end) {
    // 簡體輸出 (#32): each Mainland word picked here is learned for its Taiwan phrase; the Taiwan phrase picked
    // where its Mainland word came by itself forgets it; a Mainland word that came by itself and is sent so stays
    // (its day renewed). In the order of the phrases; end: only those before it (see engine/composer.py _learn_terms)
    std::vector<TermChange> changed;
    if (!user.simplified) return changed;
    for (auto& seg : segments_) {
        if (end && seg.start + seg.length > *end) continue;
        const ustr& p = seg.phrase;
        std::optional<ustr> t;
        auto it = term_picks_.find({seg.start, seg.length});
        if (it != term_picks_.end() && it->second.first == p) t = it->second.second;
        std::optional<ustr> def = user.default_term(p);
        if (!def && (!t || *t == p)) continue;
        std::optional<OrderedMap<ustr, double>> counts;
        std::optional<OrderedMap<ustr, int>> days;
        if (auto* c = user.replacements.find(p)) counts = *c;
        if (auto* d = user.replacement_used.find(p)) days = *d;
        changed.emplace_back(p, counts, days);
        if (!t) user.touch_replacement(p, *def);
        else if (*t != p) user.learn_replacement(p, *t);
        else user.forget_replacement(p);
    }
    if (!changed.empty() && save) user.save();
    return changed;
}

void Composer::note_as_typed(int start, int end) {
    // 校正記憶: the user put the keys of a corrected syllable back as typed: learned once sent
    for (auto& t : tokens)
        if (t.kind == Kind::Zh && t.start == start && !t.corrected.empty()) {
            if (end < 0 || start + static_cast<int>(t.raw.size()) == end) pending_[start] = {t.raw, U""};
            return;
        }
}

std::pair<std::vector<int>, Overrides> Composer::picks_by_key() const {
    std::vector<int> starts;
    for (auto& t : tokens)
        if (t.kind == Kind::Zh) starts.push_back(t.start);
    return {starts, overrides_};
}

void Composer::picks_back(const std::pair<std::vector<int>, Overrides>& before) {
    // the picks saved by picks_by_key, numbered by the syllables now (有813個好: 好 was the third,
    // is the fourth); those whose keys are no longer syllables are dropped (see composer.py)
    overrides_ = renumber(before.first, before.second, nullptr).first;
    replaced_.clear();
    refresh();
}

std::pair<Overrides, Composer::TermPicks> Composer::renumber(const std::vector<int>& starts,
                                                                        const Overrides& overrides,
                                                                        const TermPicks* terms) const {
    // picks (overrides, 簡體輸出's term_picks) numbered by syllables at the raw offsets starts, numbered by the tokens
    // now; those whose keys are no syllables in a row now go, and a pin kept around a pick goes with it
    // (engine/composer.py _renumber)
    std::map<int, int> now;
    int n = 0;
    for (auto& t : tokens)
        if (t.kind == Kind::Zh) now[t.start] = n++;
    auto moved = [&](int s, int l) -> std::optional<int> {  // syllables s..s+l-1 then, numbered now
        if (s < 0 || s + l > static_cast<int>(starts.size())) return std::nullopt;
        auto first = now.find(starts[s]);
        if (first == now.end()) return std::nullopt;
        for (int k = 0; k < l; ++k) {
            auto at = now.find(starts[s + k]);
            if (at == now.end() || at->second != first->second + k) return std::nullopt;
        }
        return first->second;
    };
    Overrides kept;
    for (auto& [span, v] : overrides) {
        auto first = moved(span.first, span.second);
        if (!first) continue;
        Pin pin = v;
        if (pin.kept && !by_bar(pin.by)) {  // (kept around a pick: that pick's place moves too)
            auto by = moved(pin.by.first, pin.by.second);
            if (!by) continue;
            pin.by.first = *by;
        }
        kept[{*first, span.second}] = pin;
    }
    TermPicks kept_terms;
    if (terms)
        for (auto& [span, v] : *terms)
            if (auto first = moved(span.first, span.second)) kept_terms[{*first, span.second}] = v;
    return {std::move(kept), std::move(kept_terms)};
}

bool Composer::note_code(int start) {
    // 代碼記憶: the keys from start put back as typed: if they are a code with the English right next to
    // them (gp + t4 read gp赤: gpt4; ji3 + mp3 read 我允: mp3), it is noted as English, learned once sent
    if (token_index(start) == tokens.size()) return false;
    int k = static_cast<int>(token_index(start));
    auto joined = [&](int a, int b) {  // tokens[a] runs straight into tokens[b]: no space between
        return !ends_with(tokens[a].raw, std::string(" ")) &&
               tokens[a].start + static_cast<int>(tokens[a].raw.size()) == tokens[b].start;
    };
    int a = k, b = k;
    while (a > 0 && tokens[a - 1].kind == Kind::En && joined(a - 1, a)) --a;
    while (b + 1 < static_cast<int>(tokens.size()) && tokens[b + 1].kind == Kind::En && joined(b, b + 1)) ++b;
    std::string keys;
    for (int n = a; n <= b; ++n) keys += tokens[n].raw;
    keys = rstrip(keys);
    if (!is_code(keys)) return false;
    pending_[tokens[a].start] = {keys, AS_ENGLISH};
    return true;
}

void Composer::note_code_part(int begin, int end) {
    // 代碼記憶: raw[begin:end] kept as typed where the rest was picked as Chinese (win10g4: win10是)
    std::string keys = raw.substr(begin, end - begin);
    if (is_code(keys)) pending_[begin] = {keys, AS_ENGLISH};
}

void Composer::note_split(int begin, int c, int j) {
    // keys c..j picked from the bar as a syllable, raw[begin:c] before them kept as typed: English letters right before
    // it (CP56 picked CP值, #42) is noted, learned once sent - the setting on or off. At c: the English's own start has
    // 代碼記憶's note (note_code_part, note_code)
    std::string english = raw.substr(begin, c - begin);
    auto parsed = table_.parse_syllable(std::string_view(raw).substr(c, j - c));
    if (all_alpha(english) && parsed) pending_[c] = {split_keys(english, rstrip(raw.substr(c, j - c))), parsed->first};
}

void Composer::note_split_back(int start) {
    // the syllable at raw offset start, right after English letters, put back as typed (CP值 back to CP56): noted
    // against what note_split learned there, if anything (#42)
    size_t k = token_index(start);
    const Token* before = k < tokens.size() ? english_before(k) : nullptr;
    if (!before || tokens[k].kind != Kind::Zh) return;
    std::string keys = split_keys(before->raw, rstrip(tokens[k].raw));
    if (user.corrections.has_picks(keys)) pending_[start] = {keys, U""};
}

std::vector<CorrectionMemory::Change> Composer::learn_corrections(int upto) {
    // the picks noted for the keys before upto, sent now, if they still stand (see composer.py)
    std::vector<CorrectionMemory::Change> changes;
    for (auto& [start, v] : pending_) {
        auto& [keys, choice] = v;
        bool split = keys.find(SPLIT_MARK) != std::string::npos;
        // (off: 代碼記憶 and the syllables after English only)
        if (start >= upto || !(table_.autocorrect || is_code(keys) || split)) continue;
        if (split) {  // (#42: a syllable picked right after English, or put back as typed)
            size_t at = keys.find(SPLIT_MARK);
            std::string english = keys.substr(0, at), typed = keys.substr(at + SPLIT_MARK.size());
            if (start < static_cast<int>(english.size()) ||
                raw.compare(start - english.size(), english.size(), english) != 0 ||
                raw.compare(start, typed.size(), typed) != 0)
                continue;
            size_t k = token_index(start);
            if (!choice.empty()) {  // (still that syllable, right after that English)
                const Token* before = k < tokens.size() ? english_before(k) : nullptr;
                if (!before || before->raw != english || tokens[k].kind != Kind::Zh || tokens[k].value != choice ||
                    rstrip(tokens[k].raw) != typed)
                    continue;
            } else {  // (as typed: no syllable there)
                bool syllable = false;
                for (auto& t : tokens)
                    if (t.kind == Kind::Zh && t.start <= start && start < t.start + static_cast<int>(t.raw.size()))
                        syllable = true;
                if (syllable) continue;
            }
        } else if (choice == AS_ENGLISH) {  // (still English, all of it)
            bool still = false;
            for (auto& t : tokens)
                if (t.start == start && t.kind != Kind::Zh && rstrip(t.raw) == keys) still = true;
            if (!still) continue;
        } else if (choice.empty() && contains(exact_, start) && raw.compare(start, keys.size(), keys) == 0 &&
                   is_code(keys)) {
            // (a code read as before 代碼記憶 learned it)
        } else if (choice.empty() && contains(forced_, start) && raw.compare(start, keys.size(), keys) == 0 &&
                   [&] {
                       for (auto& t : tokens) {
                           if (t.start == start && t.raw == keys) return false;
                           if (t.kind == Kind::Zh && t.start <= start &&
                               start < t.start + static_cast<int>(t.raw.size()))
                               return false;
                       }
                       return true;
                   }()) {
            // (put back as typed and split since: e; of e;e; read as e + ;, no syllable there)
        } else {
            const Token* tok = nullptr;
            for (auto& t : tokens)
                if (t.start == start && t.raw == keys) {
                    tok = &t;
                    break;
                }
            if (!tok) continue;
            if (choice.empty() && tok->kind == Kind::Zh && !tok->corrected.empty()) continue;  // (corrected again since)
            if (!choice.empty() && (tok->kind != Kind::Zh || tok->value != choice)) continue;
        }
        auto c = user.corrections.record(keys, choice);
        changes.insert(changes.end(), c.begin(), c.end());
    }
    for (auto it = pending_.begin(); it != pending_.end();) {
        if (it->first < upto) it = pending_.erase(it);
        else ++it;
    }
    if (!changes.empty()) user.corrections.save();
    return changes;
}

bool Composer::learned_code(const Token* tok) const {
    return tok && tok->kind == Kind::En && !contains(exact_, tok->start) &&
           user.corrections.codes().count(rstrip(tok->raw));
}

void Composer::correction_choices(const Token* tok, std::vector<ustr>& labels, std::vector<Action>& actions) const {
    // ↓ on keys read as English or a number that 注音自動校正 could read as a syllable (si3 on its
    // own: 你; the 813 of 有813個: 把): those characters, then the keys as typed; not for English
    // it leaves alone (look, Python, abc@example.com). A code 代碼記憶 reads as English (mp3) has
    // first what it read as before (see code_choices), the setting on or off.
    if (!tok || tok->kind != Kind::En || contains(literal_, tok->start)) return;
    bool code = learned_code(tok);
    if (code) code_choices(tok, labels, actions);
    if (table_.autocorrect &&
        (code || !contains(protected_offsets(raw, english_, user.english, user.sure_english(), {}), tok->start)))
        autocorrect_choices(tok, labels, actions);
    if (!labels.empty()) {
        Action act;
        act.type = "raw";
        act.word = rstrip(tok->raw);
        act.start = tok->start;
        labels.push_back(as_typed(tok->start, act.word));
        actions.push_back(act);
    }
}

void Composer::code_choices(const Token* tok, std::vector<ustr>& labels, std::vector<Action>& actions) const {
    // ↓ on a code 代碼記憶 reads as English (mp3): what it read as before it learned it (允, gp赤 for
    // the gpt4 of look gpt4), then the other characters of that syllable
    std::string keys = rstrip(tok->raw);
    int end = tok->start + static_cast<int>(keys.size());
    Action plain;
    plain.type = "plain";
    plain.start = tok->start;
    plain.word = keys;
    ustr before = preview(plain, tok->start, end);
    if (before == as_typed(tok->start, keys)) return;
    labels.push_back(before);
    actions.push_back(plain);
    if (auto parsed = table_.parse_syllable(keys)) {  // (one syllable: the other characters for it)
        for (auto& [p, _] : phrase_candidates({parsed->first}, lexicon_, &user)) {
            if (labels.size() >= static_cast<size_t>(page_size())) break;
            if (std::find(labels.begin(), labels.end(), p) != labels.end()) continue;
            labels.push_back(p);
            Action act = plain;
            act.text = p;
            actions.push_back(act);
        }
    }
}

void Composer::autocorrect_choices(const Token* tok, std::vector<ustr>& labels, std::vector<Action>& actions) const {
    // the characters 注音自動校正 could read tok's keys as (si3: 你, 抹...), not in labels, a page in all
    std::vector<std::pair<std::string, ustr>> found;  // (keys, reading)
    std::vector<std::string> variants{rstrip(tok->raw)};
    if (tok->raw != variants[0]) variants.push_back(tok->raw);
    for (auto& keys : variants) {
        if (keys.empty() || keys.size() > static_cast<size_t>(MAX_SYL_KEYS)) continue;
        auto parsed = table_.parse_syllable(keys);
        std::vector<ustr> rds = table_.adjacent_parses(keys);
        if (parsed && !parsed->second) rds.push_back(parsed->first);  // (out of order: 813)
        if (!all_digit(rstrip(keys)))
            if (auto fixed = without_double(table_, keys, english_)) rds.push_back(fixed->first);
        for (auto& r : rds) {
            std::pair<std::string, ustr> f{keys, r};
            if (std::find(found.begin(), found.end(), f) == found.end()) found.push_back(f);
        }
    }
    std::stable_sort(found.begin(), found.end(),
                     [&](auto& a, auto& b) { return table_.score(a.second) > table_.score(b.second); });
    std::unordered_set<ustr> seen(labels.begin(), labels.end());
    for (auto& [keys, reading] : found) {
        auto cands = phrase_candidates({reading}, lexicon_, &user);
        for (size_t k = 0; k < cands.size() && k < 3; ++k) {
            const ustr& p = cands[k].first;
            if (labels.size() >= static_cast<size_t>(page_size()) || !seen.insert(p).second) continue;
            labels.push_back(p);
            Action act;
            act.type = "taken";
            act.start = tok->start;
            act.end = tok->start + static_cast<int>(keys.size());
            act.reading = reading;
            act.text = p;
            actions.push_back(act);
        }
    }
}

ustr Composer::undo_commit() {
    // right after text was sent: bring its keys back for another try; returns
    // the text the front end must delete first ("" = nothing to undo)
    LmAction action(lm_action_depth_);
    if (!raw.empty() || !last_commit_) return U"";
    auto [text, undo] = *last_commit_;
    last_commit_.reset();
    raw = undo.raw;
    forced_ = undo.forced;
    chinese_ = undo.chinese;
    breaks_ = undo.breaks;
    exact_ = undo.exact;
    taken_ = undo.taken;
    pending_ = undo.pending;
    literal_ = undo.literal;
    caps_ = undo.caps;
    fixed_ = undo.fixed;
    mark_from_ = undo.mark_from;
    pair_from_ = undo.pair_from;
    overrides_ = undo.overrides;
    digits_as_zhuyin_ = undo.digits_as_zhuyin;
    context_word_ = undo.context_word;
    lm_context_ = undo.lm_context;
    lm_units_ = undo.lm_units;
    ja_context_ = undo.ja_context;
    ja_sent_ = undo.ja_sent;
    sent_side_ = undo.sent_side;  // (#112)
    sent_open_ = undo.sent_open;  // (#112, findings #394)
    sent_tail_ = undo.sent_tail;  // (#98)
    context_held_ = undo.context_held;  // (#98, findings #407)
    ja_predicted_ = undo.ja_predicted;
    ja_lm_context_ = undo.ja_lm_context;
    ja_pins_ = undo.ja_pins;
    after_english_ = undo.after_english;
    term_picks_ = undo.term_picks;
    if (!undo.learned.empty() || !undo.dropped.empty() || !undo.touched.empty()) {  // picked by mistake: nothing learned
        user.restore_phrases(undo.learned);
        user.restore_touched(undo.touched);  // (#78: the renewal before the picks, put back after them)
        user.restore_simplified(undo.dropped);  // (nor taken of Simplified mode's memory, #32)
        user.save();
    }
    if (!undo.terms.empty()) {  // (the Mainland words of 簡體輸出 the same, #32)
        for (auto it = undo.terms.rbegin(); it != undo.terms.rend(); ++it) {
            auto& [p, counts, days] = *it;
            if (counts) user.replacements.set(p, *counts);
            else user.replacements.erase(p);
            if (days) user.replacement_used.set(p, *days);
            else user.replacement_used.erase(p);
        }
        user.save();
    }
    if (!undo.corrected.empty()) user.corrections.restore(undo.corrected);  // (校正記憶 the same)
    if (!undo.marks.empty()) user.punct.restore(undo.marks);  // (標點記憶, #83)
    if (!undo.ja_learned.empty()) user.ja_phrases.restore(undo.ja_learned);  // (中日混打's phrases, plan 6)
    if (!undo.ja_picked.empty()) user.ja_picks.restore(undo.ja_picked);     // (...and its picks, plan 7)
    if (!undo.fragments.empty()) {  // (#80: the fragments sent)
        user.zh_fragments.restore(undo.fragments);
        user.zh_fragments.save();
    }
    if (!undo.contexts.empty()) {  // (#98: the spellings learned with their neighbours)
        user.contexts.restore(undo.contexts);
        user.contexts.save();
    }
    caret_.reset();
    commit.clear();
    refresh(&undo.syllables);  // (the syllables the picks are numbered by)
    open_candidates(false);  // (the last word's list, a mark at the end or not: findings #234)
    return text;
}

ustr Composer::unpasted(const ustr& text) const {
    // text (what is shown from the start, or a head of it) with what was pasted (#107: mark_from_ "paste") as spaces, and
    // the whole run of ASCII around it: nothing pasted is learned as an English word or an e-mail (findings #370), nor the
    // half typed of an address, path or e-mail (findings #377; engine/composer.py _unpasted)
    bool any = false;
    for (auto& [a, v] : mark_from_)
        if (std::get<3>(v) == "paste") any = true;
    if (!any) return text;
    ustr out = text;
    size_t pos = 0;
    for (auto& t : tokens) {
        if (pos >= out.size()) break;
        size_t w = static_cast<size_t>(width(t));
        auto* v = mark_entry(t);
        if (v && std::get<3>(*v) == "paste") {
            size_t a = pos, b = std::min(pos + w, out.size());
            auto ascii = [](char32_t c) { return c >= U'!' && c <= U'~'; };
            while (a > 0 && ascii(out[a - 1])) --a;
            while (b < out.size() && ascii(out[b])) ++b;
            for (size_t i = a; i < b; ++i) out[i] = U' ';
        }
        pos += w;
    }
    return out;
}

void Composer::remember(const ustr& text) {
    if (!config.flag("remember_words") || ja_) return;  // (中日混打 types no English: nothing learned, #36)
    std::string s = to_utf8(text);
    bool found = false;
    for (auto it = std::sregex_iterator(s.begin(), s.end(), word_to_remember()); it != std::sregex_iterator(); ++it) {
        user.learn_word(rstrip(it->str(), ".,;:!?"));
        found = true;
    }
    for (auto& w : english_words_in(s)) {
        user.learn_word(w);
        found = true;
    }
    if (found) user.save();
}

bool Composer::may_split(const std::string& r) const {
    // "googlen. " could still become google搜 once the next syllable arrives
    for (size_t k = 2; k + 1 < r.size(); ++k)
        if (english_.contains(lower(r.substr(0, k))) && table_.parse_syllable(std::string_view(r).substr(k))) return true;
    return false;
}

bool Composer::chinese_before(size_t i) const {
    if (i == 0) return context_word_.has_value();
    const Token& prev = tokens[i - 1];
    // (a symbol joined into the text (#52) as a mark is; not the symbol keyboard's letters and digits, as typed:
    // engine/composer.py)
    bool alnum = !prev.value.empty() && std::all_of(prev.value.begin(), prev.value.end(), [](char32_t c) {
        return (c >= U'0' && c <= U'9') || (c >= U'a' && c <= U'z') || (c >= U'A' && c <= U'Z');
    });
    return prev.kind == Kind::Zh || (prev.kind == Kind::Lit && prev.value != U" ") ||
           (prev.kind == Kind::Fix && !joined_space(prev) && !alnum);
}

const std::vector<Token>& Composer::tokens_with(const std::set<int>& chinese, const std::set<int>& forced) {
    // the keys as tokens, with these marks of 注音 / English
    tokens = tokenize(raw, table_, &user, english_, forced, after_english_, digits_as_zhuyin_, literal_, chinese, &fixed_,
                      &lexicon_, &breaks_, &exact_, &taken_, bigram_, lm(), sent_ptr(), context_len(), knows_english(),
                      lit_keys(), config.flag("completion"), picks_, ja_);
    marks_before_symbols();
    return tokens;
}

std::vector<std::pair<std::set<int>, std::set<int>>> Composer::seam_marks(const std::vector<Token>& toks, size_t k,
                                                                          const std::set<int>& chinese,
                                                                          const std::set<int>& forced) const {
    // #55: the marks of the other splits around the English token toks[k], on top of these (engine/composer.py
    // _seam_marks)
    std::vector<std::pair<std::set<int>, std::set<int>>> out;
    const Token& t = toks[k];
    std::string core = t.raw;
    while (!core.empty() && core.back() == ' ') core.pop_back();
    int end = t.start + static_cast<int>(core.size());
    bool user_forced = false;
    for (int f : forced_)
        if (t.start <= f && f < end) user_forced = true;
    if (!user_forced)
        for (int b = std::max(t.start + 1, end - SPLIT_KEYS); b < end; ++b) {
            auto ch = chinese;
            ch.insert(b);
            out.push_back({ch, forced});
        }
    if ((!t.raw.empty() && t.raw.back() == ' ') || k + 1 >= toks.size() ||
        (toks[k + 1].kind != Kind::Zh && toks[k + 1].kind != Kind::Partial) || toks[k + 1].start != end)
        return out;
    for (int m = 1; m <= SPLIT_KEYS; ++m) {
        if (end + m > static_cast<int>(raw.size())) break;
        bool cut = false;
        for (int c : chinese)
            if (end <= c && c < end + m) cut = true;
        if (cut) break;
        std::string ext = raw.substr(static_cast<size_t>(end), static_cast<size_t>(m));
        bool digits = !core.empty() && core.back() >= '0' && core.back() <= '9' &&
                      std::all_of(ext.begin(), ext.end(), [](char c) { return c >= '0' && c <= '9'; });
        if (!digits && !english_.contains(lower(core + ext))) continue;
        auto ch = chinese;
        if (end + m < static_cast<int>(raw.size())) ch.insert(end + m);
        auto fo = forced;
        for (int x = end; x < end + m; ++x) fo.insert(x);
        out.push_back({ch, fo});
    }
    return out;
}

std::optional<std::tuple<size_t, int, int>> Composer::seam(const std::vector<Token>& toks, int start) const {
    // the English token starting at raw offset start and the syllables right after it: (its index, how many, raw
    // offset of their end); spaces and zhuyin keys taken as punctuation right after the English are stepped over
    // (engine/composer.py _seam)
    size_t k = 0;
    while (k < toks.size() && toks[k].start != start) ++k;
    if (k == toks.size() || toks[k].kind != Kind::En) return std::nullopt;
    size_t j = k + 1;
    if (j < toks.size() && toks[j].start != toks[k].start + static_cast<int>(toks[k].raw.size()))
        return std::make_tuple(k, 0, toks[j].start);
    while (j < toks.size() && toks[j].kind == Kind::Lit && !toks[j].raw.empty() &&
           toks[j].raw.find_first_not_of(SEAM_KEYS) == std::string::npos &&
           toks[j].start == toks[j - 1].start + static_cast<int>(toks[j - 1].raw.size()))
        ++j;
    size_t first = j;
    while (j < toks.size() && toks[j].kind == Kind::Zh) ++j;
    return std::make_tuple(k, static_cast<int>(j - first),
                           j < toks.size() ? toks[j].start : static_cast<int>(raw.size()));
}

std::optional<std::tuple<ustr, ustr, std::string>> Composer::pin_reading(const Token& t, const ustr& r) const {
    // a syllable picked on as r that 注音自動校正 now reads otherwise, the same keys: (value, orig, corrected) putting
    // the pick's reading back (refresh's pinned; keeps_picks; engine/composer.py _pin_reading)
    if (t.corrected == "valid" && r == t.orig) return std::make_tuple(t.orig, ustr(), std::string());
    if (t.corrected == "tone") {  // (the tone of the pick, not the one the sentence now prefers)
        auto forms = table_.toned_forms(t.raw);
        if (std::find(forms.begin(), forms.end(), r) != forms.end()) return std::make_tuple(r, t.orig, t.corrected);
    } else if (t.corrected == "adjacent" || t.corrected == "stray") {  // (#61: si3 picked as 妳's ㄋㄧˇ, not the ㄋㄚˇ of
                                                                        // 那是 typed on; #115 the same)
        auto alts = guess_readings(table_, t);
        if (std::find(alts.begin(), alts.end(), r) != alts.end()) return std::make_tuple(r, t.orig, t.corrected);
    } else if (t.corrected.empty()) {
        auto alts = table_.adjacent_parses(t.raw);
        for (auto& a : table_.nasal_swaps(t.value)) alts.push_back(a);  // (ㄣ/ㄥ too, #38)
        if (std::find(alts.begin(), alts.end(), r) != alts.end()) return std::make_tuple(r, t.value, std::string("valid"));
    }
    return std::nullopt;
}

bool Composer::keeps_picks(const std::vector<Token>& toks,
                           const std::vector<std::pair<std::vector<int>, std::vector<ustr>>>& picks,
                           const std::map<int, std::pair<std::string, ustr>>& pinned) const {
    // the picks (raw offsets of their syllables, their readings) are syllables of these tokens, in a row, read so - or
    // read otherwise by 注音自動校正, the same keys, which refresh puts back (pinned, pin_reading)
    std::map<int, const Token*> now;
    std::map<int, int> number;
    int n = 0;
    for (auto& t : toks)
        if (t.kind == Kind::Zh) {
            now[t.start] = &t;
            number[t.start] = n++;
        }
    for (auto& [starts, readings] : picks) {
        auto first = number.find(starts[0]);
        if (first == number.end()) return false;
        for (size_t j = 0; j < starts.size(); ++j) {
            auto it = now.find(starts[j]);
            if (it == now.end() || number[starts[j]] != first->second + static_cast<int>(j) || j >= readings.size())
                return false;
            const Token& t = *it->second;
            if (t.value == readings[j]) continue;
            auto pin = pinned.find(t.start);
            if (!table_.autocorrect || contains(exact_, t.start) || pin == pinned.end() || pin->second.first != t.raw ||
                pin->second.second != readings[j] || !pin_reading(t, readings[j]))
                return false;
        }
    }
    return true;
}

void Composer::split_by_model(const std::vector<int>& old, const std::map<int, std::pair<std::string, ustr>>& pinned) {
    // #55: the split of the keys around each English token the model reads likelier, each alone on the text up to the
    // end of the syllables right after it; a split that would lose a pick is not taken, and the picks follow their keys
    // (engine/composer.py _split_by_model)
    const LmScorer* scorer = lm();
    bool taken_before = split_taken_;
    split_taken_ = false;
    if (!knows_english() || !scorer) {
        if (taken_before) picks_follow(old);  // (a setting changed: the split taken goes, the picks follow their keys)
        return;
    }
    std::vector<Token> base = tokens;
    auto kept_readings = readings;
    auto kept_segments = segments_;
    std::vector<std::pair<std::vector<int>, std::vector<ustr>>> picks;
    for (auto& [span, v] : overrides_) {
        if (span.first + span.second > static_cast<int>(old.size())) continue;
        std::vector<int> starts;
        for (int j = 0; j < span.second; ++j) starts.push_back(old[span.first + j]);
        picks.push_back({starts, v.first});
    }
    std::set<int> chinese = chinese_, forced = forced_;
    std::vector<Token> toks = base;
    int done = -1;
    while (true) {
        size_t k = 0;
        while (k < toks.size() && !(toks[k].kind == Kind::En && toks[k].start > done && !forced_.count(toks[k].start)))
            ++k;
        if (k == toks.size()) break;
        int start = toks[k].start;
        done = start;
        auto here = seam(toks, start);
        if (std::get<1>(*here) < static_cast<int>(SPLIT_AFTER)) continue;
        std::vector<std::pair<std::set<int>, std::set<int>>> marks{{chinese, forced}};
        for (auto& m : seam_marks(toks, k, chinese, forced)) marks.push_back(std::move(m));
        std::optional<int64_t> best;
        std::optional<size_t> pick;
        std::vector<Token> pick_tokens;
        std::set<std::vector<std::tuple<int, std::string, ustr>>> read;
        for (size_t n = 0; n < marks.size(); ++n) {
            std::vector<Token> trial = n == 0 ? toks : tokens_with(marks[n].first, marks[n].second);
            auto key = token_key(trial);
            if (read.count(key)) continue;
            read.insert(std::move(key));
            auto got = seam(trial, start);
            if (!got || std::get<1>(*got) < static_cast<int>(SPLIT_AFTER)) continue;
            std::vector<std::pair<std::vector<int>, std::vector<ustr>>> here_picks;  // (of this stretch only)
            for (auto& p : picks)
                if (p.first[0] < std::get<2>(*got)) here_picks.push_back(p);
            if (!keeps_picks(trial, here_picks, pinned)) continue;  // (too few syllables after the English, or a pick lost)
            tokens = trial;
            readings.clear();
            for (auto& t : trial)
                if (t.kind == Kind::Zh) readings.push_back(t.value);
            const Overrides none;
            segments_ = convert_all(&none);
            ustr units = token_units(std::get<2>(*got));
            int64_t score = scorer->units_logp(units) + SPLIT_UNIT_Q * static_cast<int64_t>(units.size()) +
                            (n == 0 ? SPLIT_MARGIN_Q : 0);
            if (!best || score > *best) {
                best = score;
                pick = n;
                pick_tokens = std::move(trial);
            }
        }
        if (pick) {
            toks = std::move(pick_tokens);
            chinese = marks[*pick].first;
            forced = marks[*pick].second;
            if (*pick > 0) split_taken_ = true;
        }
    }
    tokens = std::move(toks);
    readings = std::move(kept_readings);  // (the trials' reading: refresh reads the tokens decided anew)
    segments_ = std::move(kept_segments);
    if (split_taken_ || taken_before) picks_follow(old);
}

void Composer::picks_follow(const std::vector<int>& old) {
    // #55: the picks, numbered by the syllables before (old: their raw offsets), numbered by the tokens now; those whose
    // keys are no syllables in a row now go (engine/composer.py _picks_follow)
    auto [kept, terms] = renumber(old, overrides_, &term_picks_);
    bool same = kept.size() == overrides_.size();
    for (auto a = kept.begin(), b = overrides_.begin(); same && a != kept.end(); ++a, ++b) same = a->first == b->first;
    if (!same) replaced_.clear();  // (what Tab replaced, numbered as before)
    overrides_ = std::move(kept);
    term_picks_ = std::move(terms);
}

void Composer::marks_before_symbols() {
    // a , . ; after Chinese right before a symbol joined there (#52) is the mark, as with more typed after it or at
    // Enter (engine/composer.py _marks_before_symbols)
    std::optional<std::map<char, ustr>> zp;
    for (size_t i = 0; i + 1 < tokens.size(); ++i) {
        const Token& t = tokens[i];
        const Token& next = tokens[i + 1];
        // (before any fix: a mark a swap left there - findings #108, 我「你好。」 with 「 swapped sent 我『你好.』 - or a pick
        // from the replacement bar, findings #115: 你，好 with 好 as ㄏㄠˇ sent 你,ㄏㄠˇ)
        if (t.kind != Kind::Partial || next.kind != Kind::Fix) continue;
        if (!zp) zp = zhuyin_punct(table_);
        auto key = t.raw.size() == 1 ? zp->find(t.raw[0]) : zp->end();
        if (key != zp->end() && chinese_before(i)) tokens[i] = Token{Kind::Lit, t.raw, key->second, t.start};
    }
}

bool Composer::is_symbol_key(size_t i) const {
    // one symbol key with no zhuyin on it: punctuation or a symbol on its own
    const Token& tok = tokens[i];
    if (tok.raw.size() != 1 || all_alnum(tok.raw) || table_.has_key(tok.raw[0]) || tok.raw == " ") return false;
    if (tok.kind == Kind::Lit) return true;
    return tok.kind == Kind::En && (i == 0 || tokens[i - 1].kind != Kind::En);
}

void Composer::auto_commit() {
    // the whole sentence (Chinese, English, symbols) stays until Enter, like the
    // ASUS IME; only a very long one sends its older part
    if (typing_over_) return;  // (a closing key that may be taken back: after drop_doubled_closer, findings #272)
    if (!tokens.empty() && tokens.back().kind == Kind::Zh && raw.size() > MAX_RAW) commit_head();
}

void Composer::commit_head() {
    // buffer too long: send the oldest phrases, as few as bring it back to MAX_RAW keys
    // (like the ASUS IME: the rest stays to be edited)
    std::vector<const Token*> zh;
    for (auto& t : tokens)
        if (t.kind == Kind::Zh) zh.push_back(&t);
    std::vector<int> starts;
    for (auto& seg : segments_)
        if (seg.start > 0) starts.push_back(seg.start);
    if (starts.empty()) return;
    std::sort(starts.begin(), starts.end());
    int b = starts.back();
    for (int st : starts)
        if (raw.size() - zh[st]->start <= MAX_RAW) {
            b = st;
            break;
        }
    commit_until(zh[b]->start);
}

void Composer::commit_until(int tok_start) {
    // send the text being typed up to raw offset tok_start - a token's start, never inside a phrase: what is sent learns
    // as the oldest phrases of a long sentence always did, what stays is read again from its keys with its picks
    // (commit_head: those oldest phrases; paste, #107: up to the end of what was pasted, or the oldest part)
    std::vector<const Token*> zh;
    for (auto& t : tokens)
        if (t.kind == Kind::Zh) zh.push_back(&t);
    int b = 0;
    for (auto* t : zh)
        if (t->start < tok_start) ++b;
    int upto = 0;  // (the characters of the tokens before tok_start: syl_offset(b) when it is a syllable's start)
    for (auto& t : tokens)
        if (t.start < tok_start) upto += width(t);
    const ustr sent_text = composition.substr(0, static_cast<size_t>(upto));  // (#112: its side, below)
    const ustr learn = unpasted(composition.substr(0, upto));  // (before mark_from_ moves along below - findings #370)
    Overrides head;
    for (auto& [sp, v] : overrides_)
        if (sp.first + sp.second <= b) head[sp] = v;
    if (!touch_contexts(b).empty()) user.contexts.save();  // (#98, findings #400: the spellings shown sent: used)
    // 簡體輸出 (#32): the Mainland words in what is sent are learned; the others move with their phrases
    bool terms = !learn_terms(false, b).empty();
    {
        TermPicks moved_terms;
        for (auto& [sp, v] : term_picks_)
            if (sp.first >= b) moved_terms[{sp.first - b, sp.second}] = v;
        term_picks_ = std::move(moved_terms);
    }
    if (!head.empty()) {
        Overrides saved = overrides_;
        overrides_ = head;
        learn_overrides();
        overrides_ = saved;
    }
    if (!head.empty() || terms) user.save();  // (once, #32)
    Overrides moved;
    for (auto& [sp, v] : overrides_)
        if (sp.first >= b) {
            Pin p = v;
            if (p.kept && !by_bar(p.by)) p.by.first -= b;  // (the pick it belongs to moves along)
            moved[{sp.first - b, sp.second}] = p;
        }
    overrides_ = std::move(moved);
    replaced_.clear();
    drop_orphans();
    {
        bool touched = !user.touch_phrases(sent_units(tok_start)).empty();  // (#78)
        bool zhuyin_words = learn_sent_zhuyin_words(tok_start);  // (#104)
        zhuyin_words = forget_sent_zhuyin_words(tok_start) || zhuyin_words;
        if (zhuyin_words || touched) user.save();
    }
    touch_corrections(tok_start);
    learn_corrections(tok_start);  // (what is sent of them, while the marks are where they were)
    learn_marks(tok_start);  // (標點記憶, #83)
    ja_learn(tok_start);  // (中日混打's phrases, plan 6)
    learn_fragments(tok_start);  // (#80: for Tab)
    for (auto* set : {&forced_, &chinese_, &breaks_, &exact_, &literal_, &caps_}) {
        std::set<int> kept;
        for (int x : *set)
            if (x >= tok_start) kept.insert(x - tok_start);
        *set = kept;
    }
    {  // (#98, findings #404)
        std::map<std::pair<int, int>, std::pair<std::string, ustr>> held;
        for (auto& [at, kx] : context_held_)
            if (at.first >= tok_start) held[{at.first - tok_start, at.second}] = kx;
        context_held_ = std::move(held);
    }
    {
        Fixed moved_fixed;
        for (auto& [a, v] : fixed_)
            if (a >= tok_start) moved_fixed[a - tok_start] = {v.first - tok_start, v.second};
        fixed_ = std::move(moved_fixed);
        Fixed taken;
        for (auto& [a, v] : taken_)
            if (a >= tok_start) taken[a - tok_start] = {v.first - tok_start, v.second};
        taken_ = std::move(taken);
        std::map<int, std::tuple<int, ustr, ustr, std::string>> marks;  // (標點記憶, #83)
        for (auto& [a, v] : mark_from_)
            if (a >= tok_start) {
                auto w = v;
                std::get<0>(w) -= tok_start;
                marks[a - tok_start] = w;
            }
        mark_from_ = std::move(marks);
        std::map<int, int> pairs;  // (#97 findings #341)
        for (auto& [c, o] : pair_from_)
            if (o >= tok_start) pairs[c - tok_start] = o - tok_start;
        pair_from_ = std::move(pairs);
        std::map<int, std::pair<std::string, ustr>> pending;
        for (auto& [x, v] : pending_)
            if (x >= tok_start) pending[x - tok_start] = v;
        pending_ = std::move(pending);
        if (ja_) {  // (中日混打, plan 5: what stays starts after the last token sent - its picks still on)
            const Token* before = nullptr;
            for (auto& x : tokens)
                if (x.start < tok_start) before = &x;
            ja_context_ = ja_context_after(before);
            ja_sent_ = ends_japanese(before);
            ja_lm_context_ = ja_lm_after(before);
        }
        if (auto side = text_side(sent_text, ja_sent_); !side.empty()) sent_side_ = side;  // (#112)
        sent_open_ = still_open(sent_open_, sent_text);  // (#112, findings #394)
        {  // (#98: the last character sent when Chinese, as converted)
            const Token* last_sent = nullptr;
            for (auto& x : tokens)
                if (x.start < tok_start) last_sent = &x;
            sent_tail_ = 0;
            if (last_sent && last_sent->kind == Kind::Zh)
                for (auto& seg : segments_)
                    if (seg.start + seg.length == b && !seg.phrase.empty() && is_han(seg.phrase.back()))
                        sent_tail_ = seg.phrase.back();
        }
        std::map<int, std::pair<ustr, std::vector<JaPin>>> ja_pins;  // (中日混打's picks move too - findings #165)
        for (auto& [x, v] : ja_pins_)
            if (x >= tok_start) ja_pins[x - tok_start] = v;
        ja_pins_ = std::move(ja_pins);
        std::map<int, std::tuple<int, int, std::vector<JaPhrase>>> predicted;
        for (auto& [x, v] : ja_predicted_)
            if (x >= tok_start) predicted[x - tok_start] = v;
        ja_predicted_ = std::move(predicted);
    }
    context_word_.reset();
    for (auto& seg : segments_)
        if (seg.start + seg.length == b) {
            context_word_ = seg.phrase;
            break;
        }
    {  // (接續前文選字, #37)
        std::vector<ustr> phrases;
        for (auto& seg : segments_)
            if (seg.start + seg.length <= b) phrases.push_back(seg.phrase);
        ustr units = token_units(tok_start);
        sent(phrases, &units);
    }
    after_english_ = false;
    commit = composition.substr(0, upto);
    // what is sent may teach an English word (mochi, sent the second time): the rest may read
    // otherwise (mochi5p -> mochi真, a syllable more), so the picks follow their keys
    std::pair<std::vector<int>, Overrides> before{{}, overrides_};
    for (size_t k = b; k < zh.size(); ++k) before.first.push_back(zh[k]->start - tok_start);
    remember(learn);
    raw = raw.substr(tok_start);
    if (caret_) {  // (it follows what stays: after a paste, at the end of it - findings #371)
        int c = std::max(0, *caret_ - tok_start);
        if (c >= static_cast<int>(raw.size())) caret_.reset();
        else caret_ = c;
    }
    std::vector<std::pair<int, std::string>> rest;
    for (size_t k = b; k < zh.size(); ++k) rest.push_back({zh[k]->start - tok_start, zh[k]->raw});
    refresh(&rest);
    picks_back(before);
}

// ---- key entry point -------------------------------------------------------------------

bool Composer::key(std::optional<char32_t> ch, const std::string& special_key, bool caps) {
    LmAction action(lm_action_depth_);  // (the model's caches keep what this key and the one before used, #59)
    commit.clear();
    last_commit_.reset();
    if (user.reload_custom()) {
        table_.set_custom(user.custom_order);
        refresh();
    }
    if (ch) caps_lock_ = caps;  // (special keys carry no Caps Lock state)
    if (special_key == "BACK" && candidates.empty() && !fill_ && (!symbol_page || config.flag("symbols_stay_open")) &&
        repl_index < 0) {
        if (auto pr = empty_pair()) {
            // (#97, the user 2026-11-29: Backspace between a pair with nothing between takes both, right after Tab or a
            // closing key made it too - in place of findings #253 -, 符號鍵盤選完不關's keyboard open too (findings #350);
            // something between, or Del: as ever)
            int a = pr->first, b = pr->second->start + static_cast<int>(pr->second->raw.size());
            keep_picks_around(a, [&] {
                splice(a, b, "");
                if (a < static_cast<int>(raw.size())) caret_ = a;
                else caret_.reset();
            });
            render();
            return true;
        }
    }
    if (ch && *ch < 128 && !typing_over_) {
        char k = static_cast<char>(*ch);
        bool closer = k == ']' || k == '}' || k == ')' || k == '"';
        // (#97: the caret between; right after its opening bracket the pair first unless the closing bracket after the
        // caret was joined for that very opening bracket - findings #335 #341)
        if (closer && !empty_pair() && pair_close(k)) return true;  // (findings #341: not its own closing bracket)
        if (type_over(k)) return true;
        if (closer && pair_close(k)) return true;
        if (closer && romaji_before_caret()) {  // (" too, as CLOSE_KEYS: findings #334)
            // (findings #261-#265: typed as ever, then a doubled closing bracket goes)
            int at = *caret_;
            auto [starts, overrides] = picks_by_key();
            PicksState saved{starts, overrides, term_picks_, replaced_};  // (findings #268)
            struct Flag {  // (back to false however key() ends - an exception the engine catches too, findings #267)
                bool& on;
                ~Flag() { on = false; }
            } flag{typing_over_ = true};
            bool done = key(ch, special_key, caps);
            flag.on = false;
            drop_doubled_closer(at, saved);
            auto_commit();  // (held while it went in: only if it stayed and the text is too long, #272)
            return done;
        }
    }
    // (#86: with a box open Ctrl+Backspace is Backspace)
    const std::string special = special_key == "CTRL_BACK" && (fill_ || symbol_page || !candidates.empty() || repl_index >= 0)
                                    ? std::string("BACK") : special_key;
    if (fill_) return key_fill(ch, special);
    if (symbol_page) return key_symbols(ch, special);
    if (!candidates.empty()) return key_candidates(ch, special);
    if (repl_index >= 0) return key_bar(ch, special);
    if (!special.empty()) return key_special(special);
    if (!ch || *ch < ' ' || *ch > '~') return false;
    char c = static_cast<char>(*ch);
    if (raw.empty() && c == ' ') {
        if (config.text("space") == "full" || config.flag("full_width")) {
            commit = FULL_SPACE;
            return true;
        }
        return false;  // plain space goes straight through
    }
    if (raw.empty() && !is_alpha(c) && !is_digit(c) && !table_.has_key(c) && !symbols::is_open_key(c) &&
        PUNCT().find(c) == PUNCT().end()) {
        // nothing being typed, and a key that is neither zhuyin nor English nor has a Chinese mark (@ # $ = ~): out
        // right away, like the ASUS IME (in a sentence it stays, to go with it); one with a Chinese mark ([ ( ? ...)
        // stays in the text being typed, ↓ swaps it, an opening bracket takes Tab (#97, the user 2026-11-27)
        // (no key with a Chinese mark reaches here since #97: findings #257)
        ustr base = lit_base(ustr(1, *ch), std::string(1, c));
        bool japanese = japanese_side();
        ustr text = japanese ? base : remembered(base);  // (findings #186)
        commit = config.flag("full_width") ? to_full_width(text) : text;
        touch_mark(base, text);  // (標點記憶 used, #83 / #78)
        context_word_.reset();
        ja_context_ = -1;
        ja_sent_ = japanese;  // (findings #189)
        if (auto side = text_side(text, japanese); !side.empty()) sent_side_ = side;  // (#112)
        sent_open_ = still_open(sent_open_, text);  // (#112, findings #394)
        sent_tail_ = 0;  // (#98: a mark)
        ja_lm_context_.clear();
        after_english_ = false;
        return true;
    }
    if (symbols::is_open_key(c)) {
        open_symbols();  // (` opens it anywhere, `` types a `)
        return true;
    }
    bool upper = caps && is_alpha(c);
    if (upper) c = static_cast<char>(c >= 'a' ? c - 32 : c + 32);
    if (!caret_) {
        if (upper) caps_.insert(static_cast<int>(raw.size()));
        raw.push_back(c);
    } else {  // typed in the middle: in at the caret
        int at = *caret_;
        // before a Chinese character: it stays that character, the keys typed don't join
        // its keys (你 typed before 頁 of 頁面 is 你頁面, not 涅以面), like the ASUS IME
        bool before_zh = false;
        for (auto& t : tokens)
            if (t.start == at && (t.kind == Kind::Zh || t.kind == Kind::Fix) && !auto_zhuyin_.count(t.start))
                before_zh = true;  // (not a 注音文 read from memory: findings #331)
        splice(at, at, std::string(1, c));
        if (before_zh) chinese_.insert(at + 1);
        if (upper) caps_.insert(at);
        if (at + 1 < static_cast<int>(raw.size())) caret_ = at + 1;
        else caret_.reset();
    }
    refresh();
    auto_commit();
    return true;
}

bool Composer::paste(const ustr& pasted) {
    // Ctrl+V while typing (#107, the user 2026-11-29): the clipboard's text at the caret, each character a cell of its
    // own shown as it is - a NAME_MARK_KEY fixed to it, as a symbol of the symbol keyboard (join_symbol). One line of up
    // to PASTE_MAX characters stays (past MAX_RAW keys the oldest part goes out, at a token's start, never inside a
    // phrase); several lines or more: what is before the caret goes out with it (all of it, as Enter, when the caret is
    // at the end), what is after stays. False with nothing typed (engine/composer.py)
    LmAction action(lm_action_depth_);  // (an action of its own for the model's caches, as a key's - findings #508, #59)
    if (pasted.empty() || raw.empty()) return false;
    // (a line break one character, \n: the clipboard's \r\n went out as two line breaks in a program through the IMM32
    // layer, and in a TSF one the text kept one, the caret placed a character off - e2e 2026-12-02, #107)
    ustr text;
    text.reserve(pasted.size());
    for (size_t k = 0; k < pasted.size(); ++k) {
        if (pasted[k] == U'\r') {
            text += U'\n';
            if (k + 1 < pasted.size() && pasted[k + 1] == U'\n') ++k;
        } else {
            text += pasted[k];
        }
    }
    commit.clear();
    last_commit_.reset();
    ready_for_key(false);
    const int at = caret_ ? *caret_ : static_cast<int>(raw.size());
    const bool sent = text.find(U'\n') != ustr::npos || text.size() > PASTE_MAX;
    // (sent at once: one cell for it all - findings #372; each cell marked "paste": 標點記憶 leaves it, and nothing
    // pasted is learned as English - findings #370)
    std::vector<ustr> cells;
    if (sent) cells.push_back(text);
    else
        for (char32_t ch : text) cells.push_back(ustr(1, ch));
    const int n = static_cast<int>(cells.size());
    keep_picks_around(at, [&] {
        splice(at, at, std::string(static_cast<size_t>(n), NAME_MARK_KEY));
        for (int i = 0; i < n; ++i) {
            fixed_[at + i] = {at + i + 1, cells[static_cast<size_t>(i)]};
            mark_from_[at + i] = {at + i + 1, cells[static_cast<size_t>(i)], cells[static_cast<size_t>(i)], "paste"};
        }
        if (caret_) {
            if (at + n < static_cast<int>(raw.size())) caret_ = at + n;
            else caret_.reset();
        }
    });
    const int end = at + n;
    if (sent) {
        if (end >= static_cast<int>(raw.size())) do_commit();
        else commit_until(end);
    } else if (raw.size() > MAX_RAW) {
        // (the oldest part, as a long sentence's: the first token's start leaving at most MAX_RAW keys - a syllable only
        // where a phrase starts)
        std::vector<int> zh_starts;
        for (auto& t : tokens)
            if (t.kind == Kind::Zh) zh_starts.push_back(t.start);
        std::set<int> firsts;
        for (auto& seg : segments_)
            if (seg.start >= 0 && seg.start < static_cast<int>(zh_starts.size())) firsts.insert(zh_starts[seg.start]);
        for (auto& t : tokens)
            if (t.start > 0 && (t.kind != Kind::Zh || firsts.count(t.start)) &&
                static_cast<int>(raw.size()) - t.start <= static_cast<int>(MAX_RAW)) {
                commit_until(t.start);
                break;
            }
    }
    return true;
}

bool Composer::type_full_punct(char32_t ch) {
    LmAction action(lm_action_depth_);
    if (ch >= 128) return false;
    char k = static_cast<char>(ch);
    auto a = PUNCT_KEYS().find(k);
    ustr sym = a != PUNCT_KEYS().end() ? a->second : ustr();
    if (sym.empty())
        if (auto b = PUNCT().find(k); b != PUNCT().end()) sym = b->second;
    if (sym.empty()) return false;
    // (#97 findings #255; right after its opening bracket the pair first - findings #335 #341)
    bool pair_first = false;
    if (!raw.empty() && !empty_pair())
        if (auto cb = closing_bracket(); cb && (*cb == sym || *cb == remembered(sym))) pair_first = true;
    if (!pair_first && type_over(k, true)) return true;
    // (#49: the symbol keyboard stays as it is; with nothing typed the mark stays in the text being typed, #97, the
    // user 2026-11-27 「改成留在組字區」 - 2026-11-17 it went out right away)
    type_symbol(sym, config.flag("symbols_stay_open"), true, true);
    return true;
}

bool Composer::type_literal(char32_t ch) {
    // a key that is always itself, e.g. from the numpad: joins the text being typed
    LmAction action(lm_action_depth_);
    commit.clear();
    last_commit_.reset();
    if (fill_) return key_fill(ch, "");  // (快速填入: a numpad digit narrows it like any other)
    if (symbol_page && !config.flag("symbols_stay_open")) close_symbols();  // (#49: only Esc / x close it then)
    symbol_fresh_ = false;  // (kept open: no longer new)
    ready_for_key();
    if (!caret_) {
        literal_.insert(static_cast<int>(raw.size()));
        raw.push_back(static_cast<char>(ch));
    } else {  // typed in the middle: in at the caret, like any other key
        bool before_zh = false;
        for (auto& t : tokens)
            if (t.start == *caret_ && (t.kind == Kind::Zh || t.kind == Kind::Fix) && !auto_zhuyin_.count(t.start))
                before_zh = true;  // (findings #331)
        int at = insert_key(std::string(1, static_cast<char>(ch)));
        if (before_zh) chinese_.insert(at + 1);
        literal_.insert(at);
    }
    refresh();
    return true;
}

bool Composer::shows_chinese(const Token& t) const {
    // a syllable, a romaji piece shown as kana in 中日混打, a joined symbol or literal that is a CJK character or kana -
    // not a mark (、 。 are no characters), letters, digits (engine/composer.py _shows_chinese)
    if (t.kind == Kind::Zh || is_romaji(t)) return true;
    if (t.kind != Kind::Fix && t.kind != Kind::Lit) return false;
    for (char32_t c : t.value)
        if ((c >= 0x3041 && c <= 0x30FF) || (c >= 0x3400 && c <= 0x9FFF) || (c >= 0xF900 && c <= 0xFAFF)) return true;
    return false;
}

void Composer::ctrl_back() {
    // Ctrl+Backspace (#86, a user's request; the user's boundaries 2026-11-26): the run of tokens before the caret that
    // show no Chinese - English, digits, marks, spaces, unfinished zhuyin, symbols - goes, back to the Chinese (or the
    // start); the text after the caret stays. A Chinese character (or kana) right before the caret: as Backspace. The
    // picks after the cut stay, following their keys (keep_picks_around: no syllable in the run). (engine/composer.py _ctrl_back)
    int end = caret_ ? *caret_ : static_cast<int>(raw.size());
    int p = end;
    std::vector<const Token*> before;
    for (auto& t : tokens)
        if (t.start < end) before.push_back(&t);
    std::sort(before.begin(), before.end(), [](const Token* a, const Token* b) { return a->start > b->start; });
    for (const Token* t : before) {
        if (shows_chinese(*t)) break;
        p = t->start;
    }
    if (p == end) {
        key_special("BACK");
        return;
    }
    bool had_caret = caret_.has_value();
    auto take = [&] {
        splice(p, end, "");
        if (had_caret && p < static_cast<int>(raw.size())) caret_ = p;
        else caret_.reset();
    };
    // (no syllable in the run: the picks after it stay, following their keys - as Backspace on a joined mark; splice
    // alone dropped them, findings #206)
    keep_picks_around(p, take);
}

bool Composer::key_special(const std::string& special) {
    if (raw.empty()) return false;
    if (special == "TAB" || special == "STAB") {
        if (!suggestions.empty() && special == "TAB") take_suggestion();
        return true;
    }
    std::vector<int> st = stops();
    int here = static_cast<int>(st.size());
    if (caret_)
        here = static_cast<int>(std::find(st.begin(), st.end(), *caret_) - st.begin());
    if (special == "ENTER") {
        do_commit();
    } else if (special == "ESC") {
        clear_input();
    } else if (special == "CTRL_BACK") {
        ctrl_back();
    } else if ((special == "BACK" || special == "DEL") && caret_) {
        // in the middle: the key (or Chinese character) before / after the caret
        int at = special == "DEL" ? *caret_ : *caret_ - 1;
        const Token* tok = nullptr;
        if (at >= 0)
            for (auto& t : tokens)
                if (t.start <= at && at < t.start + static_cast<int>(t.raw.size())) {
                    tok = &t;
                    break;
                }
        if (tok) {
            bool whole = tok->kind == Kind::Zh || tok->kind == Kind::Fix;
            int p = whole ? tok->start : at;
            int q = whole ? tok->start + static_cast<int>(tok->raw.size()) : at + 1;
            bool mark = tok->kind == Kind::Fix && tok->raw == std::string(1, NAME_MARK_KEY);  // (#52, or a name's ·)
            auto take = [&] {
                splice(p, q, "");
                if (p < static_cast<int>(raw.size())) caret_ = p;
                else caret_.reset();
            };
            if (mark) {
                keep_picks_around(p, take);
            } else {
                take();
                refresh();
            }
        }
    } else if (special == "BACK") {
        const Token* last = tokens.empty() ? nullptr : &tokens.back();
        if (last && (last->kind == Kind::Zh || last->kind == Kind::Fix))
            raw = raw.substr(0, raw.size() - std::min(raw.size(), last->raw.size()));
        else raw.pop_back();
        int len = static_cast<int>(raw.size());
        for (auto* set : {&forced_, &chinese_, &breaks_, &exact_, &literal_, &caps_}) {
            std::set<int> kept;
            for (int x : *set)
                if (x < len) kept.insert(x);
            *set = kept;
        }
        caret_.reset();
        refresh();
    } else if (special == "LEFT") {
        if (!st.empty()) caret_ = st[std::max(0, here - 1)];
        render();
    } else if (special == "RIGHT") {
        if (!caret_ && !suggestions.empty()) {
            take_suggestion();  // at the end, → takes the hint like Tab
            return true;
        }
        if (here + 1 >= static_cast<int>(st.size())) caret_.reset();
        else caret_ = st[here + 1];
        render();
    } else if (special == "HOME") {
        if (st.empty()) caret_.reset();
        else caret_ = st[0];
        render();
    } else if (special == "END") {
        caret_.reset();
        render();
    } else if (special == "UP" && !replacements.empty()) {
        repl_index = 0;
        bar_from_end_ = false;
    } else if (special == "UP" && !caret_ && bar_at_last()) {
        repl_index = 0;
        bar_from_end_ = true;
    } else if (special == "DOWN" || special == "UP") {
        if (open_candidates()) {
            replacements.clear();
            repl_actions_.clear();
            repl_index = -1;
        }
    }
    return true;
}

int Composer::page_size() const { return static_cast<int>(cand_keys(config).size()); }
std::string Composer::cand_labels() const { return cand_keys(config); }
int Composer::per_line() const { return cand_per_line(config); }

bool Composer::key_candidates(std::optional<char32_t> ch, const std::string& special) {
    int size = page_size();
    int page = cand_index / size * size;
    int count = static_cast<int>(candidates.size());
    if (ch && *ch != U' ') {
        // a candidate key picks its place on the page, a letter whatever its case (Caps Lock, Shift: ; as :);
        // other keys do nothing (see engine/composer.py _key_candidates)
        char32_t c = *ch == U':' ? U';' : (*ch >= U'A' && *ch <= U'Z') ? *ch - U'A' + U'a' : *ch;
        std::string keys = cand_labels();
        size_t k = c < 0x80 ? keys.find(static_cast<char>(c)) : std::string::npos;
        if (k != std::string::npos) {
            int i = page + static_cast<int>(k);
            if (i < count) pick(i);
            if (candidates.empty()) {
                cand_expanded = false;
                cand_first = 0;
            }
            return true;
        }
    }
    std::string layout = cand_layout(config);
    bool arrow = special == "UP" || special == "DOWN" || special == "LEFT" || special == "RIGHT";
    if (special == "ESC" && cand_expanded) {
        // (#68: Esc takes back the last box opened - the spread-out list: back to the list as it was)
        cand_expanded = false;
        cand_first = 0;
        cand_index = cand_index_before_grid_;
    } else if (special == "ESC") close_candidates();
    else if (special == "ENTER") pick(cand_index);
    else if (ch && *ch == ' ') {
        // (#68: Space picks nothing, the user 2026-11-24)
    } else if (cand_expanded) key_grid(special);
    else if (layout == "grid" && arrow) key_cand_grid(special);
    else if (special == "RIGHT" && count > size && layout == "column") {
        cand_expanded = true;  // (like the Windows 注音; one row keeps → for the next one)
        cand_first = cand_index / size;
        cand_index_before_grid_ = cand_index;
    } else if (special == "DOWN" || special == "RIGHT") cand_index = std::min(cand_index + 1, count - 1);
    else if (special == "UP" || special == "LEFT") cand_index = std::max(cand_index - 1, 0);
    else if (special == "PGDN") cand_index = std::min(page + size, count - 1);
    else if (special == "PGUP") cand_index = std::max(page - size, 0);
    if (candidates.empty()) {  // (picked: the list is gone, however it went)
        cand_expanded = false;
        cand_first = 0;
    }
    return true;
}

void Composer::key_cand_grid(const std::string& special) {
    // arrow keys in the list laid out as a grid (see engine/composer.py _key_cand_grid)
    int n = static_cast<int>(candidates.size()), i = cand_index, size = page_size(), cols = per_line();
    int start = i / size * size, pos = i - start, length = std::min(size, n - start);
    if (special == "RIGHT") i = std::min(i + 1, n - 1);
    else if (special == "LEFT") i = std::max(i - 1, 0);
    else if (special == "DOWN") {
        if (pos + cols < length) i += cols;
        else if (pos / cols < (length - 1) / cols) i = start + length - 1;
        else if (start + size < n) i = start + size + std::min(pos % cols, std::min(size, n - start - size) - 1);
    } else if (special == "UP") {
        if (pos >= cols) i -= cols;
        else if (start > 0) i = start - size + std::min((size - 1) / cols * cols + pos % cols, size - 1);
    }
    cand_index = i;
}

bool Composer::may_be_zhuyin_text(int start, std::string_view keys) const {
    // short, and no word (ok, lol, the, an English word learned or in 個人詞庫) nor typed in
    // capitals (OK, USB): those are English. One key over and over is 注音文 even if it is a
    // word too (cc: ㄏㄏ, dd: ㄎㄎ)
    if (keys.size() > BAR_ZHUYIN_KEYS) return false;
    std::string low = lower(std::string(keys));
    bool word = english_.contains(low) || user.english.count(std::string(keys)) || user.sure_english().count(low);
    bool repeated = std::all_of(low.begin(), low.end(), [&](char c) { return c == low[0]; });
    if (word && !repeated) return false;
    for (size_t k = 0; k < keys.size(); ++k)
        if (contains(caps_, start + static_cast<int>(k))) return false;
    return true;
}

bool Composer::known_zhuyin_text(const ustr& sym) const {
    return user.custom_zhuyin.count(sym) || user.phrase_count(ZHUYIN_TEXT + sym, sym) >= 1;
}

void Composer::learn_zhuyin_text(const ustr& text) {
    if (!is_zhuyin_text(text)) return;
    user.learn_phrase(ZHUYIN_TEXT + text, text);
    user.save();
}

ustr Composer::zhuyin_word_key(const ustr& reading, const ustr& sym) {
    // see engine/composer.py _zhuyin_word_key (#104)
    return reading + U"-" + ZHUYIN_TEXT + sym;
}

ustr Composer::one_digit_sym(const Token& t) const {
    std::string keys = rstrip(t.raw);
    if ((t.kind != Kind::En && t.kind != Kind::Partial) || keys.size() != 1 || keys[0] < '0' || keys[0] > '9')
        return U"";
    return key_sym(keys);
}

ustr Composer::key_sym(const std::string& keys) const {
    // see engine/composer.py _key_sym (#104)
    if (keys.size() != 1) return U"";
    ustr sym = table_.bare(keys);
    return sym.size() == 1 && is_zhuyin_text(sym) ? sym : U"";
}

bool Composer::zhuyin_word_learned(const ustr& reading, const ustr& sym) const {
    // see engine/composer.py _zhuyin_word_learned, COMMON_ZHUYIN_TEXT (#104, the user 2026-11-29)
    static const ustr common = U"ㄚㄉㄅㄞㄢㄟㄇㄌㄋㄍㄛㄏㄎㄝ";
    const double need = sym.size() == 1 && common.find(sym[0]) != ustr::npos ? 1 : 3;  // (RARE_ZHUYIN_PICKS)
    ustr key = zhuyin_word_key(reading, sym);
    const auto* bucket = user.phrases.find(key);
    if (!bucket) return false;
    for (auto& [p, n] : *bucket)
        if (user.phrase_count(key, p) >= need) return true;
    return false;
}

void Composer::zhuyin_words() {
    // see engine/composer.py _zhuyin_words (#104, GitHub Issue #16): one key with a space after it only
    auto_zhuyin_.clear();
    custom_pins_.clear();
    if (user.phrases.empty() && user.custom_zhuyin_words.empty()) return;
    std::vector<Token> out;  // (tokens read in place and out moved back: every refresh comes here - #106)
    out.reserve(tokens.size());
    for (size_t k = 0; k < tokens.size(); ++k) {
        const Token& t = tokens[k];
        const Token* nxt = k + 1 < tokens.size() ? &tokens[k + 1] : nullptr;
        ustr sym, han;
        std::string r, kind;
        bool read = !forced_.count(t.start) && !literal_.count(t.start) && !chinese_.count(t.start) &&
                    zhuyin_word_read(out, t, nxt, sym, r, kind, han);
        if (read) {
            if (!han.empty()) {  // (#104 findings #332: 個人詞庫's characters as written - pin_kept, once readings are known)
                std::vector<ustr> zh;
                for (auto& x : out)
                    if (x.kind == Kind::Zh) zh.push_back(x.value);
                int n = static_cast<int>(han.size());
                custom_pins_.push_back({static_cast<int>(zh.size()) - n,
                                        std::vector<ustr>(zh.end() - n, zh.end()), han});
            }
            ustr back, def;  // (syllable: what its keys read as - zhuyin_word_back tries it out)
            std::string how;
            if (kind != "syllable") back = t.kind == Kind::Lit ? lit_shown(t) : as_typed(t.start, rstrip(t.raw));
            if (kind != "syllable" && t.kind == Kind::Lit) {
                def = lit_base(t.value, t.raw, -1, &t);
                how = japanese_mark(t) ? "ja" : "mem";
            }
            auto_zhuyin_[t.start] = {out.back().value, sym, back, how, def};
            Token f;
            f.kind = Kind::Fix;
            f.raw = r;
            f.value = sym;
            f.start = t.start;
            out.push_back(f);
            if (r != t.raw) ++k;  // (the space after it, gone with it)
        } else {
            out.push_back(t);
        }
    }
    tokens = std::move(out);
}

bool Composer::zhuyin_word_read(const std::vector<Token>& before, const Token& t, const Token* nxt, ustr& sym,
                                std::string& r, std::string& kind, ustr& han) const {
    // see engine/composer.py _zhuyin_word_read (#104)
    std::string keys = rstrip(t.raw);
    if (before.empty() || before.back().kind != Kind::Zh || keys.empty()) return false;
    for (size_t k = 0; k < keys.size(); ++k)
        if (caps_.count(t.start + static_cast<int>(k))) return false;  // (Caps Lock: capitals, English - findings #333)
    sym = keys.size() == 1 ? key_sym(keys) : keys_zhuyin_text(keys);
    if (sym.empty()) return false;
    bool spaced = nxt && nxt->kind == Kind::Lit && nxt->raw == " ";
    unsigned char c = static_cast<unsigned char>(keys[0]);
    std::string typed = keys.size() > 1 ? "keys" : std::isdigit(c) ? "digit" : std::isalpha(c) ? "letter" : "punct";
    kind.clear();
    r = t.raw;
    if (t.kind == Kind::En && t.raw == keys + " ") {
        kind = typed;
    } else if (t.kind == Kind::En && t.raw == keys && spaced) {
        kind = typed;
        r = keys + " ";
    } else if (t.kind == Kind::Zh && t.raw == keys + " " && t.value == sym) {
        kind = "syllable";
    } else if (t.kind == Kind::Lit && t.raw == keys && spaced) {
        kind = "punct";
        r = keys + " ";
    }
    if (kind.empty()) return false;
    han = custom_zhuyin_word(before, sym);
    if (han.empty() && !(keys.size() == 1 && zhuyin_word_learned(before.back().value, sym))) return false;
    return zhuyin_word_model_ok(before, before.back().value, sym, keys, kind);
}

ustr Composer::keys_zhuyin_text(const std::string& keys) const {
    // see engine/composer.py _keys_zhuyin_text (#104)
    if (keys.size() < 2 || keys.size() > 4) return U"";
    ustr sym = table_.bare(keys);
    if (sym.size() != keys.size()) return U"";
    for (char32_t ch : sym)
        if (ch < U'ㄅ' || ch > U'ㄩ') return U"";
    return sym;
}

ustr Composer::custom_zhuyin_word(const std::vector<Token>& before, const ustr& sym) const {
    // see engine/composer.py _custom_zhuyin_word (#104, the user 2026-11-29: 很好ㄉ after 很好 only)
    auto it = user.custom_zhuyin_words.find(sym);
    if (it == user.custom_zhuyin_words.end()) return U"";
    for (auto& [syllables, han] : it->second) {
        if (syllables.size() > before.size()) continue;
        bool same = true;
        for (size_t k = 0; k < syllables.size() && same; ++k) {
            const Token& x = before[before.size() - syllables.size() + k];
            same = x.kind == Kind::Zh && x.value == syllables[k];
        }
        if (same) return han;
    }
    return U"";
}

bool Composer::zhuyin_word_model_ok(const std::vector<Token>& before, const ustr& reading, const ustr& sym,
                                    const std::string& keys, const std::string& kind) const {
    // see engine/composer.py _zhuyin_word_model_ok (#104 模型把關, the user 2026-11-29: margin 0)
    static const std::map<ustr, ustr> stands = {
        {U"ㄉ", U"的得地"}, {U"ㄚ", U"啊阿"}, {U"ㄅ", U"不吧"}, {U"ㄞ", U"唉愛"}, {U"ㄢ", U"安"}, {U"ㄓ", U"之知"},
        {U"ㄟ", U"欸誒"}, {U"ㄇ", U"嗎嘛"}, {U"ㄌ", U"了啦"}, {U"ㄋ", U"呢你"}, {U"ㄍ", U"個"}, {U"ㄛ", U"哦喔"},
        {U"ㄏ", U"呵哈"}, {U"ㄎ", U"科可"}, {U"ㄝ", U"也耶"}};
    static const std::map<std::string, ustr> numerals = {{"2", U"二兩"}, {"8", U"八"}, {"1", U"一"},
                                                          {"9", U"九"}, {"0", U"零"}, {"5", U"五"}};
    const size_t most = 10;  // (ZHUYIN_GATE_CHARS)
    const LmScorer* m = lm();
    auto st = stands.find(sym);
    if (!m || st == stands.end() || (kind != "digit" && kind != "letter")) return true;
    bool english = knows_english();
    if (kind == "letter" && !english) return true;
    auto shown = [&](const Token& t) -> char32_t {
        if (t.kind != Kind::Zh) return 0;
        auto it = plain_by_start_.find(t.start);
        return it != plain_by_start_.end() && it->second.size() == 1 && is_han(it->second[0]) ? it->second[0] : 0;
    };
    ustr left;
    for (auto it = before.rbegin(); it != before.rend() && left.size() < most; ++it) {
        char32_t ch = shown(*it);
        if (!ch) break;
        left.insert(left.begin(), ch);
    }
    if (left.empty()) {
        ustr key = zhuyin_word_key(reading, sym);
        if (const auto* bucket = user.phrases.find(key))
            for (auto& [p, n] : *bucket)
                if (user.phrase_count(key, p) >= 1 && p.size() > sym.size()) {
                    left = p.substr(0, p.size() - sym.size());
                    break;
                }
    }
    if (left.empty()) left = custom_zhuyin_word(before, sym);
    int64_t as_sym = INT64_MIN;
    for (char32_t ch : st->second) as_sym = std::max(as_sym, m->units_logp(left + ustr(1, ch)));
    int64_t as_typed_ = INT64_MIN;
    if (english) {
        as_typed_ = m->units_logp(left + ustr(1, EN_MARK));
    } else if (auto nu = numerals.find(keys); nu != numerals.end()) {
        for (char32_t ch : nu->second) as_typed_ = std::max(as_typed_, m->units_logp(left + ustr(1, ch)));
    }
    return as_sym >= as_typed_;
}

bool Composer::learn_zhuyin_word(int start, const ustr& sym, bool save) {
    // see engine/composer.py _learn_zhuyin_word (#104; findings #318 #319)
    ustr key, phrase;
    if (!zhuyin_word_to_learn(start, sym, key, phrase)) return false;
    user.learn_phrase(key, phrase);
    if (save) user.save();
    return true;
}

bool Composer::zhuyin_word_to_learn(int start, const ustr& sym, ustr& key, ustr& phrase) const {
    // see engine/composer.py _zhuyin_word_to_learn (#104)
    if (start < 0 || start >= static_cast<int>(raw.size())) return false;
    std::string keys = raw.substr(static_cast<size_t>(start), 1);
    if (literal_.count(start) || key_sym(keys) != sym) return false;
    const Token* tok = nullptr;
    const Token* prev = nullptr;
    for (auto& t : tokens) {
        if (t.start == start && !tok) tok = &t;
        if (t.kind == Kind::Zh && t.start + static_cast<int>(t.raw.size()) == start && !prev) prev = &t;
    }
    if (!tok || rstrip(tok->raw) != keys || !prev) return false;
    auto ch = plain_by_start_.find(prev->start);
    if (ch == plain_by_start_.end() || ch->second.size() != 1 || !is_han(ch->second[0])) return false;
    key = zhuyin_word_key(prev->value, sym);
    phrase = ch->second + sym;
    return true;
}

bool Composer::learn_sent_zhuyin_words(int upto) {
    // see engine/composer.py _learn_sent_zhuyin_words (#104; findings #317 #324 #326)
    bool learned = false;
    auto zp = zhuyin_punct(table_);
    for (size_t k = 1; k < tokens.size(); ++k) {
        const Token& t = tokens[k];
        const Token& prev = tokens[k - 1];
        if (t.start >= upto) break;
        if (prev.kind != Kind::Zh || auto_zhuyin_.count(t.start)) continue;
        if ((t.kind == Kind::Fix && fixed_.count(t.start)) ||
            (t.kind == Kind::Partial && config.text("preview") == "zhuyin" &&
             !(t.raw.size() == 1 && zp.count(t.raw[0])))) {
            ustr value = t.value;  // (a copy: learning does not touch the tokens, but read it before)
            learned = learn_zhuyin_word(t.start, value, false) || learned;
        }
    }
    return learned;
}

bool Composer::forget_sent_zhuyin_words(int upto) {
    // see engine/composer.py _forget_sent_zhuyin_words (#104; findings #327)
    bool forgot = false;
    for (size_t k = 1; k < tokens.size(); ++k) {
        Token t = tokens[k];
        if (t.start >= upto) break;
        if (literal_.count(t.start) || (!forced_.count(t.start) && !chinese_.count(t.start))) continue;
        // (a mark picked back shows as it was shown: read as that mark - findings #428; only that one: a mark with a
        // character typed before it is marked Chinese, #430)
        if (t.kind == Kind::Fix && forced_.count(t.start)) t.kind = Kind::Lit;
        std::vector<Token> before(tokens.begin(), tokens.begin() + static_cast<std::ptrdiff_t>(k));
        ustr sym, han;
        std::string r, kind;
        if (!zhuyin_word_read(before, t, k + 1 < tokens.size() ? &tokens[k + 1] : nullptr, sym, r, kind, han)) continue;
        ustr key = zhuyin_word_key(tokens[k - 1].value, sym);
        std::vector<ustr> picked;
        if (const auto* bucket = user.phrases.find(key))
            for (auto& [p, n] : *bucket) picked.push_back(p);
        for (auto& p : picked) {
            user.forget_phrase(key, p);
            forgot = true;
        }
    }
    return forgot;
}

ustr Composer::space_after_digit() const {
    // see engine/composer.py _space_after_digit (#104)
    if (tokens.size() < 2) return U"";
    const Token& last = tokens.back();
    const Token& prev = tokens[tokens.size() - 2];
    if (last.kind != Kind::Lit || last.raw != " " || prev.kind != Kind::En) return U"";
    return one_digit_sym(prev);
}

std::optional<Composer::Action> Composer::digit_zhuyin_alone() const {
    // see engine/composer.py _digit_zhuyin_alone (#104)
    if (caret_ || tokens.empty()) return std::nullopt;
    for (auto& t : tokens)
        if (t.kind == Kind::Zh) return std::nullopt;
    Action a;
    a.type = "bare";
    if (ustr sym = space_after_digit(); !sym.empty()) {
        a.start = tokens[tokens.size() - 2].start;
        a.text = sym;
        return a;
    }
    const Token& last = tokens.back();
    ustr sym = one_digit_sym(last);
    if (!sym.empty() && last.kind == Kind::En && known_zhuyin_text(sym)) {
        a.start = last.start;
        a.text = sym;
        return a;
    }
    return std::nullopt;
}

void Composer::key_grid(const std::string& special) {
    // ↑ ↓ down the columns (on into the next), ← → the same row in the next column (← in the
    // first: back to the list), PgDn / PgUp a screen of columns
    int n = static_cast<int>(candidates.size()), i = cand_index;
    if (special == "DOWN") i = std::min(i + 1, n - 1);
    else if (special == "UP") i = std::max(i - 1, 0);
    else if (special == "RIGHT") i = i / page_size() < (n - 1) / page_size() ? std::min(i + page_size(), n - 1) : i;
    else if (special == "LEFT") {
        if (i < page_size()) {
            cand_expanded = false;
            cand_first = 0;
            return;
        }
        i -= page_size();
    } else if (special == "PGDN") i = std::min(i + page_size() * GRID_COLUMNS, n - 1);
    else if (special == "PGUP") i = std::max(i - page_size() * GRID_COLUMNS, 0);
    cand_index = i;
    int col = i / page_size();
    if (col < cand_first) cand_first = col;
    else if (col >= cand_first + GRID_COLUMNS) cand_first = col - GRID_COLUMNS + 1;
}

std::pair<std::vector<ustr>, int> Composer::grid_candidates() const {
    int start = cand_first * page_size();
    std::vector<ustr> out;
    for (int i = start; i < start + page_size() * GRID_COLUMNS && i < static_cast<int>(candidates.size()); ++i)
        out.push_back(candidates[i]);
    return {out, cand_index - start};
}

std::pair<std::vector<ustr>, int> Composer::page_candidates() const {
    int page = cand_index / page_size() * page_size();
    std::vector<ustr> out;
    for (int i = page; i < page + page_size() && i < static_cast<int>(candidates.size()); ++i) out.push_back(candidates[i]);
    return {out, cand_index - page};
}

}  // namespace sz
