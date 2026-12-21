// See frontend.h. The functions keep upstream's names and order (cpp/tip/text_service.cpp) so its changes can be
// followed here; what macOS has no counterpart for is noted where upstream does it.
#include "frontend.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <tuple>

#include "util.h"

namespace sz {

namespace {

constexpr double SHIFT_TAP_S = 0.5;    // holding Shift longer than this is not a tap
constexpr double DOUBLE_CTRL_S = 0.4;  // two Control taps this close together: 框選查詢

bool printable(char32_t ch) { return ch >= 0x20 && ch < 0x7f; }

const char* special_of(const KeyEvent& k) {
    switch (k.special) {
        case KeyEvent::Back: return "BACK";
        case KeyEvent::Delete: return "DEL";
        case KeyEvent::Return: return "ENTER";
        case KeyEvent::Escape: return "ESC";
        case KeyEvent::Left: return "LEFT";
        case KeyEvent::Right: return "RIGHT";
        case KeyEvent::Up: return "UP";
        case KeyEvent::Down: return "DOWN";
        case KeyEvent::Home: return "HOME";
        case KeyEvent::End: return "END";
        case KeyEvent::PageUp: return "PGUP";
        case KeyEvent::PageDown: return "PGDN";
        case KeyEvent::Tab: return "TAB";
        default: return nullptr;
    }
}

// UTF-16 offset of the code point at `index` (the engine counts code points)
int utf16_offset(const std::u16string& w, int index) {
    int pos = 0;
    for (int k = 0; k < index && pos < static_cast<int>(w.size()); ++k)
        pos += (w[pos] >= 0xD800 && w[pos] < 0xDC00) ? 2 : 1;
    return pos;
}

std::string one(char32_t ch) { return to_utf8(ustr(1, ch)); }

}  // namespace

std::u16string utf16(const std::string& s) {
    std::u16string w;
    for (char32_t c : from_utf8(s)) {
        if (c >= 0x10000) {
            c -= 0x10000;
            w.push_back(static_cast<char16_t>(0xD800 + (c >> 10)));
            w.push_back(static_cast<char16_t>(0xDC00 + (c & 0x3FF)));
        } else {
            w.push_back(static_cast<char16_t>(c));
        }
    }
    return w;
}

std::string utf8(const std::u16string& w) {
    ustr u;
    for (size_t i = 0; i < w.size(); ++i) {
        char32_t c = w[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < w.size()) c = 0x10000 + ((c - 0xD800) << 10) + (w[++i] - 0xDC00);
        u.push_back(c);
    }
    return to_utf8(u);
}

bool parse_hotkey(const std::string& text, int& fn, char& key, bool& ctrl, bool& alt, bool& shift, bool& cmd) {
    fn = 0;
    key = 0;
    ctrl = alt = shift = cmd = false;
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t plus = text.find('+', pos);
        std::string part = text.substr(pos, plus == std::string::npos ? std::string::npos : plus - pos);
        pos = plus == std::string::npos ? text.size() + 1 : plus + 1;
        if (part == "Ctrl") ctrl = true;
        else if (part == "Alt") alt = true;
        else if (part == "Shift") shift = true;
        else if (part == "Win") cmd = true;  // (⌘)
        else if (fn || key) return false;  // (two keys)
        else if (part.size() == 1 && ((part[0] >= 'A' && part[0] <= 'Z') || (part[0] >= '0' && part[0] <= '9')))
            key = part[0];
        else if (part.size() >= 2 && part.size() <= 3 && part[0] == 'F') {
            int n = std::atoi(part.c_str() + 1);
            if (n < 1 || n > 12) return false;
            fn = n;
        } else {
            return false;
        }
    }
    if (cmd && !fn) return false;  // (⌘ + a letter or digit: the app's shortcut)
    if (ctrl && !alt && !shift && !cmd && fn >= 1 && fn <= 8) {  // (macOS's own: ⌘ + the same F key instead)
        ctrl = false;
        cmd = true;
    }
    if (alt && !ctrl && fn == 4) return false;  // (Alt+F4: never ours, as the settings refuse it)
    if (ctrl && !alt && !shift && key && std::string("CVXZYAS").find(key) != std::string::npos)
        return false;  // (copy, paste, cut, undo, redo, select all, save: as the settings refuse them)
    return (fn || key) && (ctrl || alt || cmd);
}

Frontend::Frontend(EngineHost* host, ImeClient& client, ImeView& view, ImeMode& mode,
                   std::function<void(std::function<void()>)> later)
    : host_(host), client_(client), view_(view), mode_(mode), later_(std::move(later)) {
    open_session();
}

Frontend::~Frontend() {
    // (its Composer goes under the engine's lock; a warm-up still queued keeps the Session and finds none)
    if (host_ && session_) host_->close(*session_);
}

void Frontend::open_session() {
    if (host_ && !session_) session_ = std::shared_ptr<EngineHost::Session>(host_->open().release());
}

