// Upstream's end-to-end key scripts (cpp/tools/*.txt): reading them and typing their keys, for make e2e (e2e.cpp:
// through the front end into a pretend text field) and make live (live.mm: into a real text view through the
// installed input method). On Windows the same files are typed into a real window (cpp/tools/tsf_test.cpp, run by
// e2e.ps1 and tools/e2e_all.ps1); the key tokens and the files' options here follow them.
//
// A case is a line "keys => text": the keys typed into an empty field, then the text the field holds ({NL} a line
// break, the last ones left out). Lines starting with # are comments; a line with no " => " is a probe for another
// input method (nothing here).
// Keys: characters as typed (Shift held for capitals and shifted marks), {ENTER} {ESC} {BACK} {DOWN} {UP} {LEFT}
// {RIGHT} {TAB} {SPACE} {HOME} {END} {PGDN} {PGUP} {DEL}, {F6} {F7} {F8} (日文's kana keys), {SHIFT} a Shift tap,
// {#5} a numpad key, {^,} Ctrl + a key (Shift too if its character needs it), {^,.} Ctrl held over two keys, {^F1}
// Ctrl + F1 (F1 to F8: ⌘ + the key here, as macOS's input method reads upstream's Ctrl + F1 to F8 - parse_hotkey), {SBACK} Shift+Backspace, {CBACK} Ctrl+Backspace, {SSPACE} Shift+Space, {SLEFT} {SRIGHT} Shift + ← / →
// (日文's 文節 edge), {WAIT} half a second, {SHOT} {HELD} (nothing here), {PASTE:text} the text put in the clipboard
// (\n in it: a line break), then ⌘V (upstream: Ctrl+V, #107). After each line two Esc, then the field is emptied.
// Not on macOS (left out, counted as skipped): lines for a window with no text field ({PAGE} {PLAIN} {NOFOCUS}:
// macOS sends keys to an input method only in a text field), a password box ({PASSWORD}: macOS turns input
// methods off there itself), {^^,} (another key held with Ctrl: macOS reports modifiers only) and Windows' keys held
// with no key-up ({+INS} {-INS} {UNSEEN INS} {PAUSE 11} {HINT} {NOHINT}, #73: Windows' shared key record). Files only for
// Windows (-Game, Windows' game detection) are not brought in at all (make sync). A file about the IMM32 layer
// (its name says imm32: the app shows the input method only the text being typed) runs with a field that does
// not tell what is before the caret, as such apps on macOS.
// A file's options ("# e2e-args:"): -Config, -User, -Dictionary, -QuickFill, -Symbols, -JaWords <file> - the
// settings, memory, dictionary, quick fill, symbol keyboard and Japanese dictionary it starts from; -SlowStart F (#92:
// keys while the engine still loads - slow_start_of). Another option stops the file: upstream's e2e.ps1 has it, port it.
#pragma once
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "frontend.h"  // (KeyEvent)

namespace sz::keyscript {

inline std::string read_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    std::stringstream s;
    s << f.rdbuf();
    return s.str();
}

inline bool copy_file(const std::string& from, const std::string& to) {
    std::ifstream in(from, std::ios::binary);
    if (!in) return false;
    std::ofstream out(to, std::ios::binary);
    out << in.rdbuf();
    return true;
}

inline void remove_tree(const std::string& dir) {
    if (DIR* d = opendir(dir.c_str())) {
        while (dirent* e = readdir(d)) {
            std::string n = e->d_name;
            if (n == "." || n == "..") continue;
            std::string p = dir + "/" + n;
            struct stat st;
            if (lstat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) remove_tree(p);
            else unlink(p.c_str());
        }
        closedir(d);
    }
    rmdir(dir.c_str());
}

// a new folder /tmp/<prefix>-XXXXXX ("" if none could be made)
inline std::string temp_dir(const std::string& prefix) {
    std::string name = "/tmp/" + prefix + "-XXXXXX";
    std::vector<char> buf(name.begin(), name.end());
    buf.push_back('\0');
    return mkdtemp(buf.data()) ? std::string(buf.data()) : std::string();
}

// ---- the files ---------------------------------------------------------------------------------------------------

struct Case {
    std::string keys, expected;
};

struct CaseFile {
    std::vector<std::string> args;  // its options ("# e2e-args:")
    std::vector<Case> cases;
    bool imm32 = false;             // about the IMM32 layer: the field does not tell what is before the caret
};

