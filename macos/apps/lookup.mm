// 兩儀輸入法 — 框選查詢 on macOS: select some text in a text field, tap Control twice (the input method opens this
// app with what is selected), and a small window shows its zhuyin, reads it aloud, and can add it to the 個人詞庫
// (dictionary.json) as a word or as a shortcut's text. A port of upstream's installer/src/Lookup.cs: the same
// window, sizes and messages. The input method reads the selection from the text field itself (InputMethodKit),
// never through the clipboard, so whatever the user copied stays where it is.
//
//   DualityIMELookup --text 華碩            look up this text (what the input method passes)
//   DualityIMELookup --print 華碩           print the zhuyin and exit (testing)
//   DualityIMELookup --add-word 華碩, --add-shortcut addr 台北市, --add-ja-word 今日 きょう
//                                          add to the 個人詞庫 (日文's: ja_dictionary.json) and print what happened (testing)
//   DualityIMELookup --ja 今日              its Japanese, as the window works it out, printed as JSON (testing)
// 日文 (#36 plan 7, only with 日文輸入 on): the Japanese readings and the romaji that types them, the Japanese voice, and
// 加入自訂詞彙（日文） - Lookup.cs's own reading of data/ja_dict.bin and ja_conn.bin.
//   --data <folder>: another user folder (tests); --snapshot <file.png>: the window drawn into it, then quit (tests)
#import <AVFoundation/AVFoundation.h>
#import <Cocoa/Cocoa.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "userdata.h"

using namespace dime;