void Frontend::set_host(EngineHost* host) {
    if (host_) return;
    host_ = host;
    open_session();
}

// ---- activation (text_service.cpp ActivateEx / Deactivate / leave_field) ------------------------------------------

void Frontend::activate(bool switched_to) {
    // the settings, and the engine warmed up before the first key
    Json req = Json::object();
    req["op"] = Json("state");
    Json reply;
    if (ask(req, reply)) read_reply(reply);
    // 開啟時的模式 (a setting): English from the start if so - when the user chose the input method (on Windows
    // as it is switched to in a program; here every field shares the mode, so not on each change of field)
    if (switched_to) {
        mode_.english = cfg_.start_mode == "english";
        // 日文 (#36): 純日文 or 中日混打 from the start
        mode_.japanese = (cfg_.start_mode == "ja_only" || cfg_.start_mode == "ja_mixed") && cfg_.ja_enabled;
        if (mode_.japanese) mode_.ja_mixed = cfg_.start_mode == "ja_mixed";
    }
}

void Frontend::leave() {
    // the focus went to another text field: what was being typed stays where it is, as shown
    if (marked_ && !state_.composition.empty()) {
        client_.insert(state_.composition);
        marked_ = false;
        reset_engine();
    } else if (state_.symbol_page >= 0 || state_.fill_open) {
        close_symbols();  // (opened with nothing typed: no composition to end)
    } else if (!state_.composition.empty()) {
        reset_engine();
    }
    sent_text_.clear();  // (接續前文選字: the next sentence starts afresh, as upstream drops its sent range here)
    view_.hide();
}

void Frontend::reset_engine() {
    Json req = Json::object();
    req["op"] = Json("reset");
    Json reply;
    if (ask(req, reply)) read_reply(reply);
    else state_ = ImeState{};
}

// ---- keys (text_service.cpp test_key_down, key_down, key_up) -----------------------------------------------------

bool Frontend::is_script_key(const KeyEvent& k) const {
    // 簡體輸出 (#32): only when the user ticked 快捷鍵, the key with exactly its modifiers
    if (!cfg_.simplified_hotkey || (!cfg_.script_fn && !cfg_.script_key)) return false;
    bool same_key = cfg_.script_fn ? (k.special == KeyEvent::Fn && k.fn == cfg_.script_fn)
                                   : (k.special == KeyEvent::None && k.key && std::toupper(k.key) == cfg_.script_key);
    return same_key && k.control == cfg_.script_ctrl && k.option == cfg_.script_alt && k.shift == cfg_.script_shift &&
           k.command == cfg_.script_cmd;
}

bool Frontend::is_hotkey(const ImeSettings::Hotkey& h, const KeyEvent& k) const {
    bool same_key = h.fn ? (k.special == KeyEvent::Fn && k.fn == h.fn)
                         : (h.key && k.special == KeyEvent::None && k.key && std::toupper(k.key) == h.key);
    return same_key && k.control == h.ctrl && k.option == h.alt && k.shift == h.shift && k.command == h.cmd;
}

const char* Frontend::ja_key(const KeyEvent& k) const {
    // 日文 (#36): only with 日文輸入 on (off: every one of them is the app's); the kana locks only on the Japanese side
    if (!cfg_.ja_enabled) return nullptr;
    if (is_hotkey(cfg_.ja_switch, k)) return "switch";
    if (!mode_.japanese) return nullptr;
    if (is_hotkey(cfg_.ja_hira, k)) return "hira";
    if (is_hotkey(cfg_.ja_kata, k)) return "kata";
    if (is_hotkey(cfg_.ja_auto, k)) return "auto";
    return nullptr;
}

void Frontend::switch_side() {
    // 中文／日文切換 (#36): what is typed on the side left is sent first; each side keeps its own mode (英 stays 英)
    if (state_.symbol_page >= 0 || state_.fill_open) close_symbols();
    Json req = Json::object();
    if (mode_.japanese) {
        if (mode_.ja_mixed && !state_.composition.empty()) {  // (中日混打's text is the Chinese composer's: sent first)
            Json flush = Json::object();
            flush["op"] = Json("flush");
            flush["esc"] = Json(false);
            call(flush);
        }
        req["op"] = Json("ja_flush");  // (the kana lock goes back to 自動 there)
        call(req);
        mode_.japanese = false;
    } else {
        if (!state_.composition.empty()) {
            req["op"] = Json("flush");
            req["esc"] = Json(false);
            call(req);
        }
        mode_.japanese = true;  // (in the Japanese side's last mode: 中日混打 the first time - 目標 9)
    }
    show_mode(mode_.japanese ? (mode_.ja_mixed ? u"中日" : u"日") : mode_.english ? u"英" : u"中");
}

