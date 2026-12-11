// What the input method's two helper apps share - the settings window (settings.mm) and 框選查詢 (lookup.mm): the
// user's folder and its files as the engine reads them, the zhuyin of the input method's own dictionary, and what
// may go into the 個人詞庫 and 快速填入. Ports of upstream's installer/src/Settings.cs and Lookup.cs (the same rules,
// the same messages); strings are NSString, so lengths count UTF-16 units as C#'s do.
#pragma once
#import <Foundation/Foundation.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>

namespace dime {

// ---- the user's folder ---------------------------------------------------------------------------------------------

// config.json, dictionary.json, quick_fill.json, appearance/ ...: the input method's (--data <folder> or
// DUALITYIME_USER_DIR: another one, for tests)
inline NSString* data_dir() {
    static NSString* dir = nil;
    if (dir) return dir;
    NSArray<NSString*>* args = NSProcessInfo.processInfo.arguments;
    NSUInteger at = [args indexOfObject:@"--data"];
    if (at != NSNotFound && at + 1 < args.count) return dir = args[at + 1];
    if (const char* u = std::getenv("DUALITYIME_USER_DIR")) return dir = @(u);
    NSString* support = NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES).firstObject;
    return dir = [support stringByAppendingPathComponent:@"DualityIME"];
}

inline NSString* data_file(NSString* name) { return [data_dir() stringByAppendingPathComponent:name]; }

// the input method's bundle: this app is in its Contents/SharedSupport (nil if not: a development build)
inline NSString* ime_bundle() {
    NSString* p = NSBundle.mainBundle.bundlePath.stringByDeletingLastPathComponent;  // .../Contents/SharedSupport
    if (![p.lastPathComponent isEqualToString:@"SharedSupport"]) return nil;
    return p.stringByDeletingLastPathComponent.stringByDeletingLastPathComponent;
}

// the input method's dictionary and models (DUALITYIME_DATA_DIR: another one; a development build: data/ here)
inline NSString* ime_data_dir() {
    if (const char* d = std::getenv("DUALITYIME_DATA_DIR")) return @(d);
    if (NSString* b = ime_bundle()) return [b stringByAppendingPathComponent:@"Contents/Resources/data"];
    return @"data";
}

// ---- JSON files ----------------------------------------------------------------------------------------------------

// the file's JSON (mutable containers), or nil
inline id read_json(NSString* path) {
    NSData* d = [NSData dataWithContentsOfFile:path];
    if (!d) return nil;
    if (d.length >= 3 && std::memcmp(d.bytes, "\xEF\xBB\xBF", 3) == 0) d = [d subdataWithRange:NSMakeRange(3, d.length - 3)];
    return [NSJSONSerialization JSONObjectWithData:d options:NSJSONReadingMutableContainers error:nil];
}

inline NSMutableDictionary* read_object(NSString* path) {
    id o = read_json(path);
    return [o isKindOfClass:NSMutableDictionary.class] ? o : nil;
}

inline NSData* json_data(id object, bool pretty = false) {
    NSJSONWritingOptions o = NSJSONWritingWithoutEscapingSlashes | (pretty ? NSJSONWritingPrettyPrinted : 0);
    return [NSJSONSerialization isValidJSONObject:object] ? [NSJSONSerialization dataWithJSONObject:object options:o error:nil]
                                                          : nil;
}

// written whole or not at all (the input method reads these files as they change)
inline bool write_json(NSString* path, id object, bool pretty = false) {
    NSData* d = json_data(object, pretty);
    if (!d) return false;
    [NSFileManager.defaultManager createDirectoryAtPath:path.stringByDeletingLastPathComponent
                            withIntermediateDirectories:YES attributes:nil error:nil];
    return [d writeToFile:path atomically:YES];
}

inline NSString* str(id v) {  // "" + v, as C# writes it ("" for null)
    if (!v || v == NSNull.null) return @"";
    if ([v isKindOfClass:NSString.class]) return v;
    if (CFGetTypeID((__bridge CFTypeRef)v) == CFBooleanGetTypeID()) return [v boolValue] ? @"True" : @"False";
    return [v description];
}

inline bool flag(NSDictionary* a, NSString* key) {  // a JSON true
    id v = a[key];
    return v && CFGetTypeID((__bridge CFTypeRef)v) == CFBooleanGetTypeID() && [v boolValue];
}

inline long long number(NSDictionary* d, NSString* key) {  // a counter (0 when missing or not a number)
    id v = d[key];
    if (![v isKindOfClass:NSNumber.class] || CFGetTypeID((__bridge CFTypeRef)v) == CFBooleanGetTypeID()) return 0;
    return [v longLongValue];
}

// ---- characters and words (Lookup.cs) ------------------------------------------------------------------------------

