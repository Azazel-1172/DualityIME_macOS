#include "config.h"

namespace sz {

const Json& Config::defaults() {
    static const Json d = [] {
        Json j = Json::object();
        j["autocorrect"] = Json(false);      // 注音自動校正: keys next to the right one, parts out of order, a key typed twice
        j["long_sentence"] = Json(true);     // 長句選字加強: the language model (data/lm.bin) judges the whole run of Chinese
        j["lm_context"] = Json(true);        // 接續前文選字 (#37): ...after reading what was just sent (long_sentence only)
        j["lm_model"] = Json("light");       // 選字模型 (#41): "light" (data/lm.bin), "plus" (lm_plus.bin), "max" (lm_max.bin)
        j["lm_context_len_plus"] = Json(64); // ...the context plus reads, 32 or 64 characters (light: 32 always)
        j["lm_context_len_max"] = Json(64);  // ...the same for max
        j["punctuation"] = Json("half");     // "half": , . ?   "full": ，。？
        j["space"] = Json("half");           // "half" or "full" (　) when typing a space on its own
        j["punct_follow"] = Json(false);     // 標點跟著前面的字 (#112): a mark's width by the text before it, not "punctuation":
        j["punct_after_zh"] = Json("full");  // ...after Chinese (簡體 and 注音文 too)
        j["punct_after_en"] = Json("half");  // ...after English and digits (one joined to them on both sides: half always)
        j["punct_after_ja"] = Json("full");  // ...after Japanese (full: its own 、。？！)
        j["full_width"] = Json(false);       // 全形 mode (Shift+Space)
        j["ctrl_full_punct"] = Json(true);   // Ctrl + a punctuation key types its full-width mark (Ctrl+, -> ，); a new name, see engine/config.py
        j["symbols_stay_open"] = Json(false);  // 符號鍵盤選完不關 (#49): the symbol keyboard stays open, Esc / × close it
        j["preview"] = Json("keys_hint");    // unfinished syllable shows "keys" (su), the keys with "keys_hint" (ㄋㄧ under them) or "zhuyin" (ㄋㄧ)
        j["shift_toggle"] = Json(true);      // tapping Shift switches Chinese / English
        j["start_mode"] = Json("mixed");     // switching to the IME starts in "mixed" (中英混打) or "english"
        j["completion"] = Json(true);        // Tab completion suggestions
        j["remember_words"] = Json(true);    // remember English words and e-mail addresses typed
        j["forget_words"] = Json(0);         // bumped by the settings tool to clear the typing memory (全部清除)
        j["forget_emails"] = Json(0);        // ...and this one too to clear the remembered e-mail addresses
        j["forget_list"] = Json::array();    // 記憶清單 (#65): rows deleted in the settings, applied once
        j["import_memory"] = Json(0);        // bumped by the settings tool after it put import-memory.json next to user.json
        j["lookup"] = Json(true);            // 框選查詢: select text, tap Ctrl twice
        j["lookup_size"] = Json("small");    // its window: "small", "medium", "large"
        j["game_keys"] = Json(true);         // 遊戲中 Shift 交給遊戲 (#31): in games keys go straight through, but in a text box
        j["cand_font"] = Json("Microsoft JhengHei UI");
        j["cand_font_size"] = Json(18);
        j["cand_per_row"] = Json(1);         // 1 = vertical list, 9 = one row (written on with cand_layout)
        j["cand_layout"] = Json("");         // "column", "row", "grid"; "" = by cand_per_row (candlayout.h, #23)
        j["cand_keys"] = Json("123456789");  // the candidate keys, one of cand_key_sets()
        j["cand_columns"] = Json(0);         // the grid's columns: 3, 4, 5, or 0 = by the keys
        j["appearance"] = Json::object();    // 自訂外觀 (#22): the IME's colors and photos; {} = the default look
        j["simplified"] = Json(false);       // 簡體輸出 (#32): shown and sent in Simplified characters
        j["simplified_hotkey"] = Json(false);  // ...switched with simplified_key too (off: the key goes to the program)
        j["simplified_key"] = Json("Ctrl+F1");
        // 日文 (#36): off by default; engine/config.py has the same names and values
        j["ja_enabled"] = Json(false);
        j["ja_switch_key"] = Json("Ctrl+F2");
        j["ja_hira_key"] = Json("Ctrl+F6");
        j["ja_kata_key"] = Json("Ctrl+F7");
        j["ja_auto_key"] = Json("Ctrl+F8");
        j["ja_fkeys"] = Json(true);
        j["ja_space_convert"] = Json(false);
        j["ja_predict"] = Json(true);
        j["ja_lm"] = Json(true);  // (長句選字加強 of the Japanese side, plan 7)
        j["ja_lm_context"] = Json(true);  // (參考剛送出的字 of the Japanese side, #89)
        return j;
    }();
    return d;
}

Config::Config(const std::wstring& path) : path_(path), values_(defaults()) { reload_if_changed(); }

static bool same_type(const Json& value, const Json& def) {
    // isinstance(v, type(DEFAULTS[k])): bool counts as an int in Python
    if (def.is_bool()) return value.is_bool();
    if (def.is_number()) return value.is_number() ? (def.is_int() ? value.is_int() : true) : value.is_bool();
    return value.type() == def.type();
}

bool Config::reload_if_changed() {
    if (path_.empty()) return false;
    long long mtime = 0;
    bool exists = file_mtime(path_, mtime);
    if (exists == exists_ && (!exists || mtime == mtime_)) return false;
    exists_ = exists;
    mtime_ = mtime;
    Json values = defaults();
    std::string text;
    if (exists && read_file(path_, text)) {
        bool ok = false;
        Json data = Json::parse(text, &ok);
        if (ok && data.is_object())
            for (auto& [k, v] : data.members())
                if (auto* def = defaults().get(k); def && same_type(v, *def))
                    values[k] = v.is_bool() && def->is_number() ? Json(v.as_bool() ? 1 : 0) : v;
    }
    values_ = std::move(values);
    return true;
}

void Config::set(const std::string& key, Json value) { values_[key] = std::move(value); }

void Config::save(const std::string& key, Json value) {
    values_[key] = value;
    if (path_.empty() || keep_file_) return;
    Json data = Json::object();
    std::string text;
    if (read_file(path_, text)) {
        bool ok = false;
        Json old = Json::parse(text, &ok);
        if (ok && old.is_object()) data = std::move(old);
    }
    data[key] = std::move(value);
    if (write_file_atomic(path_, data.dump(2))) {
        exists_ = file_mtime(path_, mtime_);
    }
}

const Json& Config::get(const std::string& key) const {
    static const Json none;
    auto* v = values_.get(key);
    return v ? *v : none;
}

std::vector<std::string> Config::strings(const std::string& key) const {
    std::vector<std::string> out;
    for (auto& v : get(key).items())
        if (v.is_string()) out.push_back(v.as_string());
    return out;
}

}  // namespace sz