void Frontend::toggle_ja_mode() {
    // Shift on the Japanese side (目標 9): 中日混打 <-> 純日文, what is typed in the mode left sent first
    if (state_.symbol_page >= 0 || state_.fill_open) close_symbols();
    if (!state_.composition.empty()) {
        Json req = Json::object();
        if (mode_.ja_mixed) {  // (the Chinese composer's text)
            req["op"] = Json("flush");
            req["esc"] = Json(false);
        } else {  // (the Japanese composer's: sent as the screen shows it, the list closed first - findings #163)
            req["op"] = Json("ja_flush");
            req["keep_lock"] = Json(true);  // (the kana lock holds in both modes)
        }
        call(req);
    }
    mode_.ja_mixed = !mode_.ja_mixed;
    show_mode(mode_.ja_mixed ? u"中日" : u"日");
}

void Frontend::set_kana_lock(const std::string& lock) {
    // the kana lock (Ctrl+F6 / F7 / F8, or the input menu): only on the Japanese side
    if (!mode_.japanese) return;
    Json req = Json::object();
    req["op"] = Json("ja_kana");
    req["lock"] = Json(lock);
    call(req);
}

void Frontend::back_to_chinese() {
    mode_.japanese = false;
    show_mode(mode_.english ? u"英" : u"中");
}

bool Frontend::is_width_key(const KeyEvent& k) const {
    // Shift+Space switches 全形／半形
    return k.ch == U' ' && k.special == KeyEvent::None && k.shift && !k.control && !k.option && !k.command;
}

bool Frontend::test_key_down(const KeyEvent& k) {
    if (!host_ || !session_) return false;  // (the engine still loading: keys go to the app)
    // (Windows' 遊戲中 Shift 交給遊戲 and the keyboard turned off by the system have no counterpart here; macOS
    // turns input methods off in password fields itself)
    shift_alone_ = false;  // (any key between Shift's down and up: no tap)
    state_.can_undo = false;  // the caret may have moved on
    paste_ready_ = false;
    // ⌘V while typing (#107): the clipboard's text goes in at the caret, by the engine - an app pasting into the text
    // being typed puts it anywhere or nowhere (Windows: Ctrl+V; macOS pastes with ⌘V)
    if (paste_key(k)) {
        paste_ready_ = true;
        return true;
    }
    // ⌘ shortcuts are the app's - but 簡體輸出's and 日文's keys, ⌘ + an F key here (parse_hotkey)
    if (k.command && !is_script_key(k) && !ja_key(k)) return false;
    // 簡體輸出's key (#32), in 中 and 英 modes - not on the Japanese side (簡體 does not apply to Japanese, and its reply
    // is the Chinese composer's: the Japanese text shown would be wiped, findings #155)
    if (is_script_key(k) && !mode_.japanese) return true;
    if (ja_key(k)) return true;  // 日文 (#36): Ctrl+F2, and the kana locks on the Japanese side
    if (k.special == KeyEvent::Back && k.control && !k.option && !k.shift && !en() && !pure_ja() &&
        (!state_.composition.empty() || (state_.symbol_page >= 0 && !cfg_.symbols_stay_open) || state_.fill_open)) {
        // Ctrl+Backspace while typing (#86): the engine deletes the run of English, digits and marks before the caret
        // back to the Chinese - with nothing typed, in 英 mode and in 純日文 it stays the app's. (With 符號鍵盤選完不關 and
        // nothing typed, Backspace is the app's below, #49: Ctrl+Backspace too. Windows also looks for another key of a
        // shortcut held, #73; macOS reports the modifiers only)
        return true;
    }
    if (k.control || k.option) {
        // Ctrl + , . ; ' [ ] ...: their full-width marks, if that setting is on (not in 英 mode, nor in 純日文: its marks
        // come from the romaji table); every other combination is the app's shortcut
        return ctrl_punct_key(k) && !en() && !pure_ja();
    }
    if (is_width_key(k) && !pure_ja()) return true;  // (Shift+Space in 純日文: a space, below - #155)
    bool composing = !state_.composition.empty();
    if (pure_ja()) {
        // 日文 (#36): every key while Japanese is being typed (F6 / F7 / F8 only with their setting: off, they stay
        // the app's); with nothing typed the printable keys (a space too: a full-width one)
        if (composing) return !(k.special == KeyEvent::Fn && k.fn >= 6 && k.fn <= 8 && !cfg_.ja_fkeys);
        if (k.numpad || k.special != KeyEvent::None) return false;
        return printable(k.ch) && k.ch != U'`';  // (` with nothing typed is the app's: no symbol keyboard here - #157)
    }
    if (en()) {
        // text typed before switching still has to go out: the next key does it;
        // in 全形 mode every character is ours to type in full width
        return composing || (cfg_.full_width && printable(k.ch) && k.special == KeyEvent::None);
    }
    // every key means a symbol while the keyboard is up - but with 符號鍵盤選完不關 (#49) Backspace with nothing
    // typed is the app's (it deletes the symbol just sent)
    if (state_.symbol_page >= 0) return !(k.special == KeyEvent::Back && cfg_.symbols_stay_open && !composing);
    if (state_.fill_open) return true;  // ...and every key is 快速填入's while it is up (#21)
    if (composing) return true;
    if (k.numpad) return false;  // numpad always types plain digits
    if (k.special != KeyEvent::None) return false;
    if (k.ch == U' ') return cfg_.space == "full" || cfg_.full_width;  // a full-width space is ours to type
    return printable(k.ch);
}

