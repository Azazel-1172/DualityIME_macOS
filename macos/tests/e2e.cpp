// Upstream's end-to-end key scripts (cpp/tools/*.txt, "keys => text") typed through the macOS front end
// (macos/ime/frontend.cpp) into a pretend text field, each file with a fresh engine and memory in a temporary
// folder. The files, their keys and options: keyscript.h. make live types the same files into a real text view
// through the installed input method (live.mm).
//
//   dime_e2e [-v] [--data DIR] [case files...]     (none: every cpp/tools/*.txt with a case line)
//
// Keys the input method does not take go to the field, which does with them what a text box does.
#include <unistd.h>

#include <cstdio>
#include <string>
#include <vector>

#include "frontend.h"
#include "host.h"
#include "keyscript.h"

using namespace sz;
using namespace sz::keyscript;

namespace {

struct Field : ImeClient {
    std::u16string text;
    size_t caret = 0;
    bool marked = false;
    size_t mstart = 0, mlen = 0;
    bool readable = true;

    void clear() {
        text.clear();
        caret = mstart = mlen = 0;
        marked = false;
    }
    void set_marked(const std::u16string& t, int cursor) override {
        if (!marked) {
            mstart = caret;
            mlen = 0;
        }
        text.replace(mstart, mlen, t);
        mlen = t.size();
        marked = !t.empty();
        caret = mstart + (marked ? static_cast<size_t>(cursor) : 0);
    }
    void insert(const std::u16string& t) override {
        size_t at = marked ? mstart : caret, len = marked ? mlen : 0;
        text.replace(at, len, t);
        caret = at + t.size();
        marked = false;
        mlen = 0;
    }
    bool text_before_caret(int count, std::u16string& out) override {
        if (!readable) return false;
        size_t end = marked ? mstart : caret;
        size_t start = end > static_cast<size_t>(count) ? end - count : 0;
        out = text.substr(start, end - start);
        return true;
    }
    bool in_terminal() override { return false; }
    std::u16string clipboard;  // {PASTE:...}
    bool clipboard_text(std::u16string& out) override {
        out = clipboard;
        return !out.empty();
    }

    static bool low(char16_t c) { return c >= 0xDC00 && c < 0xE000; }
    // a key the input method left to the app
    void app_key(const KeyEvent& k) {
        if (k.command || k.control || k.option) return;  // (shortcuts: a plain box does nothing with these)
        auto put = [&](const std::u16string& s) {
            text.insert(caret, s);
            caret += s.size();
        };
        switch (k.special) {
            case KeyEvent::Return: return put(u"\n");
            case KeyEvent::Tab: return put(u"\t");
            case KeyEvent::Back:
                if (caret) {
                    size_t n = caret >= 2 && low(text[caret - 1]) ? 2 : 1;
                    text.erase(caret - n, n);
                    caret -= n;
                }
                return;
            case KeyEvent::Delete:
                if (caret < text.size()) text.erase(caret, caret + 1 < text.size() && low(text[caret + 1]) ? 2 : 1);
                return;
            case KeyEvent::Left:
                if (caret) caret -= caret >= 2 && low(text[caret - 1]) ? 2 : 1;
                return;
            case KeyEvent::Right:
                if (caret < text.size()) caret += caret + 1 < text.size() && low(text[caret + 1]) ? 2 : 1;
                return;
            case KeyEvent::Home:
            case KeyEvent::Up: {
                size_t nl = caret ? text.rfind(u'\n', caret - 1) : std::u16string::npos;
                caret = nl == std::u16string::npos ? 0 : nl + 1;
                return;
            }
            case KeyEvent::End:
            case KeyEvent::Down: {
                size_t nl = text.find(u'\n', caret);
                caret = nl == std::u16string::npos ? text.size() : nl;
                return;
            }
            case KeyEvent::None:
                if (k.ch >= 0x20 && k.ch != 0x7f) put(utf16(to_utf8(ustr(1, k.ch))));
                return;
            default:
                return;
        }
    }
};

struct NullView : ImeView {
    void update(const ImeState&, const ImeSettings&) override {}
    void hide() override {}
    void show_mode(const std::u16string&, bool) override {}
};

// the keys into the front end; what it does not take, into the field
struct FieldKeys : Keyboard {
    Frontend& fe;
    Field& field;
    FieldKeys(Frontend& f, Field& d) : fe(f), field(d) {}
    void modifiers(bool shift, bool control, double time) override { fe.modifiers(shift, control, false, false, time); }
    void press(const KeyEvent& k, double) override {
        if (fe.key_down(k)) return;
        if (k.command && k.key == 'v' && !k.shift && !k.option && !k.control)
            field.insert(field.clipboard);  // (⌘V the app's: a plain box pastes at the caret)
        else
            field.app_key(k);
    }
    bool set_clipboard(const std::string& t) override {
        field.clipboard = utf16(t);
        return true;
    }
};

Counts run_file(const std::string& path, const std::string& data, bool verbose) {
    Counts n;
    CaseFile script = read_script(path);
    std::string tmp = temp_dir("dime-e2e");
    if (tmp.empty()) {
        std::printf("stopped: no temporary folder\n");
        n.failed = 1;
        return n;
    }
    if (!fill_user_dir(script, path, tmp)) {
        n.failed = 1;
        remove_tree(tmp);
        return n;
    }
    {
        EngineHost host(data, tmp);
        if (!host.ok()) {
            std::printf("stopped: no dictionary in %s\n", data.c_str());
            n.failed = 1;
            remove_tree(tmp);
            return n;
        }
        Field field;
        field.readable = !script.imm32;
        NullView view;
        ImeMode mode;
        Frontend fe(&host, field, view, mode);
        fe.activate(true);
        FieldKeys keys(fe, field);
        Typist typist(keys);
        for (auto& c : script.cases) {
            field.clear();
            if (on_macos(c.keys) && typist.type(c.keys)) check(n, c, shown(utf8(field.text)), verbose);
            else skipped(n, c, verbose);
            // anything still being typed goes away before the next line
            typist.special(KeyEvent::Escape);
            typist.special(KeyEvent::Escape);
        }
    }
    remove_tree(tmp);
    return n;
}

}  // namespace

int main(int argc, char** argv) {
    bool verbose = false;
    std::string data = "data";
    std::vector<std::string> files;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "-v") verbose = true;
        else if (a == "--data" && i + 1 < argc) data = argv[++i];
        else files.push_back(a);
    }
    if (files.empty()) files = case_files("cpp/tools");
    if (files.empty()) {
        std::fprintf(stderr, "run from the repository's root, or name the case files\n");
        return 2;
    }
    char cwd[4096];
    std::string here = getcwd(cwd, sizeof cwd) ? cwd : ".";
    Counts all;
    std::vector<std::string> failed;
    for (auto& f : files) {
        std::printf("== %s\n", f.c_str());
        std::fflush(stdout);
        Counts n = run_file(f[0] == '/' ? f : here + "/" + f, data[0] == '/' ? data : here + "/" + data, verbose);
        print_counts(n);
        all.add(n);
        if (n.failed) failed.push_back(f);
    }
    return print_summary(all, failed, files.size());
}