inline CaseFile read_script(const std::string& path) {
    CaseFile s;
    std::string text = read_file(path);
    bool have_args = false;
    for (size_t pos = 0; pos < text.size();) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) nl = text.size();
        std::string line = text.substr(pos, nl - pos);
        pos = nl + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("#", 0) == 0) {
            // "# e2e-args: -Config cpp/tools/x.json" (the paths from the repository's root; make sync turned
            // upstream's backslashes into slashes, and took out -Mode:--tsf: what a macOS text field always is)
            size_t at = line.find("e2e-args:");
            if (!have_args && at != std::string::npos) {
                std::stringstream words(line.substr(at + 9));
                for (std::string a; words >> a;) s.args.push_back(a);
                have_args = true;
            }
            continue;
        }
        size_t arrow = line.find(" => ");
        if (arrow == std::string::npos) continue;  // (a probe for another input method)
        s.cases.push_back({line.substr(0, arrow), line.substr(arrow + 4)});
    }
    size_t slash = path.rfind('/');
    s.imm32 = path.find("imm32", slash == std::string::npos ? 0 : slash) != std::string::npos;
    return s;
}

// every case file in `dir` (a .txt with a case line), sorted
inline std::vector<std::string> case_files(const std::string& dir) {
    std::vector<std::string> files;
    if (DIR* d = opendir(dir.c_str())) {
        while (dirent* e = readdir(d)) {
            std::string n = e->d_name;
            if (n.size() > 4 && n.compare(n.size() - 4, 4, ".txt") == 0 &&
                read_file(dir + "/" + n).find(" => ") != std::string::npos)
                files.push_back(dir + "/" + n);
        }
        closedir(d);
    }
    std::sort(files.begin(), files.end());
    return files;
}

// the files the options name, copied into `dir` as the input method's memory folder has them (false: the file
// cannot run here, said on stdout)
inline bool fill_user_dir(const CaseFile& s, const std::string& path, const std::string& dir) {
    size_t tools = path.rfind("/cpp/tools/");  // (the options' paths are from the repository's root)
    std::string root = tools == std::string::npos ? "" : path.substr(0, tools);
    static const std::pair<const char*, const char*> files[] = {
        {"-Config", "config.json"}, {"-User", "user.json"}, {"-Dictionary", "dictionary.json"},
        {"-QuickFill", "quick_fill.json"}, {"-Symbols", "symbols.json"}, {"-JaWords", "ja_dictionary.json"}};
    for (size_t i = 0; i < s.args.size(); ++i) {
        if (s.args[i] == "-SlowStart" && i + 1 < s.args.size()) {  // (its number: slow_start_of)
            ++i;
            continue;
        }
        const char* name = nullptr;
        for (auto& [opt, file] : files)
            if (s.args[i] == opt) name = file;
        if (!name || i + 1 == s.args.size()) {
            std::printf(name ? "stopped: e2e-args %s without its file\n"
                             : "stopped: e2e-args %s is not known here (upstream's e2e.ps1 has it: port it)\n",
                        s.args[i].c_str());
            return false;
        }
        const std::string& file = s.args[++i];
        if (!copy_file(root.empty() ? file : root + "/" + file, dir + "/" + name))
            std::printf("note: %s %s not found\n", s.args[i - 1].c_str(), file.c_str());
    }
    return true;
}

// -SlowStart F (#92, upstream e2e.ps1: the test engine held to 1/F of one processor, the keys sent 0.1 s after it starts,
// while it still loads): F, or 0 without it. make e2e loads its engine in the test's own process before the first key -
// the file runs as any; make live starts the input method in the background (taskpolicy: macOS has no hard CPU cap
// for one process) and types without waiting for its load
inline double slow_start_of(const CaseFile& s) {
    for (size_t i = 0; i + 1 < s.args.size(); ++i)
        if (s.args[i] == "-SlowStart") return std::atof(s.args[i + 1].c_str());
    return 0;
}

// the line can be typed here (not one for a window with no text field, or a password box)
inline bool on_macos(const std::string& keys) {
    for (const char* p : {"{PAGE}", "{PLAIN}", "{NOFOCUS}", "{PASSWORD}"})
        if (keys.rfind(p, 0) == 0) return false;
    return true;
}

// the field's text (UTF-8) as the cases write it
inline std::string shown(const std::string& text) {
    std::string got;
    for (char c : text) {
        if (c == '\n') got += "{NL}";
        else if (c != '\r') got += c;
    }
    while (got.size() >= 4 && got.compare(got.size() - 4, 4, "{NL}") == 0) got.resize(got.size() - 4);
    return got;
}

// ---- typing ------------------------------------------------------------------------------------------------------