bool Frontend::ctrl_punct_key(const KeyEvent& k) {
    // the keys with a Chinese mark: the engine's PUNCT_KEYS and PUNCT (engine/composer.py)
    static const std::u32string KEYS = U",.;<>?!:\"'[]{}()\\|_^";
    // ...but in a terminal Ctrl + [ ] \ ^ _ are control characters (Ctrl+[ is Esc)
    static const std::u32string CONTROL_KEYS = U"[]\\^_";
    if (!cfg_.ctrl_punct || !k.control || k.option || k.command || k.special != KeyEvent::None) return false;
    // (Windows also looks for another key held with it; macOS reports the modifiers only)
    char32_t ch = ctrl_mark_char(k);
    if (!ch || KEYS.find(ch) == std::u32string::npos) return false;
    return !(CONTROL_KEYS.find(ch) != std::u32string::npos && client_.in_terminal());
}

bool Frontend::paste_key(const KeyEvent& k) {
    // ⌘V alone (not with Shift, Option or Control) while Chinese is being typed, the symbol keyboard and 快速填入
    // closed: the engine puts the clipboard's text in (one line of up to 500 characters) or sends what is before the
    // caret with it (more) - #107. Several lines in a terminal stay the terminal's: it pastes them itself (it warns
    // first; a line break there is Enter). No text: the app's, as ever
    if (!k.command || k.key != 'v' || k.shift || k.option || k.control || k.special != KeyEvent::None) return false;
    if (en() || pure_ja() || state_.composition.empty() || state_.symbol_page >= 0 || state_.fill_open) return false;
    // (Windows also looks for another key of a shortcut held, lone_chord; macOS reports the modifiers only)
    if (!client_.clipboard_text(paste_text_) || paste_text_.empty()) return false;
    bool lines = paste_text_.find_first_of(u"\r\n") != std::u16string::npos;
    if (lines && (client_.in_terminal() || client_.embeds_terminal())) return false;
    return true;
}

char32_t Frontend::ctrl_mark_char(const KeyEvent& k) const {
    // #112 (Ctrl+1 went to the browser, no ！): Ctrl + 1 6 9 0 of the row of digits - not the number pad - without
    // Shift type what Ctrl + Shift + them does (！……（）); any other key its own character
    if (!k.shift && !k.numpad) {
        if (k.key == '1') return U'!';
        if (k.key == '6') return U'^';
        if (k.key == '9') return U'(';
        if (k.key == '0') return U')';
    }
    return k.ch;
}