namespace {

int print(NSString* s) {
    std::printf("%s\n", s.UTF8String);
    return 0;
}

NSString* arg_after(NSArray<NSString*>* args, NSString* name, NSUInteger skip = 0) {
    NSUInteger at = [args indexOfObject:name];
    return at != NSNotFound && at + 1 + skip < args.count ? args[at + 1 + skip] : nil;
}

bool dark_mode() {
    NSAppearanceName n = [NSApp.effectiveAppearance bestMatchFromAppearancesWithNames:@[
        NSAppearanceNameAqua, NSAppearanceNameDarkAqua
    ]];
    return [n isEqualToString:NSAppearanceNameDarkAqua];
}

NSColor* rgb(int r, int g, int b) { return [NSColor colorWithSRGBRed:r / 255.0 green:g / 255.0 blue:b / 255.0 alpha:1]; }

bool is_english(NSString* s) {  // (letters in it, nothing beyond ASCII)
    return all_of(s, [](unichar c) { return c < 128; }) &&
           [s rangeOfCharacterFromSet:NSCharacterSet.letterCharacterSet].location != NSNotFound;
}

// ---- 日文 (#36 plan 7): only with 日文輸入 on (Lookup.cs) --------------------------------------------------------------
bool japanese_on() {
    id v = read_object(data_file(@"config.json"))[@"ja_enabled"];
    return [v isKindOfClass:NSNumber.class] && [v boolValue];
}

NSString* ja_data_file(NSString* name) {
    NSString* p = [ime_data_dir() stringByAppendingPathComponent:name];
    return [NSFileManager.defaultManager fileExistsAtPath:p] ? p : nil;
}

bool is_kana(unichar c) { return (c >= 0x3041 && c <= 0x3096) || (c >= 0x30A1 && c <= 0x30F6) || c == 0x30FC; }

// kana that make a selection Japanese: more than a lone の or ノ - Chinese written 好吃の店 has one (findings #220)
bool japanese_kana(NSString* s) {
    int kana = 0;
    bool other = false;
    for (NSUInteger i = 0; i < s.length; ++i) {
        unichar c = [s characterAtIndex:i];
        if (!is_kana(c)) continue;
        ++kana;
        other = other || (c != u'の' && c != u'ノ');
    }
    return kana >= 2 || other;
}

// a selection read as Japanese - the Japanese voice, no 注音 - when it has kana, whether a reading came or not
bool is_japanese(NSString* text, bool on) { return on && japanese_kana(text ?: @""); }

// the Chinese row (注音, 朗讀 in Chinese, 加入自訂詞彙) too: a selection with 注音 that is not Japanese, or Japanese no
// reading came for (findings #220, #229)
bool chinese_row(NSString* zhuyin_text, bool japanese, NSArray* readings) {
    return zhuyin_text.length > 0 && (!japanese || readings.count == 0);
}

NSString* hiragana(NSString* s) {
    NSMutableString* out = [NSMutableString stringWithCapacity:s.length];
    for (NSUInteger i = 0; i < s.length; ++i) {
        unichar c = [s characterAtIndex:i];
        if (c >= 0x30A1 && c <= 0x30F6) c -= 0x60;
        [out appendFormat:@"%C", c];
    }
    return out;
}

// 。、？！ー as typed (Lookup.cs RomajiPunct)
const std::map<unichar, const char*>& romaji_punct() {
    static const std::map<unichar, const char*> m = {{u'。', "."}, {u'、', ","}, {u'？', "?"}, {u'！', "!"}, {u'ー', "-"}};
    return m;
}

bool is_mark(unichar c) {  // (C#'s char.IsPunctuation, IsSymbol, IsWhiteSpace)
    return [NSCharacterSet.punctuationCharacterSet characterIsMember:c] || [NSCharacterSet.symbolCharacterSet characterIsMember:c] ||
           [NSCharacterSet.whitespaceAndNewlineCharacterSet characterIsMember:c];
}

std::u16string u16(NSString* s) {
    std::u16string out(s.length, 0);
    [s getCharacters:reinterpret_cast<unichar*>(out.data()) range:NSMakeRange(0, s.length)];
    return out;
}

NSString* ns(const std::u16string& s) {
    return [NSString stringWithCharacters:reinterpret_cast<const unichar*>(s.data()) length:s.size()];
}

// The Japanese readings of a selection (hiragana), or none: all kana - itself in hiragana; else the words of
// data/ja_dict.bin written exactly so, their readings cheapest first, at most 3 (tools/build_ja_dict.py's JD01 layout) -
// the marks around it kept (大丈夫？); else, with kana in it, the reading of the cheapest way to cut it into words: each
// word's cost and the connection costs between them (data/ja_conn.bin), a kana no word holds as itself, 。、？！ kept,
// other marks, spaces, letters and emoji left out; none when a kanji is in no word, or with digits (Lookup.cs JaReadings)
NSArray<NSString*>* ja_readings(NSString* raw, bool on) {
    NSArray* none = @[];
    NSString* text = [raw ?: @"" stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
    if (!on || !text.length) return none;
    if (all_of(text, [](unichar c) { return is_kana(c); })) return @[ hiragana(text) ];
    std::u16string t = u16(text);
    size_t a = 0, b = t.size();
    while (a < b && is_mark(t[a])) ++a;
    while (b > a && is_mark(t[b - 1])) --b;
    std::u16string core = t.substr(a, b - a);
    if (core.empty()) return none;
    std::u16string lead, trail;
    for (size_t i = 0; i < a; ++i)
        if (romaji_punct().count(t[i])) lead += t[i];
    for (size_t i = b; i < t.size(); ++i)
        if (romaji_punct().count(t[i])) trail += t[i];
    NSString* path = ja_data_file(@"ja_dict.bin");
    NSData* data = path ? [NSData dataWithContentsOfFile:path options:NSDataReadingMappedIfSafe error:nil] : nil;
    if (data.length < 16 || std::memcmp(data.bytes, "JD01", 4) != 0) return none;
    const uint8_t* d = static_cast<const uint8_t*>(data.bytes);
    size_t size = data.length;
    auto i32 = [&](size_t at) { int32_t v = 0; if (at + 4 <= size) std::memcpy(&v, d + at, 4); return v; };
    auto u16at = [&](size_t at) { uint16_t v = 0; if (at + 2 <= size) std::memcpy(&v, d + at, 2); return static_cast<int>(v); };
    auto i16at = [&](size_t at) { int16_t v = 0; if (at + 2 <= size) std::memcpy(&v, d + at, 2); return static_cast<int>(v); };
    auto units = [&](size_t at, size_t n) {
        std::u16string s(n, 0);
        if (at + 2 * n <= size) std::memcpy(s.data(), d + at, 2 * n);
        return s;
    };
    int n_read = i32(4), n_ent = i32(8), unknown = u16at(14);
    size_t roff = 16, estart = roff + 4 * static_cast<size_t>(n_read + 1), ents = estart + 4 * static_cast<size_t>(n_read + 1);
    size_t r_units_at = ents + 12 * static_cast<size_t>(n_ent);
    int r_units = i32(r_units_at);
    size_t rblob = r_units_at + 4, sraw = rblob + 2 * static_cast<size_t>(r_units) + 4;
    bool digit = false;
    for (char16_t c : t) digit = digit || [NSCharacterSet.decimalDigitCharacterSet characterIsMember:c];
    const size_t PIECE_MAX = 12, SENTENCE_MAX = 60;  // (the longest word tried at a place; a longer selection is not read)
    const int PIECE_FALLBACK = 20000;                // (a character no word holds, as engine/ja_convert.py FALLBACK_COST)
    bool piece = japanese_kana(text) && t.size() <= SENTENCE_MAX && !digit;
    // (the words a reading could be made of: every part of the selection up to PIECE_MAX long - and the word itself)
    std::set<std::u16string> parts{core};
    if (piece)
        for (size_t i = 0; i < t.size(); ++i)
            for (size_t len = 1; len <= PIECE_MAX && i + len <= t.size(); ++len) parts.insert(t.substr(i, len));
    std::set<size_t> lengths;
    for (auto& p : parts) lengths.insert(p.size());
    std::vector<std::pair<int, std::u16string>> found;  // (cost, reading) of the words written as the word itself
    struct Word {
        int lid, rid, cost;
        size_t reading;
    };
    std::map<std::u16string, std::vector<Word>> words;
    std::vector<std::u16string> reading_of;
    auto all_kana = [](const std::u16string& s) { return std::all_of(s.begin(), s.end(), [](char16_t c) { return is_kana(c); }); };
    for (int i = 0; i < n_read; ++i) {
        int e0 = i32(estart + 4 * i), e1 = i32(estart + 4 * (i + 1));
        for (int e = e0; e < e1; ++e) {
            size_t at = ents + 12 * static_cast<size_t>(e);
            size_t slen = static_cast<size_t>(u16at(at + 6));
            if (!lengths.count(slen)) continue;
            std::u16string surface = units(sraw + 2 * static_cast<size_t>(i32(at + 8)), slen);
            if (!parts.count(surface)) continue;
            int r0 = i32(roff + 4 * i), r1 = i32(roff + 4 * (i + 1));
            std::u16string reading = units(rblob + 2 * static_cast<size_t>(r0), static_cast<size_t>(r1 - r0));
            if (!all_kana(reading)) continue;
            int cost = i16at(at + 4);
            if (surface == core) found.emplace_back(cost, reading);
            reading_of.push_back(reading);
            words[surface].push_back(Word{u16at(at), u16at(at + 2), cost, reading_of.size() - 1});
        }
    }
    if (!found.empty()) {
        std::stable_sort(found.begin(), found.end(), [](auto& x, auto& y) { return x.first < y.first; });
        NSMutableArray* out = [NSMutableArray array];
        for (auto& [cost, r] : found) {
            NSString* one = ns(lead + r + trail);
            if (![out containsObject:one]) [out addObject:one];
            if (out.count == 3) break;
        }
        return out;
    }
    if (!piece) return none;
    // the connection costs (JC01: uint16 n, uint16 0, int16 cost[rid * n + lid]); none there: the words' costs alone
    NSString* cpath = ja_data_file(@"ja_conn.bin");
    NSData* conn = cpath ? [NSData dataWithContentsOfFile:cpath options:NSDataReadingMappedIfSafe error:nil] : nil;
    if (conn.length < 8 || std::memcmp(conn.bytes, "JC01", 4) != 0) conn = nil;
    int n = 0;
    if (conn) {
        uint16_t v;
        std::memcpy(&v, static_cast<const uint8_t*>(conn.bytes) + 4, 2);
        n = v;
    }
    auto link = [&](int rid, int lid) {
        if (!conn || rid >= n || lid >= n) return 0;
        size_t at = 8 + 2 * (static_cast<size_t>(rid) * n + lid);
        int16_t v = 0;
        if (at + 2 <= conn.length) std::memcpy(&v, static_cast<const uint8_t*>(conn.bytes) + at, 2);
        return static_cast<int>(v);
    };
    struct Cell {
        long long cost;
        int rid;
        int prev;  // (-1: the start)
        std::u16string reading;
    };
    std::vector<Cell> cells;
    // position -> its cells by right id, in the order first reached (Lookup.cs's Dictionary: the first of equal costs wins)
    std::vector<std::vector<std::pair<int, int>>> ends(t.size() + 1);
    auto end_of = [&](size_t at, int rid) -> int {
        for (auto& [r, c] : ends[at])
            if (r == rid) return c;
        return -1;
    };
    cells.push_back(Cell{0, 0, -1, u""});
    ends[0].push_back({0, 0});
    for (size_t i = 0; i < t.size(); ++i) {
        if (ends[i].empty()) continue;
        struct Node {
            size_t len;
            int lid, rid, cost;
            std::u16string reading;
        };
        std::vector<Node> nodes;
        for (size_t len = 1; len <= PIECE_MAX && i + len <= t.size(); ++len) {
            auto w = words.find(t.substr(i, len));
            if (w != words.end())
                for (auto& x : w->second) nodes.push_back(Node{len, x.lid, x.rid, x.cost, reading_of[x.reading]});
        }
        char16_t c = t[i];
        bool pair = CFStringIsSurrogateHighCharacter(c) && i + 1 < t.size() && CFStringIsSurrogateLowCharacter(t[i + 1]);
        if (is_kana(c)) {
            nodes.push_back(Node{1, unknown, unknown, PIECE_FALLBACK, u16(hiragana(ns(std::u16string(1, c))))});
        } else if (romaji_punct().count(c)) {
            nodes.push_back(Node{1, unknown, unknown, PIECE_FALLBACK, std::u16string(1, c)});
        } else if (pair) {  // (a kanji outside the BMP no word holds: none; an emoji left out)
            uint32_t cp = CFStringGetLongCharacterForSurrogatePair(c, t[i + 1]);
            if (cp < 0x20000 || cp > 0x3FFFF) nodes.push_back(Node{2, unknown, unknown, PIECE_FALLBACK, u""});
        } else if (!is_han(c)) {
            nodes.push_back(Node{1, unknown, unknown, PIECE_FALLBACK, u""});  // (a mark, a letter)
        }
        for (auto& node : nodes) {
            std::vector<std::pair<int, int>> here = ends[i];  // (a copy: ends[i + len] may be ends[i] for no node)
            for (auto& [r, pi] : here) {
                long long total = cells[pi].cost + link(cells[pi].rid, node.lid) + node.cost;
                size_t to = i + node.len;
                int was = end_of(to, node.rid);
                if (was < 0 || total < cells[was].cost) {
                    cells.push_back(Cell{total, node.rid, pi, node.reading});
                    int made = static_cast<int>(cells.size()) - 1;
                    if (was < 0) ends[to].push_back({node.rid, made});
                    else
                        for (auto& e : ends[to])
                            if (e.first == node.rid) e.second = made;
                }
            }
        }
    }
    int end = -1;
    long long end_cost = 0;
    for (auto& [r, ci] : ends[t.size()]) {
        long long total = cells[ci].cost + link(cells[ci].rid, 0);
        if (end < 0 || total < end_cost) {
            end = ci;
            end_cost = total;
        }
    }
    if (end < 0) return none;  // (a kanji no word holds)
    std::vector<std::u16string> pieces;
    for (int ci = end; ci >= 0 && cells[ci].prev >= 0; ci = cells[ci].prev) pieces.push_back(cells[ci].reading);
    std::u16string joined;
    for (auto it = pieces.rbegin(); it != pieces.rend(); ++it) joined += *it;
    return joined.empty() ? none : @[ ns(joined) ];
}

// 加入自訂詞彙（日文） from a selection: the word without its marks, symbols, spaces and invisible format characters (a
// kanji of two UTF-16 halves kept, an emoji left out), the reading its hiragana and ー (Lookup.cs JaWordToAdd)
std::pair<NSString*, NSString*> ja_word_to_add(NSString* text, NSString* reading) {
    NSMutableString* word = [NSMutableString string];
    text = text ?: @"";
    NSCharacterSet* drop = ^{
        NSMutableCharacterSet* s = [NSMutableCharacterSet punctuationCharacterSet];
        [s formUnionWithCharacterSet:NSCharacterSet.symbolCharacterSet];
        [s formUnionWithCharacterSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
        [s formUnionWithCharacterSet:NSCharacterSet.controlCharacterSet];  // (Cc and Cf: a zero-width space, a soft hyphen)
        [s formUnionWithCharacterSet:NSCharacterSet.illegalCharacterSet];
        return s;
    }();
    for (NSUInteger i = 0; i < text.length; ++i) {
        unichar c = [text characterAtIndex:i];
        if (CFStringIsSurrogateHighCharacter(c) && i + 1 < text.length && CFStringIsSurrogateLowCharacter([text characterAtIndex:i + 1])) {
            uint32_t cp = CFStringGetLongCharacterForSurrogatePair(c, [text characterAtIndex:i + 1]);
            if (cp >= 0x20000 && cp <= 0x3FFFF) [word appendString:[text substringWithRange:NSMakeRange(i, 2)]];
            ++i;
        } else if (!CFStringIsSurrogateHighCharacter(c) && !CFStringIsSurrogateLowCharacter(c) && ![drop characterIsMember:c] &&
                   !(c >= 0x2028 && c <= 0x2029)) {
            [word appendFormat:@"%C", c];
        }
    }
    NSMutableString* kana = [NSMutableString string];
    for (NSUInteger i = 0; i < reading.length; ++i) {
        unichar c = [reading characterAtIndex:i];
        if ((c >= 0x3041 && c <= 0x3096) || c == u'ー') [kana appendFormat:@"%C", c];
    }
    return {word, kana};
}

// The keys that type a reading (engine/ja_romaji.py to_romaji over data/ja_romaji.tsv): ん nn, っ the next spelling's
// first letter (xtu before a vowel or n), ー - and 。、？！ as typed; "" when a character has none (Lookup.cs Romaji)
const std::unordered_map<std::u16string, std::string>& spellings() {
    static const std::unordered_map<std::u16string, std::string> m = [] {
        std::unordered_map<std::u16string, std::string> out;
        NSString* path = ja_data_file(@"ja_romaji.tsv");
        NSString* all = path ? [NSString stringWithContentsOfFile:path encoding:NSUTF8StringEncoding error:nil] : nil;
        auto key = [](const std::string& in) {
            return std::make_tuple(in.find_first_of("cqxlv") != std::string::npos, in.size(), in);
        };
        for (NSString* line in [all componentsSeparatedByString:@"\n"]) {
            NSArray<NSString*>* f = [[line stringByTrimmingCharactersInSet:[NSCharacterSet characterSetWithCharactersInString:@"\r"]]
                componentsSeparatedByString:@"\t"];
            if (f.count < 2 || (f.count > 2 && f[2].length)) continue;  // (a rule leaving letters pending: none)
            std::string in = f[0].UTF8String;
            NSString* outp = f[1];
            if (in.empty() || !std::all_of(in.begin(), in.end(), [](char c) { return c >= 'a' && c <= 'z'; }) ||
                [outp isEqualToString:@"ん"] || [outp isEqualToString:@"っ"])
                continue;
            auto it = out.find(u16(outp));
            if (it == out.end() || key(in) < key(it->second)) out[u16(outp)] = in;
        }
        return out;
    }();
    return m;
}

NSString* romaji(NSString* reading_text) {
    std::u16string r = u16(reading_text ?: @"");
    std::string out;
    size_t i = 0;
    while (i < r.size()) {
        char16_t c = r[i];
        if (c == u'ん') {
            out += "nn";
            ++i;
            continue;
        }
        if (c == u'っ') {
            std::string next;
            for (size_t k : {2, 1})
                if (i + 1 + k <= r.size()) {
                    auto it = spellings().find(r.substr(i + 1, k));
                    if (it != spellings().end()) {
                        next = it->second;
                        break;
                    }
                }
            out += !next.empty() && std::string("aiueon").find(next[0]) == std::string::npos ? next.substr(0, 1) : "xtu";
            ++i;
            continue;
        }
        if (auto p = romaji_punct().find(c); p != romaji_punct().end()) {
            out += p->second;
            ++i;
            continue;
        }
        bool done = false;
        for (size_t k : {2, 1}) {
            if (i + k > r.size()) continue;
            auto it = spellings().find(r.substr(i, k));
            if (it != spellings().end()) {
                out += it->second;
                i += k;
                done = true;
                break;
            }
        }
        if (!done) return @"";
    }
    return @(out.c_str());
}

// 加入自訂詞彙（日文）: into ja_dictionary.json (the file the settings window's 日文 自訂詞彙 edits - the same rules); one
// reading may hold several words: a word of a reading there already goes after its words, the same word and reading once
NSString* add_ja_word(NSString* word, NSString* reading) {
    NSCharacterSet* space = NSCharacterSet.whitespaceAndNewlineCharacterSet;
    word = [word ?: @"" stringByTrimmingCharactersInSet:space];
    reading = [reading ?: @"" stringByTrimmingCharactersInSet:space];
    if (!word.length || word.length > 30) return [NSString stringWithFormat:@"「%@」不能加入自訂詞彙（日文）", word];
    if (!reading.length || reading.length > 30 ||
        !all_of(reading, [](unichar c) { return (c >= 0x3041 && c <= 0x3096) || c == 0x30FC; }))
        return @"讀音只能用平假名（長音用ー）";
    NSString* path = data_file(@"ja_dictionary.json");
    NSMutableArray* rows = [NSMutableArray array];
    id ws = read_object(path)[@"words"];
    for (id r in [ws isKindOfClass:NSArray.class] ? ws : @[])
        if ([r isKindOfClass:NSArray.class] && [r count] == 2 && [r[0] isKindOfClass:NSString.class] &&
            [r[1] isKindOfClass:NSString.class])
            [rows addObject:@[ r[0], r[1] ]];
    for (NSArray* r in rows)
        if ([r[0] isEqualToString:word] && [r[1] isEqualToString:reading])
            return [NSString stringWithFormat:@"「%@」（%@）已經在自訂詞彙（日文）裡", word, reading];
    [rows addObject:@[ word, reading ]];
    [NSFileManager.defaultManager createDirectoryAtPath:data_dir() withIntermediateDirectories:YES attributes:nil error:nil];
    if (!write_json(path, @{@"format" : @1, @"words" : rows})) return @"無法加入";
    return [NSString stringWithFormat:@"已加入自訂詞彙（日文）：%@（%@）", word, reading];
}

}  // namespace

@interface DIMELookupWindow : NSPanel <NSWindowDelegate>
@end

@implementation DIMELookupWindow
- (BOOL)canBecomeKeyWindow {
    return YES;
}
- (void)cancelOperation:(id)sender {  // Esc
    [NSApp terminate:nil];
}
@end

@interface DIMELookup : NSObject <NSApplicationDelegate, NSWindowDelegate>
@property(strong) NSString* text;
@property(strong) NSString* reading;
@property(strong) NSArray<NSString*>* ja;  // (#36 plan 7: its Japanese readings, with 日文輸入 on)
@property BOOL kana;                       // (with kana: Japanese - its reading, not 注音)
@property(strong) DIMELookupWindow* window;
@property(strong) NSTextField* status;
@property(strong) AVSpeechSynthesizer* voice;
@property BOOL asking;  // a dialog of ours is up: losing the focus to it must not close the window
@property(strong) NSString* snapshot;  // --snapshot <file.png>
@end

@implementation DIMELookup {
    NSColor *_bg, *_fg, *_sub, *_accent, *_line;
    double _zoom;
    NSMutableArray* _actions;  // (the buttons' blocks)
}

- (NSTextField*)label:(NSString*)text font:(NSFont*)font color:(NSColor*)color frame:(NSRect)frame {
    NSTextField* l = [NSTextField wrappingLabelWithString:text];
    l.font = font;
    l.textColor = color;
    l.frame = frame;
    // (two lines where there is room: wrapped by character, as Chinese is, the last cut short with …)
    bool two = frame.size.height > 40 * _zoom;
    l.maximumNumberOfLines = two ? 2 : 1;
    l.lineBreakMode = two ? NSLineBreakByCharWrapping : NSLineBreakByTruncatingTail;
    l.cell.truncatesLastVisibleLine = YES;
    l.selectable = NO;
    return l;
}

- (double)button:(NSString*)title x:(double)x y:(double)y w:(double)w h:(double)h action:(void (^)(void))action {
    NSButton* b = [NSButton buttonWithTitle:title target:self action:@selector(clicked:)];
    b.bezelStyle = NSBezelStyleRounded;
    b.font = [NSFont systemFontOfSize:13 * _zoom];
    b.frame = NSMakeRect(x, y, w, h);
    b.tag = static_cast<NSInteger>(_actions.count);
    [_actions addObject:action];
    [self.window.contentView addSubview:b];
    return x + w + 8;
}

- (void)clicked:(NSButton*)b {
    void (^action)(void) = _actions[static_cast<NSUInteger>(b.tag)];
    action();
}

- (void)report:(NSString*)message {
    self.status.stringValue = message;
}

- (void)applicationDidFinishLaunching:(NSNotification*)n {
    // one window at a time: an older one (open behind another app, say) makes way for this one
    for (NSRunningApplication* other in [NSRunningApplication runningApplicationsWithBundleIdentifier:NSBundle.mainBundle.bundleIdentifier])
        if (other.processIdentifier != NSProcessInfo.processInfo.processIdentifier) [other terminate];

    NSString* text = self.text.length > 255 ? [self.text substringToIndex:255] : self.text;
    self.text = text;
    self.reading = zhuyin(text);
    bool ja_on = japanese_on();
    self.ja = ja_readings(text, ja_on);
    self.kana = is_japanese(text, ja_on);
    bool chinese = chinese_row(self.reading, self.kana, self.ja);  // (findings #220, #229)
    bool dark = dark_mode();
    _bg = dark ? rgb(0x2b, 0x2b, 0x2b) : NSColor.whiteColor;
    _fg = dark ? rgb(0xf3, 0xf3, 0xf3) : rgb(0x1b, 0x1b, 0x1b);
    _sub = dark ? rgb(0xa8, 0xa8, 0xa8) : rgb(0x61, 0x61, 0x61);
    _accent = dark ? rgb(0x4c, 0xc2, 0xff) : rgb(0x00, 0x67, 0xc0);
    _line = dark ? rgb(0x3b, 0x3b, 0x3b) : rgb(0xe2, 0xe2, 0xe2);
    NSString* size = setting(@"lookup_size", @"small");
    _zoom = [size isEqualToString:@"large"] ? 1.5 : [size isEqualToString:@"medium"] ? 1.25 : 1.0;
    _actions = [NSMutableArray array];
    auto px = [&](double v) { return v * _zoom; };

    // laid out from the top (y downwards), then flipped into the window
    struct Item {
        NSView* view;
        double y, h;
    };
    std::vector<Item> items;
    double w = px(400), y = px(14), buttons_y = 0, ja_buttons_y = -1;
    NSFont* body = [NSFont systemFontOfSize:13 * _zoom];
    if (!text.length) {
        items.push_back({[self label:@"沒有選取文字" font:[NSFont boldSystemFontOfSize:16 * _zoom] color:_fg
                               frame:NSMakeRect(px(16), 0, w - px(32), px(28))], y, px(28)});
        y += px(32);
        items.push_back({[self label:@"先在文字框裡選取一段文字，再連按兩次 Control。有些程式不提供選取的文字，這時查不到。"
                                font:body color:_sub frame:NSMakeRect(px(16), 0, w - px(32), px(44))], y, px(44)});
        y += px(52);
    } else {
        double h = text.length > 12 ? px(64) : px(36);
        items.push_back({[self label:text font:[NSFont boldSystemFontOfSize:24 * _zoom] color:_fg
                               frame:NSMakeRect(px(16), 0, w - px(32), h)], y, h});
        y += h + px(4);
        NSString* shown = chinese ? self.reading : self.kana ? @"" : (is_english(text) ? @"英文" : @"");
        if (shown.length) {
            items.push_back({[self label:shown font:[NSFont systemFontOfSize:16 * _zoom] color:_accent
                                   frame:NSMakeRect(px(16), 0, w - px(32), px(28))], y, px(28)});
            y += px(34);
        }
        // 日文 (#36 plan 7): its reading and the romaji that types it - under the 注音 of kanji alone (今日 → ㄐㄧㄣ ㄖˋ, then
        // きょう kyou), in its place for text with kana; the commonest reading alone
        NSString* ja_line = self.ja.count ? [[NSString stringWithFormat:@"%@ %@", self.ja[0], romaji(self.ja[0])]
                                                stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet]
                                          : @"";
        if (ja_line.length) {
            items.push_back({[self label:ja_line font:[NSFont systemFontOfSize:16 * _zoom] color:_accent
                                   frame:NSMakeRect(px(16), 0, w - px(32), px(28))], y, px(28)});
            y += px(34);
        }
        buttons_y = -1;  // (the buttons: placed below, once the height is known)
        if (!self.kana || chinese) {
            buttons_y = y;
            y += px(40);
        }
        if (self.ja.count || self.kana) {  // (the Japanese buttons: alone for text with kana, a row of their own under
            // kanji alone; no reading - digits, a long passage - the voice alone, findings #219)
            ja_buttons_y = y;
            y += px(40);
        }
    }
    self.status = [self label:@"" font:body color:_sub frame:NSMakeRect(px(16), 0, w - px(32), px(24))];
    items.push_back({self.status, y, px(24)});
    y += px(28);
    double height = y;

    self.window = [[DIMELookupWindow alloc] initWithContentRect:NSMakeRect(0, 0, w, height)
                                                      styleMask:NSWindowStyleMaskBorderless
                                                        backing:NSBackingStoreBuffered
                                                          defer:NO];
    self.window.delegate = self;
    self.window.level = NSFloatingWindowLevel;
    self.window.backgroundColor = _bg;
    self.window.hasShadow = YES;
    self.window.title = @"框選查詢";
    // (the window's look as its colors: the buttons drawn to match, light or dark)
    self.window.appearance = [NSAppearance appearanceNamed:dark ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua];
    NSView* content = self.window.contentView;
    content.wantsLayer = YES;
    content.layer.backgroundColor = _bg.CGColor;
    content.layer.borderColor = _line.CGColor;
    content.layer.borderWidth = 1;
    for (auto& it : items) {
        NSRect f = it.view.frame;
        f.origin.y = height - it.y - it.h;
        it.view.frame = f;
        [content addSubview:it.view];
    }
    __weak DIMELookup* me = self;
    if (text.length && buttons_y >= 0) {
        double by = height - buttons_y - px(32);
        double x = px(16);
        NSString* voice = self.reading.length ? @"zh-TW" : @"en-US";
        x = [self button:@"🔊 朗讀" x:x y:by w:px(96) h:px(32) action:^{ [me speak:voice]; }];
        NSString* word = as_word(text);
        if (can_be_word(word))
            x = [self button:@"加入自訂詞彙" x:x y:by w:px(120) h:px(32) action:^{ [me report:add_word(word, zhuyin(word))]; }];
        if (can_be_shortcut_text(text)) [self button:@"加入映射詞彙" x:x y:by w:px(120) h:px(32) action:^{ [me askShortcut]; }];
    }
    if (text.length && ja_buttons_y >= 0) {
        double by = height - ja_buttons_y - px(32);
        bool alone = self.kana && !chinese;  // (the Japanese row alone: 朗讀 is the Japanese voice)
        double x = [self button:alone ? @"🔊 朗讀" : @"🔊 日文朗讀" x:px(16) y:by w:px(alone ? 96 : 120) h:px(32)
                         action:^{ [me speak:@"ja-JP"]; }];
        if (self.ja.count) {
            auto add = ja_word_to_add(text, self.ja[0]);
            NSString *word = add.first, *kana = add.second;
            [self button:@"加入自訂詞彙（日文）" x:x y:by w:px(170) h:px(32) action:^{ [me report:add_ja_word(word, kana)]; }];
        }
    }

    // next to the mouse, inside the screen
    NSPoint m = NSEvent.mouseLocation;
    NSScreen* screen = NSScreen.mainScreen;
    for (NSScreen* s in NSScreen.screens)
        if (NSPointInRect(m, s.frame)) screen = s;
    NSRect area = screen.visibleFrame;
    double x = std::max(NSMinX(area), std::min(m.x + px(12), NSMaxX(area) - w));
    double top = std::min(NSMaxY(area), std::max(m.y - px(16), NSMinY(area) + height));
    [self.window setFrameTopLeftPoint:NSMakePoint(x, top)];
    if (@available(macOS 14.0, *)) [NSApp activate];
    else [NSApp activateIgnoringOtherApps:YES];
    [self.window makeKeyAndOrderFront:nil];
    if (self.snapshot) {
        self.asking = YES;  // (drawn, not closed for losing the focus)
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 300 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
            NSView* v = self.window.contentView;
            NSBitmapImageRep* rep = [v bitmapImageRepForCachingDisplayInRect:v.bounds];
            [v cacheDisplayInRect:v.bounds toBitmapImageRep:rep];
            [[rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:self.snapshot atomically:YES];
            [NSApp terminate:nil];
        });
    }
}

- (void)windowDidResignKey:(NSNotification*)n {
    if (!self.asking) [NSApp terminate:nil];  // (clicking elsewhere closes it, as upstream's)
}

- (void)speak:(NSString*)language {
    AVSpeechSynthesisVoice* v = [AVSpeechSynthesisVoice voiceWithLanguage:language];
    if (!v) {
        for (AVSpeechSynthesisVoice* each in AVSpeechSynthesisVoice.speechVoices)
            if ([each.language hasPrefix:[language substringToIndex:2]]) v = each;
    }
    if (!v) {
        [self report:[language isEqualToString:@"zh-TW"]   ? @"沒有安裝中文語音（系統設定 > 輔助使用 > 朗讀內容 > 系統語音）"
                     : [language isEqualToString:@"ja-JP"] ? @"沒有安裝日文語音（系統設定 > 輔助使用 > 朗讀內容 > 系統語音）"
                                                           : @"沒有安裝英文語音"];
        return;
    }
    if (!self.voice) self.voice = [[AVSpeechSynthesizer alloc] init];
    [self.voice stopSpeakingAtBoundary:AVSpeechBoundaryImmediate];
    AVSpeechUtterance* u = [AVSpeechUtterance speechUtteranceWithString:self.text];
    u.voice = v;
    [self.voice speakUtterance:u];
}

- (void)askShortcut {
    self.asking = YES;
    NSAlert* a = [[NSAlert alloc] init];
    a.messageText = @"加入映射詞彙";
    a.informativeText = @"捷徑代碼（英文字母和數字，或中文，最多 8 個字）：";
    [a addButtonWithTitle:@"確定"];
    [a addButtonWithTitle:@"取消"];
    NSTextField* box = [[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 260, 24)];
    a.accessoryView = box;
    a.window.initialFirstResponder = box;
    NSModalResponse r = [a runModal];
    self.asking = NO;
    [self.window makeKeyAndOrderFront:nil];
    if (r != NSAlertFirstButtonReturn) return;
    NSString* keys = [box.stringValue stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
    [self report:is_shortcut_keys(keys) ? add_shortcut(keys, self.text) : @"捷徑代碼請用英文字母和數字，或全部用中文，最多 8 個字"];
}

@end

int main() {
    @autoreleasepool {
        NSArray<NSString*>* args = NSProcessInfo.processInfo.arguments;
        if (NSString* t = arg_after(args, @"--print")) return print(zhuyin(t));
        if (NSString* t = arg_after(args, @"--add-word")) {
            NSString* word = as_word(t);
            if (!can_be_word(word)) {
                print([NSString stringWithFormat:@"「%@」不能加入自訂詞彙", word]);
                return 1;
            }
            return print(add_word(word, zhuyin(word)));
        }
        if (NSString* t = arg_after(args, @"--ja")) {  // (testing: what the window works out of it, 日文輸入 taken as on)
            NSArray* r = ja_readings(t, true);
            auto add = ja_word_to_add(t, r.count ? r[0] : @"");
            NSDictionary* out = @{
                @"readings" : r, @"romaji" : r.count ? romaji(r[0]) : @"", @"japanese" : @(is_japanese(t, true)),
                @"chinese_row" : @(chinese_row(zhuyin(t), is_japanese(t, true), r)), @"word" : add.first, @"kana" : add.second
            };
            return print([[NSString alloc] initWithData:json_data(out) encoding:NSUTF8StringEncoding]);
        }
        if (NSString* t = arg_after(args, @"--romaji")) return print(romaji(t));
        if (NSString* w = arg_after(args, @"--add-ja-word")) return print(add_ja_word(w, arg_after(args, @"--add-ja-word", 1)));
        if (NSString* keys = arg_after(args, @"--add-shortcut")) {
            NSString* text = arg_after(args, @"--add-shortcut", 1);
            if (!text) return 2;
            return print(add_shortcut(keys, text));
        }
        NSApplication* app = NSApplication.sharedApplication;
        app.activationPolicy = NSApplicationActivationPolicyAccessory;
        DIMELookup* lookup = [[DIMELookup alloc] init];
        lookup.text = [arg_after(args, @"--text") ?: @"" stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
        lookup.snapshot = arg_after(args, @"--snapshot");
        app.delegate = lookup;
        [app run];
    }
    return 0;
}
