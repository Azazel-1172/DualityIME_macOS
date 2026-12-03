// Where the windows go next to the text (panels.mm Panels::update, upstream's text_service.cpp place_ui), for the
// ways apps tell where the text is: each scenario's pretend app, then the Tab hint's place checked.
//   make places     (the windows come up on the screen for a moment)
//
//   a text view        every character and the place after the last: the hint right after the text
//   Chrome, VS Code    a caret line at each character's start, nothing after the last: a guess - under the line
//   Chrome, later      the same, the place after the last told a moment later: moved right after the text then
//   a lagging app      told for the text before, the new character's place a moment later: the hint, kept where it
//                      was put right, moves after the new character then
//   VS Code's terminal like Chrome, but the new character's place told only at the next key, and places in its own
//                      hidden box, scrolled sideways (left of the first character): the hint stays under the line where
//                      it was, never back at the text's start, and a place left of the first character is not believed
//   a terminal         only the cell the text starts at: Chinese two cells, a letter one; right after them
//   an IMM32 app       the line from the caret to its end, whatever is asked: no character - under the line
//   text sent          (the windows hidden: the app took the text) the asks again still to come are not made
//   an app raising     an exception while asked again (its field gone): caught, the input method goes on
#import <Cocoa/Cocoa.h>

#include <cmath>
#include <cstdio>
#include <functional>
#include <string>

#include "panels.h"

using namespace sz;
using namespace sz::mac;

namespace {

int failures = 0;

void run_for(double seconds) {
    NSDate* until = [NSDate dateWithTimeIntervalSinceNow:seconds];
    while (until.timeIntervalSinceNow > 0) {
        NSEvent* e = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:until inMode:NSDefaultRunLoopMode dequeue:YES];
        if (e) [NSApp sendEvent:e];
    }
}

// the one window up (the hint), in Box coordinates (y downwards from the main screen's top)
bool hint_box(Box& out) {
    double top = NSMaxY(NSScreen.screens.firstObject.frame);
    int n = 0;
    for (NSWindow* w in NSApp.windows)
        if (w.visible) {
            NSRect f = w.frame;
            out = Box{NSMinX(f), top - NSMaxY(f), NSMaxX(f), top - NSMinY(f)};
            ++n;
        }
    return n == 1;
}

void check(const char* name, bool ok, const Box& b, const char* want) {
    std::printf("%s  %-18s hint at (%.0f, %.0f)-(%.0f, %.0f)%s%s\n", ok ? "ok  " : "FAIL", name, b.left, b.top, b.right,
                b.bottom, ok ? "" : "   expected ", ok ? "" : want);
    if (!ok) ++failures;
}

}  // namespace