bool Frontend::key_down(const KeyEvent& k) {
    ctrl_alone_ = false;  // (another key: no Control tap - text_service.cpp test_key_down)
    ctrl_tapped_at_ = 0;
    if (mode_.japanese && mode_.ja_mixed && !cfg_.ja_enabled) {
        // (日文輸入 turned off in the settings while in 中日混打: back to Chinese - the engine reads no romaji now)
        back_to_chinese();
    }
    if (!test_key_down(k)) return false;
    // ` held down: it repeats; with the symbol keyboard up a second ` would type a ` (` then Space opens 快速填入)
    if (k.key == '`' && !k.shift && k.repeat && state_.symbol_page >= 0) return true;
    if (is_script_key(k) && !mode_.japanese) {  // 簡體輸出 (#32): Traditional <-> Simplified, in 中 and 英 modes
        if (k.repeat) return true;  // (held down: once)
        Json req = Json::object();
        req["op"] = Json("simplified");
        call(req);
        show_mode(cfg_.simplified ? u"簡" : u"繁");
        return true;
    }
    if (const char* jk = ja_key(k)) {  // 日文 (#36)
        if (k.repeat) return true;  // (held down: once)
        std::string which = jk;
        if (which == "switch") {
            switch_side();
            return true;
        }
        Json req = Json::object();
        req["op"] = Json("ja_kana");
        req["lock"] = Json(which);
        call(req);
        show_mode(which == "hira" ? u"あ" : which == "kata" ? u"ア" : u"自動");
        return true;
    }
    if (paste_ready_) {  // ⌘V while typing (#107): the clipboard's text test_key_down just read
        paste_ready_ = false;
        Json req = Json::object();
        req["op"] = Json("paste");
        req["text"] = Json(utf8(paste_text_));
        call(req);
        return true;
    }
    if (ctrl_punct_key(k)) {
        // (it sends a mark at the caret: 接續前文選字's context checked first, #37)
        if (state_.composition.empty()) check_context();
        Json req = Json::object();
        req["op"] = Json("ctrl_punct");
        req["ch"] = Json(one(ctrl_mark_char(k)));
        call(req);
        return true;
    }
    Json req = Json::object();
    if (is_width_key(k) && !pure_ja()) {
        req["op"] = Json("full_width");
        call(req);
        show_mode(cfg_.full_width ? u"全形" : u"半形");
        return true;
    }
    if (pure_ja()) {  // 純日文 (#36): to the engine's Japanese composer
        // (a new sentence: is what was sent still before the caret? else its context goes - #37, findings #177)
        if (state_.composition.empty()) check_context();
        req["op"] = Json("key");
        req["ja"] = Json(true);
        const char* special = special_of(k);
        if (k.special == KeyEvent::Left && k.shift)
            special = "SLEFT";
        else if (k.special == KeyEvent::Right && k.shift)
            special = "SRIGHT";
        else if (k.special == KeyEvent::Fn && k.fn >= 6 && k.fn <= 8)
            special = k.fn == 6 ? "F6" : k.fn == 7 ? "F7" : "F8";
        else if (k.special == KeyEvent::Tab && k.shift)
            special = "STAB";
        if (special)
            req["special"] = Json(std::string(special));
        else if (k.special == KeyEvent::None && printable(k.ch))
            req["ch"] = Json(one(k.ch));
        else
            return !state_.composition.empty();  // swallow other keys mid-composition
        bool handled = call(req);
        if (state_.ja_off) {
            // (日文輸入 turned off in the settings, or no data: what was typed went out; back to Chinese, and this key
            // typed there - findings #156)
            back_to_chinese();
            return key_down(k);
        }
        return handled;
    }
    if (en()) {
        // first key after switching to English with text still being typed: send that text, plus the
        // character of this key
        if (state_.composition.empty()) check_context();  // (a full-width character sent: as ctrl_punct, #37)
        req["op"] = Json("flush");
        req["esc"] = Json(k.special == KeyEvent::Escape);
        if (k.special == KeyEvent::None && printable(k.ch)) req["ch"] = Json(one(k.ch));
        call(req);
        return true;
    }
    bool picking = !state_.candidates.empty() && k.numpad && k.ch >= U'0' && k.ch <= U'9';
    if (k.numpad && !picking && !state_.composition.empty() && printable(k.ch)) {
        // numpad keys join the text being typed (as themselves, never zhuyin);
        // with the candidate list up, its digits pick like the top-row ones
        req["op"] = Json("literal");
        req["ch"] = Json(one(k.ch));
        call(req);
        return true;
    }
    if (state_.composition.empty()) check_context();  // (a new sentence: 接續前文選字's context still there? #37)
    const char* special = special_of(k);
    req["op"] = Json("key");
    if (special) {
        req["special"] = Json(std::string(k.special == KeyEvent::Tab && k.shift       ? "STAB"
                                          : k.special == KeyEvent::Back && k.control ? "CTRL_BACK"  // (#86)
                                                                                     : special));
    } else if (printable(k.ch)) {
        req["ch"] = Json(one(k.ch));
        req["caps"] = Json(k.caps);
    } else {
        return !state_.composition.empty();  // swallow other keys mid-composition
    }
    return call(req);
}

void Frontend::modifiers(bool shift, bool control, bool option, bool command, double time) {
    // a Shift tap (down and quickly up, nothing else pressed) switches Chinese/English: switched right here,
    // the Shift key-up goes on to the app
    bool other = control || option || command;  // (⌃⇧ / ⌥⇧ / ⌘⇧ are shortcuts: no tap)
    // 框選查詢: Control tapped twice, nothing else pressed (text_service.cpp test_key_down, key_up)
    if ((shift && !shift_down_) || option || command) {
        ctrl_alone_ = false;
        ctrl_tapped_at_ = 0;
    }
    if (control && !ctrl_down_) {
        ctrl_down_ = true;
        if (!shift && !option && !command) {
            ctrl_alone_ = true;
            ctrl_down_at_ = time;
        }
    } else if (!control && ctrl_down_) {
        ctrl_down_ = false;
        if (ctrl_alone_ && cfg_.lookup && time - ctrl_down_at_ < SHIFT_TAP_S) {
            if (ctrl_tapped_at_ > 0 && time - ctrl_tapped_at_ < DOUBLE_CTRL_S) {
                ctrl_tapped_at_ = 0;
                client_.open_lookup();
            } else {
                ctrl_tapped_at_ = time;
            }
        }
        ctrl_alone_ = false;
    }
    if (shift && !shift_down_) {
        shift_down_ = true;
        shift_alone_ = cfg_.shift_toggle && !other;
        shift_down_at_ = time;
    } else if (!shift && shift_down_) {
        shift_down_ = false;
        // (on the Japanese side Shift switches 中日混打 <-> 純日文 - #36 目標 9)
        if (shift_alone_ && !other && time - shift_down_at_ < SHIFT_TAP_S && host_ && session_) {
            if (mode_.japanese) toggle_ja_mode();
            else toggle_mode();
        }
        shift_alone_ = false;
    } else if (other) {
        shift_alone_ = false;
    }
}