// where the typed keys go: the modifier keys held (Shift, Ctrl), and a key pressed (down and up); time in seconds
struct Keyboard {
    virtual ~Keyboard() = default;
    virtual void modifiers(bool shift, bool control, double time) = 0;
    virtual void press(const KeyEvent& k, double time) = 0;
    virtual void wait(double seconds) {}  // {WAIT}
    // {PASTE:...}: the clipboard's text from now (false: no clipboard here - the line is skipped)
    virtual bool set_clipboard(const std::string& utf8) { return false; }
};

// what a character key is on a US keyboard: the key, and whether Shift is held for it
inline void key_of(char c, char& key, bool& shift) {
    static const std::string shifted = "~!@#$%^&*()_+{}|:\"<>?", plain = "`1234567890-=[]\\;',./";
    shift = false;
    key = c;
    if (c >= 'A' && c <= 'Z') {
        shift = true;
        key = static_cast<char>(c + 32);
    } else if (size_t i = shifted.find(c); i != std::string::npos) {
        shift = true;
        key = plain[i];
    }
}

// the UTF-8 character at s[i], and its length
inline char32_t utf8_at(const std::string& s, size_t i, size_t& len) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    size_t n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : 4;
    char32_t ch = n == 1 ? c : c & (0x7f >> n);
    for (len = 1; len < n && i + len < s.size() && (static_cast<unsigned char>(s[i + len]) & 0xC0) == 0x80; ++len)
        ch = (ch << 6) | (static_cast<unsigned char>(s[i + len]) & 0x3f);
    return ch;
}

// a line's keys, as a keyboard sends them
class Typist {
public:
    explicit Typist(Keyboard& keys) : keys_(keys) {}

    void special(KeyEvent::Special s, bool shift = false) {
        KeyEvent k;
        k.special = s;
        k.shift = shift;
        if (shift) mods(true, false);
        press(k);
        if (shift) mods(false, false);
    }

    // false: the line uses something macOS has no counterpart for
    bool type(const std::string& keys) {
        for (size_t i = 0; i < keys.size();) {
            if (keys[i] == '{') {
                size_t close = keys.find('}', i);
                if (close == std::string::npos) return false;
                std::string name = keys.substr(i + 1, close - i - 1);
                i = close + 1;
                static const std::pair<const char*, KeyEvent::Special> named[] = {
                    {"ENTER", KeyEvent::Return}, {"ESC", KeyEvent::Escape},      {"BACK", KeyEvent::Back},
                    {"DOWN", KeyEvent::Down},    {"UP", KeyEvent::Up},           {"LEFT", KeyEvent::Left},
                    {"RIGHT", KeyEvent::Right},  {"TAB", KeyEvent::Tab},         {"HOME", KeyEvent::Home},
                    {"END", KeyEvent::End},      {"PGDN", KeyEvent::PageDown}, {"PGUP", KeyEvent::PageUp},
                    {"DEL", KeyEvent::Delete}};
                bool done = false;
                for (auto& [n, s] : named)
                    if (name == n) {
                        special(s);
                        done = true;
                    }
                if (done) continue;
                if (name == "SPACE") {
                    character(U' ');
                } else if (name == "SHIFT") {
                    mods(true, false);
                    mods(false, false);
                } else if (name.size() == 2 && name[0] == '#' && name[1] >= '0' && name[1] <= '9') {
                    KeyEvent k;
                    k.ch = static_cast<char32_t>(name[1]);
                    k.key = name[1];
                    k.numpad = true;
                    press(k);
                } else if (name.size() >= 3 && name[0] == '^' && name[1] == 'F' && name[2] >= '0' && name[2] <= '9') {
                    KeyEvent k;
                    k.special = KeyEvent::Fn;
                    k.fn = std::atoi(name.c_str() + 2);
                    if (k.fn >= 1 && k.fn <= 8) {  // (macOS takes Control + F1 to F8: the key is ⌘ + F here - parse_hotkey)
                        k.command = true;
                        press(k);
                        continue;
                    }
                    k.control = true;
                    mods(false, true);
                    press(k);
                    mods(false, false);
                } else if (name.size() == 3 && name[0] == '^' && name[1] == '^') {
                    return false;  // (another key held with Ctrl)
                } else if (name.size() >= 2 && name[0] == '^') {
                    ctrl(name.substr(1));
                } else if (name == "F6" || name == "F7" || name == "F8") {
                    KeyEvent k;
                    k.special = KeyEvent::Fn;
                    k.fn = name[1] - '0';
                    press(k);
                } else if (name == "SLEFT" || name == "SRIGHT") {
                    special(name == "SLEFT" ? KeyEvent::Left : KeyEvent::Right, true);
                } else if (name == "SBACK") {
                    special(KeyEvent::Back, true);
                } else if (name == "CBACK") {
                    KeyEvent k;
                    k.special = KeyEvent::Back;
                    k.control = true;
                    mods(false, true);
                    press(k);
                    mods(false, false);
                } else if (name == "SSPACE") {
                    KeyEvent k = char_key(U' ');
                    k.shift = true;
                    mods(true, false);
                    press(k);
                    mods(false, false);
                } else if (name == "WAIT") {
                    t_ += 0.5;
                    keys_.wait(0.5);
                } else if (name.rfind("PASTE:", 0) == 0) {
                    // the text into the clipboard (\n: a line break, as macOS keeps it), then ⌘V
                    std::string t;
                    for (size_t k = 6; k < name.size(); ++k) {
                        if (name[k] == '\\' && k + 1 < name.size() && name[k + 1] == 'n') {
                            t += '\n';
                            ++k;
                        } else {
                            t += name[k];
                        }
                    }
                    if (!keys_.set_clipboard(t)) return false;
                    KeyEvent k;
                    k.ch = U'v';
                    k.key = 'v';
                    k.command = true;
                    press(k);
                } else if (name == "SHOT" || name == "HELD") {
                } else {
                    return false;
                }
                continue;
            }
            size_t len = 1;
            char32_t ch = utf8_at(keys, i, len);
            character(ch);
            i += len;
        }
        return true;
    }

private:
    void mods(bool shift, bool control) { keys_.modifiers(shift, control, t_ += 0.02); }
    void press(const KeyEvent& k) { keys_.press(k, t_ += 0.03); }