int main() {
    @autoreleasepool {
        NSApplication* application = [NSApplication sharedApplication];
        application.activationPolicy = NSApplicationActivationPolicyAccessory;
        NSRect screen = NSScreen.mainScreen.visibleFrame;
        double top = NSMaxY(NSScreen.screens.firstObject.frame);
        // the text being typed: a 20-point line near the screen's top left, 16 points a character
        const double x0 = NSMinX(screen) + 200, y0 = top - NSMaxY(screen) + 260, line = 20, cw = 16;
        std::u16string text = u"你好a";  // (two Chinese characters and a letter: 3 characters, 5 terminal cells)
        int len = static_cast<int>(text.size());

        // what the pretend app says
        enum Kind { TextView, Chrome, ChromeLater, Lagging, VSCode, Terminal, Imm32 };
        Kind kind = TextView;
        bool later_told = false;  // (ChromeLater: the place after the last character, known now)
        bool vs_late = false;     // (VSCode: the last character's place not told yet)
        double vs_shift = 0;      // (VSCode: its hidden box scrolled this far left)
        int asks = 0;             // (how many times the app was asked where a character is)
        bool raising = false;     // (the app raises an exception when asked)
        Panels::Places places;
        places.char_box = [&](int i, Box& out) {
            ++asks;
            if (raising) [NSException raise:NSInternalInconsistencyException format:@"the field is gone"];
            switch (kind) {
                case TextView:  // (a caret line at each place, the one after the last too)
                    out = Box{x0 + cw * i, y0, x0 + cw * i, y0 + line};
                    return i <= len;
                case Lagging:  // (a text view that tells the new text's places a moment late)
                    if (i == len && !later_told) return false;
                    out = Box{x0 + cw * i, y0, x0 + cw * i, y0 + line};
                    return i <= len;
                case VSCode:  // (as Chrome; the first character where it is, the others in the scrolled box)
                    if (i == len || (i == len - 1 && vs_late)) return false;
                    out = Box{x0 + cw * i - (i ? vs_shift : 0), y0, x0 + cw * i - (i ? vs_shift : 0) + 1, y0 + line};
                    return i < len;
                case Chrome:
                case ChromeLater:  // (a caret line 1 wide at each character's start; after the last: not yet)
                    if (i == len && !(kind == ChromeLater && later_told)) return false;
                    out = Box{x0 + cw * i, y0, x0 + cw * i + 1, y0 + line};
                    return i <= len;
                case Terminal:  // (the cell the text starts at, whatever is asked: 9 wide)
                    out = Box{x0, y0, x0 + 9, y0 + 18};
                    return true;
                case Imm32:  // (from the caret to the end of the line)
                    out = Box{x0, y0, x0 + 600, y0 + line};
                    return true;
            }
            return false;
        };
        places.caret_box = [&](Box& out) {
            out = Box{x0, y0, x0 + 1, y0 + line};
            return true;
        };
        places.terminal = [&] { return kind == Terminal; };
        Panels panels(places, Panels::Clicks{}, std::string(NSTemporaryDirectory().UTF8String));
        ImeState s;
        s.composition = text;
        s.cursor = len;
        s.hint = u"ing";  // (the Tab hint: nothing else up)
        ImeSettings cfg;
        auto place = [&](Kind k) {
            kind = k;
            later_told = false;
            panels.hide();
            panels.update(ImeState{}, cfg);  // (a fresh text: no place kept from the one before)
            panels.update(s, cfg);
            run_for(0.02);
        };
        Box b{};
        double text_end = x0 + cw * len;

        place(TextView);  // right after the text, the line's middle
        check("a text view", hint_box(b) && std::fabs(b.left - (text_end + 3)) < 1.5 && b.top < y0 + line && b.bottom > y0, b,
              "right after the text, on its line");

        place(Chrome);  // under the line, from the last character's start
        check("Chrome", hint_box(b) && b.top >= y0 + line && std::fabs(b.left - (x0 + cw * (len - 1))) < 1.5, b,
              "under the line, at the last character");
        run_for(0.6);  // (asked again a moment later, still not told: it stays)
        check("Chrome, still", hint_box(b) && b.top >= y0 + line, b, "still under the line");

        place(ChromeLater);
        later_told = true;  // (the app knows now: the next ask, 50 ms on, puts it right)
        run_for(0.2);
        check("Chrome, later", hint_box(b) && std::fabs(b.left - (text_end + 3)) < 1.5 && b.top < y0 + line, b,
              "right after the text once told");

        // told for 你好, then 你好a with the place after a late: kept after 你好 at first, after a once told
        kind = Lagging;
        later_told = true;
        panels.hide();
        panels.update(ImeState{}, cfg);
        ImeState two = s;
        two.composition = u"你好";
        len = 2;
        panels.update(two, cfg);
        len = 3;
        later_told = false;
        panels.update(s, cfg);
        run_for(0.02);
        check("lagging, at first", hint_box(b) && std::fabs(b.left - (x0 + cw * 2 + 3)) < 1.5, b, "where it was put right");
        later_told = true;
        run_for(0.2);
        check("lagging, then", hint_box(b) && std::fabs(b.left - (text_end + 3)) < 1.5, b, "right after the new text");

        // VS Code's terminal: 你好 told (a guess under 好), then 你好a with a's place not told: still under 好
        kind = VSCode;
        vs_late = false;
        vs_shift = 0;
        panels.hide();
        panels.update(ImeState{}, cfg);
        len = 2;
        panels.update(two, cfg);
        len = 3;
        vs_late = true;
        panels.update(s, cfg);
        run_for(0.6);  // (asked again: still not told)
        check("VS Code, a key late", hint_box(b) && b.top >= y0 + line && std::fabs(b.left - (x0 + cw)) < 1.5, b,
              "under the line, still at 好");
        // its box scrolled 40 points left: 好 and a told left of 你 - not believed, the hint under 你
        vs_late = false;
        vs_shift = 40;
        panels.hide();
        panels.update(ImeState{}, cfg);
        panels.update(s, cfg);
        run_for(0.02);
        check("VS Code, scrolled", hint_box(b) && b.top >= y0 + line && std::fabs(b.left - x0) < 1.5, b,
              "under the line, at the text's start");
        vs_shift = 0;

        place(Terminal);  // 你 好 two cells each, a one: 5 cells of 9
        check("a terminal", hint_box(b) && std::fabs(b.left - (x0 + 5 * 9 + 3)) < 1.5, b, "right after 5 cells");

        place(Imm32);  // no character there: under the line, from the caret
        check("an IMM32 app", hint_box(b) && b.top >= y0 + line && std::fabs(b.left - x0) < 1.5, b,
              "under the line, at the caret");

        // Chrome, not told: asked again 50, 150, 400 ms on - but the text is sent first (commitComposition, the
        // windows hidden): no more asks, nothing comes up again
        place(Chrome);
        panels.hide();
        int before = asks;
        run_for(0.6);
        check("text sent", asks == before && !hint_box(b), b, "no asks after the windows were hidden");

        // asked again, the app raises (its field gone meanwhile): the input method goes on
        place(Chrome);
        raising = true;
        before = asks;
        run_for(0.6);
        raising = false;
        check("an app raising", asks > before, b, "asked again, the exception caught");

        panels.hide();
        std::printf("\n%s: %d failed\n", failures ? "FAILED" : "ALL PASSED", failures);
        return failures ? 1 : 0;
    }
}