// ---- talking to the engine -----------------------------------------------------------------------------------------

bool Frontend::ask(const Json& request, Json& reply) {
    if (!host_ || !session_) return false;
    reply = host_->handle(*session_, request);
    if (later_) {  // (replied: the time before the next key reads what was just sent, #41)
        std::shared_ptr<EngineHost::Session> s = session_;
        EngineHost* host = host_;
        later_([host, s] { host->warm(*s); });
    } else {
        host_->warm(*session_);
    }
    return reply.is_object() && !reply.get("error");
}

void Frontend::read_reply(const Json& r) {
    auto str = [&](const char* k) {
        auto* v = r.get(k);
        return v && v->is_string() ? v->as_string() : std::string();
    };
    auto num = [&](const char* k, int def) {
        auto* v = r.get(k);
        return v && v->is_number() ? static_cast<int>(v->as_number()) : def;
    };
    ImeState s;
    s.composition = utf16(str("composition"));
    s.cursor = utf16_offset(s.composition, num("cursor", 0));
    if (auto* c = r.get("candidates"); c && c->is_array())
        for (auto& item : c->items())
            if (item.is_string()) s.candidates.push_back(utf16(item.as_string()));
    s.cand_index = num("cand_index", 0);
    s.cand_page = num("cand_page", 0);
    s.cand_pages = num("cand_pages", 1);
    if (std::string labels = str("cand_labels"); !labels.empty()) s.cand_labels = utf16(labels);
    s.cand_per_line = std::max(1, num("cand_per_line", 1));
    if (auto* e = r.get("cand_expanded"); e && e->is_bool() && e->as_bool()) {
        s.cand_expanded = true;
        if (auto* g = r.get("cand_grid"); g && g->is_array())
            for (auto& item : g->items())
                if (item.is_string()) s.cand_grid.push_back(utf16(item.as_string()));
        s.cand_grid_index = num("cand_grid_index", 0);
        s.cand_first = num("cand_first", 0);
    }
    s.hint = utf16(str("hint"));
    s.zhuyin_tip = utf16(str("zhuyin_tip"));
    s.zhuyin_tip_at = utf16_offset(s.composition, num("zhuyin_tip_at", 0));
    if (auto* rp = r.get("replacements"); rp && rp->is_array())
        for (auto& item : rp->items())
            if (item.is_string()) s.replacements.push_back(utf16(item.as_string()));
    s.repl_index = num("repl_index", -1);
    s.symbol_page = num("symbol_tab", num("symbol_page", -1));  // (symbol_tab: the page past the built-in three, #127)
    if (auto* f = r.get("fill"); f && f->is_object()) {
        s.fill_open = true;
        if (auto* t = f->get("typed"); t && t->is_string()) s.fill_typed = utf16(t->as_string());
        if (auto* items = f->get("items"); items && items->is_array())
            for (auto& row : items->items())
                if (row.is_array() && row.items().size() == 2 && row.items()[0].is_string() &&
                    row.items()[1].is_string())
                    s.fill_items.emplace_back(utf16(row.items()[0].as_string()), utf16(row.items()[1].as_string()));
        if (auto* i = f->get("index"); i && i->is_number()) s.fill_index = static_cast<int>(i->as_number());
    }
    s.symbol_cursor = num("symbol_cursor", 0);
    for (auto [key, list] : {std::pair{"symbol_names", &s.symbol_names}, std::pair{"symbol_keys", &s.symbol_keys}})
        if (auto* v = r.get(key); v && v->is_array())
            for (auto& item : v->items()) list->push_back(item.is_string() ? utf16(item.as_string()) : std::u16string());
    auto* u = r.get("can_undo");
    s.can_undo = u && u->is_bool() && u->as_bool();
    auto* off = r.get("ja_off");  // 日文 (#36)
    s.ja_off = off && off->is_bool() && off->as_bool();
    if (std::string lock = str("kana_lock"); !lock.empty()) s.kana_lock = lock;
    state_ = std::move(s);
    if (auto* c = r.get("cfg"); c && c->is_object()) {
        auto flag = [&](const char* k, bool def) {
            auto* v = c->get(k);
            return v && v->is_bool() ? v->as_bool() : def;
        };
        auto text = [&](const char* k, const char* def) {
            auto* v = c->get(k);
            return v && v->is_string() ? v->as_string() : std::string(def);
        };
        auto number = [&](const char* k, int def) {
            auto* v = c->get(k);
            return v && v->is_number() ? static_cast<int>(v->as_number()) : def;
        };
        cfg_.shift_toggle = flag("shift_toggle", true);
        cfg_.start_mode = text("start_mode", "mixed");
        cfg_.space = text("space", "half");
        cfg_.full_width = flag("full_width", false);
        cfg_.ctrl_punct = flag("ctrl_full_punct", true);
        cfg_.cand_font = text("cand_font", "");
        cfg_.cand_font_size = number("cand_font_size", 18);
        cfg_.simplified = flag("simplified", false);
        cfg_.simplified_hotkey = flag("simplified_hotkey", false);
        if (!parse_hotkey(text("simplified_key", "Ctrl+F1"), cfg_.script_fn, cfg_.script_key, cfg_.script_ctrl,
                          cfg_.script_alt, cfg_.script_shift, cfg_.script_cmd))
            cfg_.script_fn = 0, cfg_.script_key = 0;  // (not a key: no key at all)
        cfg_.symbols_stay_open = flag("symbols_stay_open", false);
        cfg_.lookup = flag("lookup", true);
        // 日文 (#36): on, and its keys (a key that does not parse: none)
        cfg_.ja_enabled = flag("ja_enabled", false);
        cfg_.ja_fkeys = flag("ja_fkeys", true);
        for (auto [key, def, hk] : {std::tuple{"ja_switch_key", "Ctrl+F2", &cfg_.ja_switch},
                                    std::tuple{"ja_hira_key", "Ctrl+F6", &cfg_.ja_hira},
                                    std::tuple{"ja_kata_key", "Ctrl+F7", &cfg_.ja_kata},
                                    std::tuple{"ja_auto_key", "Ctrl+F8", &cfg_.ja_auto}})
            if (!parse_hotkey(text(key, def), hk->fn, hk->key, hk->ctrl, hk->alt, hk->shift, hk->cmd)) hk->fn = 0, hk->key = 0;
        if (auto* a = c->get("appearance")) cfg_.appearance = *a;
        cfg_.appearance_dir = text("appearance_dir", "");
    }
}