    KeyEvent char_key(char32_t ch) {
        KeyEvent k;
        k.ch = ch;
        if (ch < 128) key_of(static_cast<char>(ch), k.key, k.shift);
        return k;
    }
    void character(char32_t ch) {
        KeyEvent k = char_key(ch);
        if (k.shift) mods(true, false);
        press(k);
        if (k.shift) mods(false, false);
    }
    // Ctrl held over these keys (each pressed before the one before is let go)
    void ctrl(const std::string& chars) {
        bool shift = false;
        std::vector<KeyEvent> ks;
        for (char c : chars) {
            KeyEvent k = char_key(static_cast<unsigned char>(c));
            k.control = true;
            shift = shift || k.shift;
            ks.push_back(k);
        }
        mods(false, true);
        if (shift) mods(true, true);
        for (auto& k : ks) {
            k.shift = shift;
            press(k);
        }
        if (shift) mods(false, true);
        mods(false, false);
    }

    Keyboard& keys_;
    double t_ = 1000;
};

// ---- the results -------------------------------------------------------------------------------------------------

struct Counts {
    int passed = 0, failed = 0, skipped = 0;
    void add(const Counts& n) {
        passed += n.passed;
        failed += n.failed;
        skipped += n.skipped;
    }
};

// a case typed: the field held `got` (failures said, all if verbose)
inline void check(Counts& n, const Case& c, const std::string& got, bool verbose) {
    bool ok = got == c.expected;
    (ok ? n.passed : n.failed)++;
    if (!ok || verbose)
        std::printf("%s  %s => %s%s%s\n", ok ? "ok  " : "FAIL", c.keys.c_str(), got.c_str(), ok ? "" : "   (expected ",
                    ok ? "" : (c.expected + ")").c_str());
}

inline void skipped(Counts& n, const Case& c, bool verbose) {
    ++n.skipped;
    if (verbose) std::printf("skip  %s\n", c.keys.c_str());
}

inline void print_counts(const Counts& n) {
    std::printf("%d passed, %d failed%s\n", n.passed, n.failed,
                n.skipped ? (", " + std::to_string(n.skipped) + " not on macOS").c_str() : "");
    std::fflush(stdout);
}

// the run's last lines; the exit status
inline int print_summary(const Counts& all, const std::vector<std::string>& failed, size_t files) {
    std::printf("\n%s: %d passed, %d failed, %d not on macOS, %zu files\n", all.failed ? "FAILED" : "ALL PASSED",
                all.passed, all.failed, all.skipped, files);
    for (auto& f : failed) std::printf("  failed: %s\n", f.c_str());
    std::fflush(stdout);
    return all.failed ? 1 : 0;
}

}  // namespace sz::keyscript
