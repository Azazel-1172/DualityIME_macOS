// The input method's front end on macOS: takes the keys, keeps the text being typed (marked text) in the app,
// and says what the windows show. What the keys mean is the engine's (macos/engine/host.h).
//
// A port of upstream's TSF text service (cpp/tip/text_service.cpp): the same decisions in the same order, with
// TSF's edit sessions, compartments and Win32 key states replaced by the three small interfaces below.
// InputMethodKit and AppKit implement them (controller.mm, panels.mm); macos/tests/e2e.cpp implements them
// with a pretend text field to run upstream's end-to-end key scripts. When upstream changes text_service.cpp
// (make sync lists it), the same change is made here.
#pragma once
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "host.h"
#include "json.h"

namespace sz {

// one key press, as the front end needs it
struct KeyEvent {
    enum Special { None, Back, Delete, Return, Escape, Left, Right, Up, Down, Home, End, PageUp, PageDown, Tab, Fn };
    Special special = None;
    int fn = 0;            // F1-F12 (special Fn: F6 / F7 / F8 are 日文's kana keys, #36)
    char32_t ch = 0;       // the character the key types: Shift and Caps Lock applied, Control and Option not (0: none)
    char key = 0;          // the key itself on a US keyboard, unshifted: 'a', '1', ',', '`' (0: none of those)
    bool shift = false, control = false, option = false, command = false, caps = false;
    bool numpad = false;   // a key of the number pad (its Enter is Return)
    bool repeat = false;   // held down: the key repeating
};

// the engine's state after the last reply (text_service.h State), the text as macOS counts it (UTF-16)
struct ImeState {
    std::u16string composition;
    int cursor = 0;
    std::vector<std::u16string> candidates;
    int cand_index = 0, cand_page = 0, cand_pages = 1;
    std::u16string cand_labels = u"123456789";  // the list's keys, a page's labels (#23)
    int cand_per_line = 1;                      // side by side: 1 a column, a page a row, else a grid
    bool cand_expanded = false;                 // → spread the list out to the right
    std::vector<std::u16string> cand_grid;      // the columns shown then, from column cand_first
    int cand_grid_index = 0, cand_first = 0;
    std::u16string hint;
    std::u16string zhuyin_tip;  // 英文字母＋注音提示: the unfinished syllable as zhuyin, under its keys
    int zhuyin_tip_at = 0;      // where its keys start in the composition
    std::vector<std::u16string> replacements;  // the bar above the text
    int repl_index = -1;
    int symbol_page = -1, symbol_cursor = 0;
    std::vector<std::u16string> symbol_names, symbol_keys;  // 符號鍵盤自訂 (#69): the pages shown, the open one's keys
    bool fill_open = false;  // 快速填入 (#21): what was typed, (text, shortcut) shown, the highlighted one
    std::u16string fill_typed;
    std::vector<std::pair<std::u16string, std::u16string>> fill_items;
    int fill_index = 0;
    bool can_undo = false;
    bool ja_off = false;  // 日文 (#36): the engine says 日文輸入 is off (what was typed was sent): back to Chinese
    std::string kana_lock = "auto";  // ...and the kana lock on the Japanese side ("hira", "kata", "auto")
};

// the input mode, shared by every text field (on Windows each program has its own): 中／英, and the Japanese side
struct ImeMode {
    bool english = false;   // 中／英 (the Chinese side's, kept while on the Japanese side)
    bool japanese = false;  // 日文 (#36): the Japanese side
    bool ja_mixed = true;   // ...its mode: 中日混打 (the Chinese composer, its letters as romaji) or 純日文; the last kept
};

// the settings the front end reads (the engine's cfg)
struct ImeSettings {
    bool shift_toggle = true;
    std::string start_mode = "mixed";  // switching to the input method starts in "mixed" or "english"
    std::string space = "half";
    bool full_width = false;
    bool ctrl_punct = true;  // Ctrl + a punctuation key types its full-width mark (the setting ctrl_full_punct)
    std::string cand_font;   // as config.json has it (a font macOS lacks: the system's Chinese font)
    int cand_font_size = 18;
    bool simplified = false;         // 簡體輸出 (#32)
    bool simplified_hotkey = false;  // ...switched with the key below
    int script_fn = 0;               // simplified_key (parse_hotkey): F1-F12, or
    char script_key = 0;             // ...a letter or digit ('A'-'Z', '0'-'9')
    bool script_ctrl = false, script_alt = false, script_shift = false, script_cmd = false;
    bool symbols_stay_open = false;  // 符號鍵盤選完不關 (#49)
    bool lookup = true;              // 連按 Ctrl 框選查詢: two Control taps open it
    // 日文 (#36): on, and its keys (parse_hotkey); off: none of them is ours
    bool ja_enabled = false;
    bool ja_fkeys = true;  // F6 / F7 / F8 on the Japanese side
    struct Hotkey {
        int fn = 0;
        char key = 0;
        bool ctrl = false, alt = false, shift = false, cmd = false;
    } ja_switch, ja_hira, ja_kata, ja_auto;
    Json appearance;                 // 自訂外觀 (#22), and the folder of its photos
    std::string appearance_dir;
};

// the app's text field (InputMethodKit's client)
class ImeClient {
public:
    virtual ~ImeClient() = default;
    // the text being typed, underlined, the caret `cursor` units into it ("" takes it away)
    virtual void set_marked(const std::u16string& text, int cursor) = 0;
    // text sent, in place of the text being typed
    virtual void insert(const std::u16string& text) = 0;
    // at most `count` units of the text right before the caret; false if the app does not tell
    virtual bool text_before_caret(int count, std::u16string& out) = 0;
    // a terminal: Ctrl + [ ] \ ^ _ are control characters there (Ctrl+[ is Esc)
    virtual bool in_terminal() = 0;
    // 框選查詢: two Control taps - what is selected in the field, looked up (text_service.cpp open_lookup)
    virtual void open_lookup() {}
    // ⌘V while typing (#107): the clipboard's text, or false - no text there (a picture, files)
    virtual bool clipboard_text(std::u16string& out) {
        out.clear();
        return false;
    }
    // a program with a terminal of its own in a window like a web page's (VS Code...): several lines pasted there stay
    // its own (text_service.cpp embeds_terminal)
    virtual bool embeds_terminal() { return false; }
};

// the input method's windows (panels.mm)
class ImeView {
public:
    virtual ~ImeView() = default;
    virtual void update(const ImeState& state, const ImeSettings& cfg) = 0;  // what text_service.cpp place_ui shows
    virtual void hide() = 0;
    // 中／英／全形 for a moment at the caret (below: under the line, beside it while other boxes are there). (Upstream's
    // 訊息提示 box, "Insert 沒有放開" #73, is for keys Windows keeps held: none here)
    virtual void show_mode(const std::u16string& text, bool below) = 0;
};

class Frontend {
public:
    // mode: 中／英 and the Japanese side, shared by every text field; later: runs a job after the reply (warm)
    Frontend(EngineHost* host, ImeClient& client, ImeView& view, ImeMode& mode,
             std::function<void(std::function<void()>)> later = nullptr);
    ~Frontend();
    void set_host(EngineHost* host);  // (the engine loads after the input method starts)