bool Frontend::call(Json request) {
    // 中日混打 (#36): every request to the Chinese composer (and a kana lock) says whether that mode is on - the engine
    // reads the letters as romaji then
    if (!request.get("ja")) request["ja_mixed"] = Json(mode_.japanese && mode_.ja_mixed);
    Json reply;
    if (!ask(request, reply)) {
        // the engine failed: leave what is on screen and let keys through
        if (marked_ && !state_.composition.empty()) client_.insert(state_.composition);
        marked_ = false;
        state_ = ImeState{};
        view_.hide();
        return false;
    }
    read_reply(reply);
    if (state_.ja_off && mode_.japanese && mode_.ja_mixed && !request.get("ja")) {
        // (中日混打 not possible - no Japanese data: the key was typed as Chinese's; the mode follows - findings #171)
        back_to_chinese();
    }
    auto* commit = reply.get("commit");
    sync(commit && commit->is_string() ? utf16(commit->as_string()) : std::u16string());
    auto* handled = reply.get("handled");
    return !handled || !handled->is_bool() || handled->as_bool();
}

void Frontend::sync(const std::u16string& commit) {
    // text_service.cpp set_text + place_ui: the text sent goes in place of the composition, then the composition
    // (if any) is shown again after it
    if (!commit.empty()) {
        engine_context_ = true;  // (接續前文選字, #37: checked at each sentence's first key from now on)
        client_.insert(commit);
        sent_text_ = commit;
        marked_ = false;
    }
    if (!state_.composition.empty()) {
        client_.set_marked(state_.composition, state_.cursor);
        marked_ = true;
    } else if (marked_) {
        client_.set_marked(u"", 0);
        marked_ = false;
    }
    view_.update(state_, cfg_);
}

void Frontend::check_context() {
    // 接續前文選字 (#37): the engine reads what it just sent before the next sentence; at each sentence's first key,
    // while it may hold that text, the text right before the caret must still be it (in the same field), line
    // breaks after it allowed (Enter pressed in a document: the next line goes on from it) - the caret moved, text
    // pasted or changed, a message sent (the box emptied): the engine is told to drop it.
    if (!engine_context_) return;
    int same = -1;  // -1: the app did not tell (then it counts as changed)
    if (!sent_text_.empty()) {
        // line breaks allowed between the text sent and the caret - not after a lone mark sent (Ctrl+. after a
        // sentence): any paragraph ending in 。 would pass
        auto word_char = [](char16_t ch) {
            return (ch >= u'0' && ch <= u'9') || (ch >= u'A' && ch <= u'Z') || (ch >= u'a' && ch <= u'z') ||
                   (ch >= 0x3041 && ch <= 0x30FF) || (ch >= 0x3105 && ch <= 0x312F) ||
                   (ch >= 0x3400 && ch <= 0x9FFF) || (ch >= 0xF900 && ch <= 0xFAFF) ||
                   (ch >= 0xD800 && ch <= 0xDFFF) ||  // (a character beyond the BMP: Han of the extensions)
                   (ch >= 0xFF10 && ch <= 0xFF19) || (ch >= 0xFF21 && ch <= 0xFF3A) || (ch >= 0xFF41 && ch <= 0xFF5A);
        };
        bool words = std::any_of(sent_text_.begin(), sent_text_.end(), word_char);
        const int breaks = words ? 8 : 0;
        std::u16string text;
        if (client_.text_before_caret(static_cast<int>(sent_text_.size()) + breaks, text)) {
            // (\r \n, \v, the Unicode line and paragraph separators)
            size_t end = text.find_last_not_of(u"\r\n\v  ");
            text = end == std::u16string::npos ? std::u16string() : text.substr(0, end + 1);
            same = text.size() >= sent_text_.size() &&
                           text.compare(text.size() - sent_text_.size(), sent_text_.size(), sent_text_) == 0
                       ? 1
                       : 0;
        }
    }
    if (same == 1) return;
    engine_context_ = false;
    Json req = Json::object();
    req["op"] = Json("context_lost");
    Json reply;
    if (ask(req, reply)) read_reply(reply);  // (a changed config.json rides on the first reply)
}

