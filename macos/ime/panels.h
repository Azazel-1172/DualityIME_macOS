// The input method's own windows on macOS, drawn with AppKit: the candidate list, the replacement bar above the
// text, the Tab hint after it, the zhuyin under the keys, the symbol keyboard, 快速填入 and the 中／英 box.
// They never take the focus from the app.
//
// A port of upstream's cpp/tip/ui.cpp (and appearance.cpp, 自訂外觀): the same sizes (its 96-dpi units are
// points here), the same places next to the text and the same colors; what each shows comes from the front end
// (frontend.h ImeView). Positions are worked out as upstream does, in screen coordinates whose y grows downwards
// (see flip() in panels.mm), so the sums stay upstream's.
#pragma once
#include <functional>
#include <memory>
#include <string>

#include "frontend.h"

namespace sz::mac {

// a rectangle on screen, y downwards from the top of the main screen (Windows' RECT)
struct Box {
    double left = 0, top = 0, right = 0, bottom = 0;
    double width() const { return right - left; }
    double height() const { return bottom - top; }
};

class Panels : public ImeView {
public:
    // where things are in the app's text field, asked when a window is placed:
    //   char_box(i): character i of the text being typed (i == its length: the place right after it); false if
    //   the app does not tell. caret_box: the caret when nothing is being typed. terminal: the app is a terminal
    //   (it tells only the cell the text starts at: the rest is worked out in cells, as upstream does)
    struct Places {
        std::function<bool(int, Box&)> char_box;
        std::function<bool(Box&)> caret_box;
        std::function<int()> window_level;  // the app's window's level: the windows go above it
        std::function<bool()> terminal;
        std::function<void(const std::string&)> log;  // (the debugging log, when on: where the boxes went)
    };
    // the windows' clicks, to the front end
    struct Clicks {
        std::function<void(int)> pick, pick_at, pick_replacement, pick_fill, symbol_page;
        std::function<void(char)> symbol_key;
        std::function<void(const char*)> candidates_op;
        std::function<void()> close_symbols;
    };
    Panels(Places places, Clicks clicks, std::string user_dir);
    ~Panels() override;

    void update(const ImeState& state, const ImeSettings& cfg) override;
    void hide() override;
    void show_mode(const std::u16string& text, bool below) override;

    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
};

// the cells text takes in a terminal (Chinese, zhuyin, full-width forms: two)
int terminal_cells(const std::u16string& text);

}  // namespace sz::mac