constexpr NSUInteger MAX_PHRASE = 8, MAX_WORD = 8, MAX_TEXT = 255, MAX_KEYS = 8;

inline bool is_han(unichar c) { return (c >= 0x3400 && c <= 0x9FFF) || (c >= 0xF900 && c <= 0xFAFF); }
inline bool is_letter(unichar c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }
inline bool is_alnum(unichar c) { return is_letter(c) || (c >= '0' && c <= '9'); }

template <typename F>
bool all_of(NSString* s, F f) {
    for (NSUInteger i = 0; i < s.length; ++i)
        if (!f([s characterAtIndex:i])) return false;
    return true;
}

template <typename F>
NSUInteger count_of(NSString* s, F f) {
    NSUInteger n = 0;
    for (NSUInteger i = 0; i < s.length; ++i) n += f([s characterAtIndex:i]) ? 1 : 0;
    return n;
}

// - or ' between letters or digits
inline bool joins(NSString* s, NSUInteger i) {
    unichar c = [s characterAtIndex:i];
    return (c == '-' || c == '\'') && i > 0 && i + 1 < s.length && is_alnum([s characterAtIndex:i - 1]) &&
           is_alnum([s characterAtIndex:i + 1]);
}

// a letter first, letters and digits, - or ' between them (Kazuma, e-sports, rock'n'roll, iPhone15), 2 to 32
inline bool is_english_word(NSString* s) {
    if (s.length < 2 || s.length > 32 || !is_letter([s characterAtIndex:0]) || !is_alnum([s characterAtIndex:s.length - 1]))
        return false;
    for (NSUInteger i = 0; i < s.length; ++i)
        if (!is_alnum([s characterAtIndex:i]) && !joins(s, i)) return false;
    return true;
}

// Chinese with English letters or digits (PQC技法的ABC功能, PQC 功能): engine/lexicon.py is_custom_mixed
inline bool is_mixed_word(NSString* s) {
    NSUInteger han = count_of(s, is_han);
    if (s.length > 32 || han == 0 || han > MAX_WORD || count_of(s, is_alnum) == 0 || [s hasPrefix:@" "] ||
        [s hasSuffix:@" "] || [s containsString:@"  "])
        return false;
    for (NSUInteger i = 0; i < s.length; ++i) {
        unichar c = [s characterAtIndex:i];
        if (!is_han(c) && !is_alnum(c) && c != ' ' && !joins(s, i)) return false;
    }
    return true;
}

// what is selected as a word: no space at either end, one space where there were several (PQC 功能)
inline NSString* as_word(NSString* s) {
    NSMutableArray* parts = [NSMutableArray array];
    for (NSString* p in [s componentsSeparatedByCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet])
        if (p.length) [parts addObject:p];
    return [parts componentsJoinedByString:@" "];
}

// a word for 自訂詞彙: Chinese (with its 注音), an English word (no 注音), or one mixing them
inline bool can_be_word(NSString* s) {
    return (s.length > 0 && s.length <= MAX_WORD && all_of(s, is_han)) || is_english_word(s) || is_mixed_word(s);
}

inline bool can_be_shortcut_text(NSString* s) { return s.length > 0 && s.length <= MAX_TEXT; }

// English letters and digits (typed keys), or Chinese (the characters shown): not both
inline bool is_shortcut_keys(NSString* s) {
    return s.length > 0 && s.length <= MAX_KEYS &&
           (all_of(s, [](unichar c) { return c < 128 && is_alnum(c); }) || all_of(s, is_han));
}

// what is wrong with a row of 快速填入, or nil: 內容 1-255 characters on one line, 捷徑 1-8 letters and digits
inline NSString* quick_fill_problem(NSString* text, NSString* shortcut) {
    if (!text.length) return @"請輸入內容";
    if (text.length > 255) return @"內容最多 255 個字";
    if ([text rangeOfCharacterFromSet:[NSCharacterSet characterSetWithCharactersInString:@"\r\n"]].location != NSNotFound)
        return @"內容不能換行";
    if (!shortcut.length || shortcut.length > 8 || !all_of(shortcut, [](unichar c) { return c < 128 && is_alnum(c); }))
        return @"捷徑請用 1 到 8 個英文字母或數字";
    return nil;
}

// ---- zhuyin, from the input method's dictionary (data/lexicon.txt: zhuyin \t word \t score) ------------------------