// ---- the windows' clicks (text_service.cpp pick_candidate ...) -------------------------------------------------------

void Frontend::pick_candidate(int index) {
    // (the key of that place on the page: the list's keys may be letters, ten of them - #23)
    if (index < 0 || index >= static_cast<int>(state_.cand_labels.size())) return;
    Json req = Json::object();
    req["op"] = Json("key");
    req["ch"] = Json(utf8(std::u16string(1, state_.cand_labels[index])));
    if (pure_ja()) req["ja"] = Json(true);  // (日文 #36: the Japanese composer's list)
    call(req);
}

void Frontend::pick_fill(int index) {
    if (index < 0) return;
    Json req = Json::object();
    req["op"] = Json("pick_fill");
    req["index"] = Json(index);
    call(req);
}

void Frontend::pick_candidate_at(int index) {
    if (index < 0) return;
    Json req = Json::object();
    req["op"] = Json("pick_at");
    req["index"] = Json(index);
    call(req);
}

void Frontend::candidates_op(const char* op) {
    // expand: as → would (the list spreads out); fold: back to the list
    Json req = Json::object();
    if (std::string(op) == "expand") {
        req["op"] = Json("key");
        req["special"] = Json("RIGHT");
        if (pure_ja()) req["ja"] = Json(true);  // (日文 #36: its list does not spread out; → is the next one)
    } else {
        req["op"] = Json("fold");
    }
    call(req);
}

void Frontend::pick_replacement(int index) {
    // clicked: ↑ into the bar, → to it, Enter
    if (index < 0) return;
    Json req = Json::object();
    req["op"] = Json("key");
    if (state_.repl_index < 0) {
        req["special"] = Json("UP");
        call(req);
    }
    for (int k = std::max(state_.repl_index, 0); k < index; ++k) {
        req["special"] = Json("RIGHT");
        call(req);
    }
    for (int k = state_.repl_index; k > index; --k) {
        req["special"] = Json("LEFT");
        call(req);
    }
    req["special"] = Json("ENTER");
    call(req);
}

void Frontend::symbol_key(char key) {
    Json req = Json::object();
    req["op"] = Json("key");
    req["ch"] = Json(std::string(1, key));
    call(req);
}

void Frontend::symbol_page(int page) {
    int pages = static_cast<int>(state_.symbol_names.size());  // (符號鍵盤自訂, #69: as many as are shown)
    if (pages <= 0) return;
    int steps = ((page - state_.symbol_page) % pages + pages) % pages;
    for (int k = 0; k < steps; ++k) {
        Json req = Json::object();
        req["op"] = Json("key");
        req["special"] = Json("PGDN");
        call(req);
    }
}

void Frontend::close_symbols() {
    Json req = Json::object();
    req["op"] = Json("close_symbols");
    Json reply;
    if (ask(req, reply)) read_reply(reply);
    view_.update(state_, cfg_);
}

// ---- Chinese / English ---------------------------------------------------------------------------------------------

void Frontend::show_mode(const std::u16string& text) {
    // under the line: right after the caret, what is typed next came out behind it (beside the caret as
    // before while the candidates, the zhuyin under the keys or the symbol keyboard are there already)
    bool below = state_.candidates.empty() && state_.zhuyin_tip.empty() && state_.symbol_page < 0;
    view_.show_mode(text, below);
}

void Frontend::toggle_mode() {
    if (mode_.japanese) {
        // 日文 (#36): the input menu's 中／英 on the Japanese side goes back to Chinese, as Ctrl+F2 does - never a silent
        // flip of the Chinese side's 中／英 meanwhile (findings #158)
        switch_side();
        return;
    }
    if (state_.symbol_page >= 0 || state_.fill_open) close_symbols();
    mode_.english = !mode_.english;
    show_mode(mode_.english ? u"英" : u"中");
}

void Frontend::toggle_full_width() {
    Json req = Json::object();
    req["op"] = Json("full_width");
    call(req);
    show_mode(cfg_.full_width ? u"全形" : u"半形");
}

void Frontend::toggle_simplified() {
    Json req = Json::object();
    req["op"] = Json("simplified");
    call(req);
    show_mode(cfg_.simplified ? u"簡" : u"繁");
}

}  // namespace sz
