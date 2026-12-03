// Draws the input method's windows (panels.mm) with sample contents, light and dark, into PNG files: a look at
// them without installing the input method.   make preview   (macos/build/preview/*.png)
// The windows come up on the screen for a moment while they are drawn.
#import <Cocoa/Cocoa.h>

#include <string>

#include "panels.h"
#include "symbols.h"

using namespace sz;
using namespace sz::mac;

static void save_windows(NSString* dir, NSString* name) {
    int n = 0;
    for (NSWindow* w in NSApp.windows) {
        if (!w.visible) continue;
        NSView* v = w.contentView;
        NSBitmapImageRep* rep = [v bitmapImageRepForCachingDisplayInRect:v.bounds];
        [v cacheDisplayInRect:v.bounds toBitmapImageRep:rep];
        NSData* png = [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
        NSString* file = [dir stringByAppendingPathComponent:[NSString stringWithFormat:@"%@-%d.png", name, ++n]];
        [png writeToFile:file atomically:YES];
        std::printf("%s\n", file.UTF8String);
    }
}

int main(int argc, const char* argv[]) {
    @autoreleasepool {
        NSApplication* application = [NSApplication sharedApplication];
        application.activationPolicy = NSApplicationActivationPolicyAccessory;
        NSString* dir = argc > 1 ? @(argv[1]) : @"macos/build/preview";
        [NSFileManager.defaultManager createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:nil];
        NSRect screen = NSScreen.mainScreen.visibleFrame;
        double top = NSMaxY(NSScreen.screens.firstObject.frame);
        // the text being typed: 18 points high, near the screen's top left, 16 points a character
        double x0 = NSMinX(screen) + 120, y0 = top - NSMaxY(screen) + 260;
        Panels::Places places;
        places.char_box = [=](int i, Box& out) {
            out = Box{x0 + 16 * i, y0, x0 + 16 * i, y0 + 20};
            return true;
        };
        places.caret_box = [=](Box& out) {
            out = Box{x0, y0, x0, y0 + 20};
            return true;
        };
        Panels panels(places, Panels::Clicks{}, std::string(NSTemporaryDirectory().UTF8String));
        ImeSettings cfg;
        cfg.cand_font = "Microsoft JhengHei UI";  // (upstream's default: macOS draws it in its own Chinese font)
        for (NSString* look : @[ NSAppearanceNameAqua, NSAppearanceNameDarkAqua ]) {
            application.appearance = [NSAppearance appearanceNamed:look];
            NSString* suffix = [look isEqualToString:NSAppearanceNameAqua] ? @"light" : @"dark";
            auto shot = [&](NSString* name, const ImeState& s) {
                panels.update(s, cfg);
                [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.15]];
                save_windows(dir, [NSString stringWithFormat:@"%@-%@", name, suffix]);
                panels.hide();
            };
            ImeState s;
            s.composition = u"你好嗎";
            s.cursor = 3;
            s.candidates = {u"嗎", u"馬", u"媽", u"麻", u"罵", u"瑪", u"碼", u"螞", u"嘛"};
            s.cand_index = 1;
            s.cand_pages = 3;
            shot(@"candidates", s);
            s.cand_expanded = true;
            s.cand_pages = 6;
            for (int k = 0; k < 4 * 9; ++k) s.cand_grid.push_back(std::u16string(1, static_cast<char16_t>(u'一' + k * 37)));
            s.cand_grid_index = 12;
            shot(@"candidates-spread", s);
            ImeState bar;
            bar.composition = u"你好";
            bar.cursor = 1;
            bar.replacements = {u"ㄏㄠˇ", u"c襖", u"cl3"};
            bar.repl_index = 1;
            shot(@"replacement-bar", bar);
            ImeState hint;
            hint.composition = u"台";
            hint.cursor = 1;
            hint.hint = u"灣";
            shot(@"tab-hint", hint);
            ImeState tip;
            tip.composition = u"你vu;";
            tip.cursor = 4;
            tip.zhuyin_tip = u"ㄒㄧㄤ";
            tip.zhuyin_tip_at = 1;
            shot(@"zhuyin-tip", tip);
            ImeState keyboard;
            keyboard.symbol_page = 0;
            keyboard.symbol_cursor = 14;
            // (the built-in pages, as the engine sends them: 符號鍵盤自訂 #69 - the front end keeps no table)
            for (auto& name : symbols::page_names()) keyboard.symbol_names.push_back(utf16(name));
            for (size_t i = 0; i < symbols::KEYS.size(); ++i)
                keyboard.symbol_keys.push_back(utf16(to_utf8(symbols::symbol(0, static_cast<int>(i)))));
            shot(@"symbol-keyboard", keyboard);
            ImeState fill;
            fill.fill_open = true;
            fill.fill_items = {{u"sample@example.com", u"email"}, {u"王小明", u"name1"}, {u"0912345678", u"phone"},
                               {u"感謝您的幫忙", u"tks"}};
            fill.fill_index = 1;
            shot(@"quick-fill", fill);
            panels.update(ImeState{}, cfg);
            panels.show_mode(u"英", true);
            [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.15]];
            save_windows(dir, [NSString stringWithFormat:@"mode-%@", suffix]);
            panels.hide();
        }
    }
    return 0;
}