    // the input method became this field's (activateServer); switched_to: the user just chose it
    void activate(bool switched_to);
    // the field lost it (deactivateServer, commitComposition): what is being typed stays as shown, nothing is
    // learned from it (text_service.cpp leave_field)
    void leave();
    // a key went down: true if the input method took it (the app does not get it)
    bool key_down(const KeyEvent& k);
    // the modifier keys changed (a Shift tap switches 中／英); time in seconds
    void modifiers(bool shift, bool control, bool option, bool command, double time);

    // the windows' clicks
    void pick_candidate(int index);     // in the candidate list
    void pick_candidate_at(int index);  // in the spread-out list (index in all of them)
    void candidates_op(const char* op); // the → / ← at the top of the list: "expand" / "fold"
    void pick_replacement(int index);   // in the replacement bar
    void symbol_key(char key);          // on the symbol keyboard
    void symbol_page(int page);
    void close_symbols();
    void pick_fill(int index);          // in 快速填入

    // the input menu
    void toggle_mode();
    void toggle_full_width();
    void toggle_simplified();
    void switch_side();                    // 日文 (#36): Chinese <-> Japanese, what is typed sent first (Ctrl+F2)
    void toggle_ja_mode();                 // ...on the Japanese side: 中日混打 <-> 純日文 (a Shift tap)
    void set_kana_lock(const std::string& lock);  // ...the kana lock: "hira", "kata", "auto"
    bool english() const { return mode_.english; }
    bool japanese_mode() const { return mode_.japanese; }  // 日文 (#36): on the Japanese side
    bool ja_mixed_mode() const { return mode_.japanese && mode_.ja_mixed; }  // ...in 中日混打 (else 純日文)
    bool katakana_locked() const { return mode_.japanese && state_.kana_lock == "kata"; }
    const ImeState& state() const { return state_; }
    const ImeSettings& settings() const { return cfg_; }

private:
    bool test_key_down(const KeyEvent& k);
    bool ctrl_punct_key(const KeyEvent& k);
    char32_t ctrl_mark_char(const KeyEvent& k) const;  // ...the mark it types: the key's, 1 6 9 0 shifted (! ^ ( ), #112)
    bool paste_key(const KeyEvent& k);  // ⌘V while typing that the engine takes (#107): paste_text_ read
    bool is_width_key(const KeyEvent& k) const;
    bool is_script_key(const KeyEvent& k) const;
    bool is_hotkey(const ImeSettings::Hotkey& h, const KeyEvent& k) const;  // the key with exactly its modifiers
    const char* ja_key(const KeyEvent& k) const;  // 日文 (#36): "switch", "hira", "kata", "auto" or nullptr
    bool pure_ja() const { return mode_.japanese && !mode_.ja_mixed; }  // 純日文: keys to the engine's Japanese composer
    bool en() const { return mode_.english && !mode_.japanese; }  // 純英文 (english is kept meanwhile on the Japanese side)
    void back_to_chinese();  // (日文輸入 off, or no Japanese data: the Japanese side left)
    bool call(Json request);                    // ask the engine, then show what it says
    bool ask(const Json& request, Json& reply);  // ask the engine only
    void read_reply(const Json& reply);
    void sync(const std::u16string& commit);
    void check_context();
    void reset_engine();
    void show_mode(const std::u16string& text);
    void open_session();