// word (UTF-8) -> the zhuyin of its best scored reading (syllables joined by -)
inline const std::unordered_map<std::string, std::string>& readings() {
    static std::unordered_map<std::string, std::string> found;
    static bool loaded = false;
    if (loaded) return found;
    loaded = true;
    std::unordered_map<std::string, double> best;
    NSString* path = [ime_data_dir() stringByAppendingPathComponent:@"lexicon.txt"];
    FILE* f = std::fopen(path.fileSystemRepresentation, "rb");
    if (!f) return found;
    char* line = nullptr;
    size_t cap = 0;
    ssize_t n;
    while ((n = getline(&line, &cap, f)) > 0) {
        std::string l(line, static_cast<size_t>(n));
        while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
        size_t a = l.find('\t'), b = a == std::string::npos ? a : l.find('\t', a + 1);
        if (b == std::string::npos) continue;
        size_t c = l.find('\t', b + 1);
        std::string score_text = l.substr(b + 1, c == std::string::npos ? std::string::npos : c - b - 1);
        char* end = nullptr;
        double score = std::strtod(score_text.c_str(), &end);
        if (score_text.empty() || !end || *end) continue;
        std::string word = l.substr(a + 1, b - a - 1);
        auto at = best.find(word);
        if (at == best.end() || score > at->second) {
            best[word] = score;
            found[word] = l.substr(0, a);
        }
    }
    std::free(line);
    std::fclose(f);
    return found;
}

inline NSString* reading_of(NSString* word) {  // nil if the dictionary has not got it
    auto& r = readings();
    auto at = r.find(std::string(word.UTF8String ?: ""));
    return at == r.end() ? nil : @(at->second.c_str());
}

// 框選查詢's zhuyin (Lookup.Zhuyin): longest dictionary words first, so 重 in 重要 and in 重新 get their own
// readings; syllables separated by spaces, ？ for a character it has not got ("" for text with no Chinese in it)
inline NSString* zhuyin(NSString* text) {
    NSMutableArray* parts = [NSMutableArray array];
    NSUInteger i = 0;
    while (i < text.length) {
        if (!is_han([text characterAtIndex:i])) {
            ++i;
            continue;
        }
        NSUInteger len = MIN(MAX_PHRASE, text.length - i);
        for (; len > 1; --len)
            if (reading_of([text substringWithRange:NSMakeRange(i, len)])) break;
        NSString* r = reading_of([text substringWithRange:NSMakeRange(i, len)]);
        [parts addObject:r ? [r stringByReplacingOccurrencesOfString:@"-" withString:@" "] : @"？"];
        i += len;
    }
    return [parts componentsJoinedByString:@" "];
}

// the settings page's 填入注音 (Settings.Readings): the whole word (#104) - each run of Chinese characters as 注音, the
// run as a word of the dictionary, else one character at a time - and English letters, digits, spaces and 注音文 as they
// are (AMI新功能: AMIㄒㄧㄣ ㄍㄨㄥ ㄋㄥˊ, 好ㄉ: ㄏㄠˇㄉ); "" when a character has no 注音
inline NSString* word_reading(NSString* word) {
    NSMutableString* out = [NSMutableString string];
    NSUInteger i = 0;
    while (i < word.length) {
        unichar c = [word characterAtIndex:i];
        if (!is_han(c)) {
            // (a first-tone syllable - no tone mark - then 注音文: a space between - 他ㄚ: ㄊㄚ ㄚ - or it reads as the 注音
            // of the characters alone; 好ㄉ stays ㄏㄠˇㄉ)
            unichar last = out.length ? [out characterAtIndex:out.length - 1] : u' ';
            if (c >= 0x3105 && c <= 0x3129 && i > 0 && is_han([word characterAtIndex:i - 1]) &&
                [@"\u02CA\u02C7\u02CB\u02D9" rangeOfString:[NSString stringWithCharacters:&last length:1]].location == NSNotFound)
                [out appendString:@" "];
            [out appendString:[NSString stringWithCharacters:&c length:1]];
            ++i;
            continue;
        }
        NSUInteger j = i;
        while (j < word.length && is_han([word characterAtIndex:j])) ++j;
        NSString* run = [word substringWithRange:NSMakeRange(i, j - i)];
        NSMutableArray* syllables = [NSMutableArray array];
        if (NSString* r = reading_of(run)) {
            [syllables addObject:[r stringByReplacingOccurrencesOfString:@"-" withString:@" "]];
        } else {
            for (NSUInteger k = 0; k < run.length; ++k) {
                NSString* one = reading_of([run substringWithRange:NSMakeRange(k, 1)]);
                if (!one) return @"";
                [syllables addObject:one];
            }
        }
        [out appendString:[syllables componentsJoinedByString:@" "]];
        i = j;
    }
    return out;
}

// ---- 個人詞庫: dictionary.json {"words": [["詞", "注音"]...], "shortcuts": [["捷徑", "內容"]...]} ------------------

inline NSMutableArray* pairs(NSDictionary* d, NSString* kind) {  // [[a, b]...] as strings
    NSMutableArray* list = [NSMutableArray array];
    id rows = d[kind];
    if (![rows isKindOfClass:NSArray.class]) return list;
    for (id r in rows)
        if ([r isKindOfClass:NSArray.class] && [r count] == 2) [list addObject:[NSMutableArray arrayWithObjects:str(r[0]), str(r[1]), nil]];
    return list;
}

inline NSMutableDictionary* read_dictionary() {
    NSDictionary* j = read_object(data_file(@"dictionary.json"));
    return [NSMutableDictionary dictionaryWithDictionary:@{@"words" : pairs(j, @"words"), @"shortcuts" : pairs(j, @"shortcuts")}];
}

inline bool write_dictionary(NSArray* words, NSArray* shortcuts) {
    return write_json(data_file(@"dictionary.json"), @{@"words" : words, @"shortcuts" : shortcuts}, true);
}

// Lookup.AddWord / AddShortcut: what happened, for the user
inline NSString* add_word(NSString* word, NSString* reading) {
    NSMutableDictionary* d = read_dictionary();
    NSMutableArray* words = d[@"words"];
    bool caseless = is_english_word(word) || is_mixed_word(word);  // (English is the same whatever its case)
    for (NSArray* p in words)
        if ([p[0] isEqualToString:word] || (caseless && [p[0] caseInsensitiveCompare:word] == NSOrderedSame))
            return [NSString stringWithFormat:@"「%@」已經在自訂詞彙裡了", word];
    [words addObject:@[ word, reading ]];
    return write_dictionary(words, d[@"shortcuts"]) ? @"已加入自訂詞彙" : @"沒有存成功";
}

inline NSString* add_shortcut(NSString* keys, NSString* text) {
    NSMutableDictionary* d = read_dictionary();
    NSMutableArray* shortcuts = d[@"shortcuts"];
    for (NSArray* p in shortcuts) {
        if ([p[0] caseInsensitiveCompare:keys] == NSOrderedSame) return [NSString stringWithFormat:@"捷徑「%@」已經用過了", keys];
        if ([p[1] isEqualToString:text]) return @"這段文字已經有捷徑了";
    }
    [shortcuts addObject:@[ keys, text ]];
    return write_dictionary(d[@"words"], shortcuts) ? @"已加入映射詞彙" : @"沒有存成功";
}

// ---- config.json ---------------------------------------------------------------------------------------------------

// the settings and their defaults (engine/config.py DEFAULTS, Settings.cs Defaults)
inline NSDictionary* config_defaults() {
    static NSDictionary* d = @{
        @"autocorrect" : @NO, @"long_sentence" : @YES, @"lm_context" : @YES, @"lm_model" : @"light",
        @"lm_context_len_plus" : @64, @"lm_context_len_max" : @64, @"punctuation" : @"half", @"space" : @"half",
        @"punct_follow" : @NO, @"punct_after_zh" : @"full", @"punct_after_en" : @"half", @"punct_after_ja" : @"full",  // (#112)
        @"full_width" : @NO, @"ctrl_full_punct" : @YES, @"symbols_stay_open" : @NO, @"preview" : @"keys_hint",
        @"shift_toggle" : @YES, @"start_mode" : @"mixed", @"completion" : @YES, @"remember_words" : @YES,
        @"forget_words" : @0, @"forget_emails" : @0, @"forget_list" : @[], @"import_memory" : @0, @"lookup" : @YES,
        @"lookup_size" : @"small",
        @"game_keys" : @YES, @"cand_font" : @"Microsoft JhengHei UI", @"cand_font_size" : @18, @"cand_per_row" : @1,
        @"cand_layout" : @"", @"cand_keys" : @"123456789", @"cand_columns" : @0, @"appearance" : @{},
        @"simplified" : @NO, @"simplified_hotkey" : @NO, @"simplified_key" : @"Ctrl+F1",
        // 日文 (#36)
        @"ja_enabled" : @NO, @"ja_switch_key" : @"Ctrl+F2", @"ja_hira_key" : @"Ctrl+F6", @"ja_kata_key" : @"Ctrl+F7",
        @"ja_auto_key" : @"Ctrl+F8", @"ja_fkeys" : @YES, @"ja_space_convert" : @NO, @"ja_predict" : @YES, @"ja_lm" : @YES,
        @"ja_lm_context" : @YES,
    };
    return d;
}

inline NSMutableDictionary* read_config() {
    NSMutableDictionary* c = [config_defaults() mutableCopy];
    if (NSDictionary* saved = read_object(data_file(@"config.json"))) [c addEntriesFromDictionary:saved];  // (others kept)
    return c;
}

inline bool write_config(NSDictionary* c) { return write_json(data_file(@"config.json"), c, true); }

inline NSString* setting(NSString* name, NSString* fallback) {
    NSDictionary* d = read_object(data_file(@"config.json"));
    id v = d[name];
    return v && v != NSNull.null ? str(v) : fallback;
}

}  // namespace dime