    EngineHost* host_;
    ImeClient& client_;
    ImeView& view_;
    ImeMode& mode_;
    std::function<void(std::function<void()>)> later_;
    std::shared_ptr<EngineHost::Session> session_;
    ImeState state_;
    ImeSettings cfg_;
    bool marked_ = false;  // marked text is in the app

    // Shift taps; Control taps (框選查詢)
    bool shift_down_ = false, shift_alone_ = false;
    double shift_down_at_ = 0;
    bool ctrl_down_ = false, ctrl_alone_ = false;
    double ctrl_down_at_ = 0, ctrl_tapped_at_ = 0;
    // ⌘V while typing (#107): the clipboard's text test_key_down's paste_key read, key_down sends it
    std::u16string paste_text_;
    bool paste_ready_ = false;

    // 接續前文選字 (#37): what was sent last
    std::u16string sent_text_;
    bool engine_context_ = false;  // the engine may hold a context: text sent and not dropped since
};

// UTF-8 <-> UTF-16
std::u16string utf16(const std::string& utf8);
std::string utf8(const std::u16string& text);
// "Ctrl+F1", "Alt+Shift+S", "Win+F2": the key and its modifiers, as text_service.cpp parse_hotkey (false: no key).
// On macOS "Win" is ⌘, with an F key only (⌘ + a letter is every app's shortcut); and Control + F1 to F8 alone -
// upstream's defaults 簡體輸出 Ctrl+F1, 日文 Ctrl+F2 / F6 / F7 / F8 - is ⌘ + the same F key: macOS takes Control + F1 to
// F8 itself (its keyboard navigation shortcuts), the input method never gets them (the user 2026-12-03)
bool parse_hotkey(const std::string& text, int& fn, char& key, bool& ctrl, bool& alt, bool& shift, bool& cmd);

}  // namespace sz
