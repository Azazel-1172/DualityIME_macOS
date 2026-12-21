// The InputMethodKit side: one DIMEInputController per text field the input method serves. It turns the
// field's key events into the front end's (frontend.h), the front end's text into marked and inserted text,
// and keeps the windows (panels.h) beside the text. The input menu (the 兩儀 icon in the menu bar) switches
// 中／英, 全形, 簡體 and the settings the Windows version has in its settings app (config.json, shared with the
// engine: the same keys and values).
#import <Carbon/Carbon.h>
#import <Cocoa/Cocoa.h>
#import <InputMethodKit/InputMethodKit.h>

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <atomic>
#include <deque>

#include "app.h"
#include "frontend.h"
#include "panels.h"

using namespace sz;
using namespace sz::mac;

@interface DIMEInputController : IMKInputController
- (id)currentClient;
- (void)engineReady;
- (sz::Frontend*)frontend;
@end

namespace {

NSHashTable<DIMEInputController*>* g_controllers;  // the live ones (weak), told when the engine is ready
dispatch_queue_t g_warm;                            // the engine's warm-up after each reply (one at a time)
// #92 (upstream engine_client.cpp: the first key after the engine starts waits on its load, not to the app as a letter):
// the engine as soon as it is loaded, before the main queue takes it; the load's end (loaded or failed); when a wait for
// it last ran out (a stuck load: no long wait again for 10 s, as upstream's kStartRetryMs)
std::atomic<EngineHost*> g_loaded_host{nullptr};
dispatch_group_t g_loading;
double g_wait_spent_at = -1e9;

NSString* ns(const std::u16string& s) {
    return [NSString stringWithCharacters:reinterpret_cast<const unichar*>(s.data()) length:s.size()];
}

std::u16string u16(NSString* s) {
    std::u16string out(s.length, u'\0');
    [s getCharacters:reinterpret_cast<unichar*>(out.data()) range:NSMakeRange(0, s.length)];
    return out;
}

// the key on a US keyboard (the input method types on the ABC layout: Standard / 大千 zhuyin is by key position)
char us_key(unsigned short code) {
    switch (code) {
        case kVK_ANSI_A: return 'a'; case kVK_ANSI_B: return 'b'; case kVK_ANSI_C: return 'c';
        case kVK_ANSI_D: return 'd'; case kVK_ANSI_E: return 'e'; case kVK_ANSI_F: return 'f';
        case kVK_ANSI_G: return 'g'; case kVK_ANSI_H: return 'h'; case kVK_ANSI_I: return 'i';
        case kVK_ANSI_J: return 'j'; case kVK_ANSI_K: return 'k'; case kVK_ANSI_L: return 'l';
        case kVK_ANSI_M: return 'm'; case kVK_ANSI_N: return 'n'; case kVK_ANSI_O: return 'o';
        case kVK_ANSI_P: return 'p'; case kVK_ANSI_Q: return 'q'; case kVK_ANSI_R: return 'r';
        case kVK_ANSI_S: return 's'; case kVK_ANSI_T: return 't'; case kVK_ANSI_U: return 'u';
        case kVK_ANSI_V: return 'v'; case kVK_ANSI_W: return 'w'; case kVK_ANSI_X: return 'x';
        case kVK_ANSI_Y: return 'y'; case kVK_ANSI_Z: return 'z';
        case kVK_ANSI_0: case kVK_ANSI_Keypad0: return '0'; case kVK_ANSI_1: case kVK_ANSI_Keypad1: return '1';
        case kVK_ANSI_2: case kVK_ANSI_Keypad2: return '2'; case kVK_ANSI_3: case kVK_ANSI_Keypad3: return '3';
        case kVK_ANSI_4: case kVK_ANSI_Keypad4: return '4'; case kVK_ANSI_5: case kVK_ANSI_Keypad5: return '5';
        case kVK_ANSI_6: case kVK_ANSI_Keypad6: return '6'; case kVK_ANSI_7: case kVK_ANSI_Keypad7: return '7';
        case kVK_ANSI_8: case kVK_ANSI_Keypad8: return '8'; case kVK_ANSI_9: case kVK_ANSI_Keypad9: return '9';
        case kVK_ANSI_Grave: return '`'; case kVK_ANSI_Minus: return '-'; case kVK_ANSI_Equal: return '=';
        case kVK_ANSI_LeftBracket: return '['; case kVK_ANSI_RightBracket: return ']';
        case kVK_ANSI_Backslash: return '\\'; case kVK_ANSI_Semicolon: return ';'; case kVK_ANSI_Quote: return '\'';
        case kVK_ANSI_Comma: return ','; case kVK_ANSI_Period: return '.'; case kVK_ANSI_Slash: return '/';
        case kVK_Space: return ' ';
        default: return 0;
    }
}

// what the key types on a US keyboard with Shift / Caps Lock (Windows' ToUnicodeEx with Control and Alt cleared): with
// Control held, macOS's charactersIgnoringModifiers can come to the input method without Shift (Ctrl+Shift+; as ";")
char32_t us_char(char key, bool shift, bool caps) {
    static const std::string plain = "`1234567890-=[]\\;',./", shifted = "~!@#$%^&*()_+{}|:\"<>?";
    if (key >= 'a' && key <= 'z') return shift != caps ? static_cast<char32_t>(key - 32) : static_cast<char32_t>(key);
    size_t i = plain.find(key);
    return shift && i != std::string::npos ? static_cast<char32_t>(shifted[i]) : static_cast<char32_t>(key);
}

bool keypad(unsigned short code) {
    switch (code) {
        case kVK_ANSI_Keypad0: case kVK_ANSI_Keypad1: case kVK_ANSI_Keypad2: case kVK_ANSI_Keypad3:
        case kVK_ANSI_Keypad4: case kVK_ANSI_Keypad5: case kVK_ANSI_Keypad6: case kVK_ANSI_Keypad7:
        case kVK_ANSI_Keypad8: case kVK_ANSI_Keypad9: case kVK_ANSI_KeypadDecimal: case kVK_ANSI_KeypadMultiply:
        case kVK_ANSI_KeypadPlus: case kVK_ANSI_KeypadDivide: case kVK_ANSI_KeypadMinus: case kVK_ANSI_KeypadEquals:
        case kVK_ANSI_KeypadClear:
            return true;
        default:
            return false;  // (its Enter is Return)
    }
}

KeyEvent key_event(NSEvent* e) {
    KeyEvent k;
    NSEventModifierFlags f = e.modifierFlags;
    k.shift = (f & NSEventModifierFlagShift) != 0;
    k.control = (f & NSEventModifierFlagControl) != 0;
    k.option = (f & NSEventModifierFlagOption) != 0;
    k.command = (f & NSEventModifierFlagCommand) != 0;
    k.caps = (f & NSEventModifierFlagCapsLock) != 0;
    k.repeat = e.isARepeat;
    unsigned short code = e.keyCode;
    static const unsigned short fkeys[12] = {kVK_F1, kVK_F2, kVK_F3, kVK_F4,  kVK_F5,  kVK_F6,
                                             kVK_F7, kVK_F8, kVK_F9, kVK_F10, kVK_F11, kVK_F12};
    switch (code) {
        case kVK_Delete: k.special = KeyEvent::Back; break;
        case kVK_ForwardDelete: k.special = KeyEvent::Delete; break;
        case kVK_Return: case kVK_ANSI_KeypadEnter: k.special = KeyEvent::Return; break;
        case kVK_Escape: k.special = KeyEvent::Escape; break;
        case kVK_LeftArrow: k.special = KeyEvent::Left; break;
        case kVK_RightArrow: k.special = KeyEvent::Right; break;
        case kVK_UpArrow: k.special = KeyEvent::Up; break;
        case kVK_DownArrow: k.special = KeyEvent::Down; break;
        case kVK_Home: k.special = KeyEvent::Home; break;
        case kVK_End: k.special = KeyEvent::End; break;
        case kVK_PageUp: k.special = KeyEvent::PageUp; break;
        case kVK_PageDown: k.special = KeyEvent::PageDown; break;
        case kVK_Tab: k.special = KeyEvent::Tab; break;
        default:
            for (int i = 0; i < 12; ++i)
                if (code == fkeys[i]) {
                    k.special = KeyEvent::Fn;
                    k.fn = i + 1;
                }
    }
    k.numpad = keypad(code);
    k.key = us_key(code);
    if (k.special == KeyEvent::None) {
        // the character with Shift and Caps Lock, without Control / Option (as Windows' ToUnicodeEx with them cleared)
        NSString* chars = (k.control || k.option) ? e.charactersIgnoringModifiers : e.characters;
        if ((k.control || k.option) && k.key && !k.numpad) {
            k.ch = us_char(k.key, k.shift, k.caps);
        } else if (chars.length) {
            unichar c = [chars characterAtIndex:0];
            k.ch = c >= 0xD800 && c < 0xDC00 && chars.length > 1
                       ? 0x10000 + ((c - 0xD800) << 10) + ([chars characterAtIndex:1] - 0xDC00)
                       : c;
        }
        // Caps Lock and Shift together type a small letter on Windows, a capital on macOS; the engine reads the
        // small letter as Shift held (only Shift makes a letter surely English)
        if (k.caps && k.shift && k.ch < 128 && std::isalpha(static_cast<int>(k.ch)))
            k.ch = static_cast<char32_t>(std::tolower(static_cast<int>(k.ch)));
        if (k.ch < 0x20 || k.ch == 0x7f) k.ch = 0;
    }
    return k;
}

// apps that draw their own text and treat Ctrl + [ ] \ ^ _ as control characters
bool terminal_app(NSString* bundle) {
    static NSSet* terminals = [NSSet setWithArray:@[
        @"com.apple.Terminal", @"com.googlecode.iterm2", @"dev.warp.Warp-Stable", @"net.kovidgoyal.kitty",
        @"org.alacritty", @"io.alacritty", @"com.github.wez.wezterm", @"com.mitchellh.ghostty", @"co.zeit.hyper"
    ]];
    return bundle && [terminals containsObject:bundle];
}

bool ours_selected_now() {
    TISInputSourceRef src = TISCopyCurrentKeyboardInputSource();
    if (!src) return false;
    NSString* bundle = (__bridge NSString*)TISGetInputSourceProperty(src, kTISPropertyBundleID);
    bool ours = [bundle isEqualToString:NSBundle.mainBundle.bundleIdentifier];
    CFRelease(src);
    return ours;
}

// a debugging log, off unless asked for: defaults write org.dualityime.inputmethod.DualityIME DebugLog -bool true
// (~/Library/Logs/DualityIME-debug.log: the keys as they come, what is sent to the app, the places the app gives)
bool dlog_on() { return [NSUserDefaults.standardUserDefaults boolForKey:@"DebugLog"]; }
void dlog(NSString* format, ...) NS_FORMAT_FUNCTION(1, 2);
void dlog(NSString* format, ...) {
    if (!dlog_on()) return;
    va_list args;
    va_start(args, format);
    NSString* line = [[NSString alloc] initWithFormat:format arguments:args];
    va_end(args);
    static NSString* path = [NSHomeDirectory() stringByAppendingPathComponent:@"Library/Logs/DualityIME-debug.log"];
    static NSDateFormatter* f = [] { NSDateFormatter* d = [NSDateFormatter new]; d.dateFormat = @"HH:mm:ss.SSS"; return d; }();
    NSString* out = [NSString stringWithFormat:@"%@ %@\n", [f stringFromDate:NSDate.date], line];
    if (FILE* fp = std::fopen(path.UTF8String, "a")) {
        std::fputs(out.UTF8String, fp);
        std::fclose(fp);
    }
}

// one of the helper apps in this bundle (Contents/SharedSupport): the settings window, 框選查詢. fresh: a new one
// each time (框選查詢: the one before makes way for it)
void open_helper(NSString* name, NSArray<NSString*>* args, bool fresh) {
    NSURL* url = [NSBundle.mainBundle.sharedSupportURL URLByAppendingPathComponent:name];
    NSWorkspaceOpenConfiguration* c = [NSWorkspaceOpenConfiguration configuration];
    c.arguments = args;
    c.activates = YES;
    c.createsNewApplicationInstance = fresh;
    [NSWorkspace.sharedWorkspace openApplicationAtURL:url configuration:c completionHandler:^(NSRunningApplication*, NSError* e) {
        if (e) NSLog(@"DualityIME: could not open %@: %@", name, e.localizedDescription);
    }];
}

bool vscode_like(NSString* bundle);

// what the front end does in the field, through the controller's client
struct Bridge : ImeClient {
    __weak DIMEInputController* owner = nil;
    NSDictionary* marked_style = nil;
    // VS Code's terminal (xterm.js): see xterm_place below
    std::deque<std::u16string> sent;  // what was sent to this field lately, each time, newest last
    size_t sent_count = 0;            // all the times something was sent (the one before sent.front(): this less sent.size())
    size_t focus_at = 0;              // sent_count when the field was chosen last (VS Code's box then shows none of it)
    bool xterm = false;         // the text being typed is in VS Code's terminal, its place put right
    double cell = 0;            // a cell's width there, learned from where the text before was typed
    double start_x = NAN, start_y = 0;  // where the text before started
    std::u16string after_start;         // sent since then (nothing else typed: then it is learned from)

    void set_marked(const std::u16string& text, int cursor) override {
        id client = [owner currentClient];
        dlog(@"  marked [%@] cursor %d", ns(text), cursor);
        if (!client) return;
        NSAttributedString* s = [[NSAttributedString alloc] initWithString:ns(text) attributes:marked_style ?: @{}];
        [client setMarkedText:s selectionRange:NSMakeRange(static_cast<NSUInteger>(cursor), 0)
             replacementRange:NSMakeRange(NSNotFound, NSNotFound)];
    }
    void insert(const std::u16string& text) override {
        id client = [owner currentClient];
        dlog(@"  insert [%@]", ns(text));
        sent.push_back(text);
        ++sent_count;
        if (sent.size() > 60) sent.pop_front();
        after_start += text;
        [client insertText:ns(text) replacementRange:NSMakeRange(NSNotFound, NSNotFound)];
    }
    bool text_before_caret(int count, std::u16string& out) override {
        id client = [owner currentClient];
        if (!client) return false;
        NSRange sel = [client selectedRange], marked = [client markedRange];
        NSUInteger end = marked.location != NSNotFound && marked.length ? marked.location : sel.location;
        if (end == NSNotFound) return false;
        NSUInteger start = end > static_cast<NSUInteger>(count) ? end - static_cast<NSUInteger>(count) : 0;
        NSAttributedString* a = [client attributedSubstringFromRange:NSMakeRange(start, end - start)];
        if (!a) return end == 0 ? (out.clear(), true) : false;  // (at the very start there is nothing to tell)
        out = u16(a.string);
        return true;
    }
    bool in_terminal() override { return terminal_app([[owner currentClient] bundleIdentifier]); }
    bool clipboard_text(std::u16string& out) override {  // ⌘V while typing (#107)
        NSString* text = [NSPasteboard.generalPasteboard stringForType:NSPasteboardTypeString];
        out = text ? u16(text) : std::u16string();
        return !out.empty();
    }
    bool embeds_terminal() override { return vscode_like([[owner currentClient] bundleIdentifier]); }
    void open_lookup() override {
        // what is selected in this field, from the field itself (InputMethodKit: no clipboard, no Accessibility);
        // nothing selected, or an app that does not tell: the window says so
        id client = [owner currentClient];
        NSString* text = @"";
        NSRange sel = client ? [client selectedRange] : NSMakeRange(NSNotFound, 0);
        if (sel.location != NSNotFound && sel.length)
            text = [[client attributedSubstringFromRange:NSMakeRange(sel.location, MIN(sel.length, (NSUInteger)256))] string] ?: @"";
        dlog(@"lookup: %lu characters selected", static_cast<unsigned long>(text.length));
        open_helper(@"DualityIMELookup.app", text.length ? @[ @"--text", text ] : @[], true);
    }
};

// a place the app told (not nothing; nor what a broken answer decodes to - VS Code's first rect gave 1e-314s, 6e10s)
bool rect_ok(NSRect r) {
    for (double v : {r.origin.x, r.origin.y, r.size.width, r.size.height})
        if (!std::isfinite(v) || std::fabs(v) > 1e6) return false;
    return !(r.origin.x == 0 && r.origin.y == 0) && r.size.height > 0;
}

// VS Code's terminal (xterm.js) takes the text in a hidden box of its own, put where the terminal's caret is. What was
// sent from it stays in that box, before what is typed now, and the app tells the places as if that were drawn
// there too: further right by the part of it the box shows (2026-12-03: 我測試 39 points, 測試看看顯4 72, the hint
// that far off). The box is as wide as the text last typed is drawn (xterm sizes it so) and scrolls to keep its
// caret in sight: what it shows of the text before is worked out from what was sent each time, in the box's font
// (Chromium's default, 13 px monospace) - today's typing worked out again from the log: within about 10 points of
// where the terminal drew the text, most of the time. Keys going to the app (Backspace, the arrows) move the terminal's caret, not the box's text: the
// same is taken off. Only when the text before is what this input method sent (in VS Code's editor it is the file's
// own text, drawn there). The rest of the text is then worked out in the terminal's cells, as in a terminal; a
// cell's width learned from how far the text moved after something was sent.
bool vscode_like(NSString* bundle) {
    static NSSet* apps = [NSSet setWithArray:@[
        @"com.microsoft.VSCode", @"com.microsoft.VSCodeInsiders", @"com.vscodium", @"com.exafunction.windsurf",
        @"com.todesktop.230313mxl4v8h"  // (Cursor)
    ]];
    return bundle && [apps containsObject:bundle];
}

double hidden_box_width(const std::u16string& text) {
    static NSFont* font = [NSFont fontWithName:@"Menlo-Regular" size:13]
                              ?: [NSFont monospacedSystemFontOfSize:13 weight:NSFontWeightRegular];
    return [ns(text) sizeWithAttributes:@{NSFontAttributeName : font}].width;
}

void xterm_place(id client, Bridge& b, NSRect told, Box& out) {
    b.xterm = false;
    if (!vscode_like([client bundleIdentifier]) || told.size.width > 1) return;
    NSRange marked = [client markedRange];
    double h = out.height(), cell = b.cell > 0 ? b.cell : h * 0.6;
    if (marked.location != NSNotFound && marked.location > 0 && marked.location <= 400) {
        NSAttributedString* a = [client attributedSubstringFromRange:NSMakeRange(0, marked.location)];
        std::u16string before = a ? u16(a.string) : std::u16string();
        // the times it was sent that make it up, oldest first (the first maybe in part)
        struct Part {
            std::u16string in_box, as_sent;
            size_t count;  // (which time it was sent: sent_count then)
        };
        std::vector<Part> parts;  // oldest first
        size_t left = before.size(), count = b.sent_count;
        for (auto it = b.sent.rbegin(); it != b.sent.rend() && left; ++it, --count) {
            size_t n = std::min(left, it->size());
            parts.insert(parts.begin(), Part{it->substr(it->size() - n), *it, count});
            left -= n;
        }
        std::u16string joined;
        for (auto& p : parts) joined += p.in_box;
        if (before.size() == marked.location && !left && joined == before && before.find(u'\n') == std::u16string::npos) {
            // of the text before, what the box shows: each time something is sent the box is as wide as it was drawn
            // (xterm's own box for the text being typed: a cell for a letter, Chinese at the font's size - about
            // 5/3 of a cell; 2026-12-03 within 10 points), scrolled to keep its caret in sight; when the field was
            // chosen again (VS Code's window or panel left and back) it shows none of what was before
            double shown = 0;
            for (auto& p : parts) {
                if (p.count <= b.focus_at) continue;
                double drawn = 0;
                for (char16_t ch : p.as_sent) {
                    if (ch >= 0xDC00 && ch <= 0xDFFF) continue;
                    drawn += terminal_cells(std::u16string(1, ch)) == 2 ? cell * 5 / 3 : cell;
                }
                shown = std::min(shown + hidden_box_width(p.in_box), drawn);
            }
            out.left -= shown;
            out.right -= shown;
            b.xterm = true;
            dlog(@"  VS Code's terminal: [%@] before the text in its box, %.1f of it shown: that far to the left",
                 ns(before), shown);
        }
    }
    if (b.xterm && !b.after_start.empty() && std::isfinite(b.start_x) && std::fabs(out.top - b.start_y) < 1) {
        int n = terminal_cells(b.after_start);
        double w = n ? (out.left - b.start_x) / n : 0;
        if (w >= h / 4 && w <= h) {
            b.cell = w;
            dlog(@"  VS Code's terminal: a cell %.2f wide", w);
        }
    }
    b.start_x = out.left;
    b.start_y = out.top;
    b.after_start.clear();
    if (b.xterm) out.right = out.left + (b.cell > 0 ? b.cell : h * 0.6);  // (one cell: Panels works the rest out)
}

// Asked of the app's text field through InputMethodKit. A field that changed or went away meanwhile (its text sent,
// the focus elsewhere) can make InputMethodKit raise an exception: taken as "not told", never let through - it would
// end the input method (2026-11-27 to 12-02: 18 times, while a box was being put in place).
template <class F>
bool ask_app(const char* what, F f) {
    @try {
        return f();
    } @catch (NSException* e) {
        NSLog(@"DualityIME: asking the app %s failed: %@ %@", what, e.name, e.reason);
        return false;
    }
}

// Everywhere macOS calls in (a key, the field chosen or left, the input menu, a click on a window, a block on a
// queue): nothing may get out of there - an exception ends the input method and leaves the user on ABC. It goes to
// the system log instead ("DualityIME: ... failed"); false if so.
template <class F>
bool guarded(const char* what, F f) {
    @try {
        try {
            f();
            return true;
        } catch (const std::exception& e) {
            NSLog(@"DualityIME: %s failed: %s", what, e.what());
        }
    } @catch (NSException* e) {
        NSLog(@"DualityIME: %s failed: %@ %@", what, e.name, e.reason);
    } @catch (...) {
        NSLog(@"DualityIME: %s failed", what);
    }
    return false;
}

}  // namespace

@implementation DIMEInputController {
    id _client;
    std::unique_ptr<Bridge> _bridge;
    std::unique_ptr<Panels> _panels;
    std::unique_ptr<Frontend> _fe;
}

- (instancetype)initWithServer:(IMKServer*)server delegate:(id)delegate client:(id)client {
    self = [super initWithServer:server delegate:delegate client:client];
    if (!self) return nil;
    _client = client;
    _bridge = std::make_unique<Bridge>();
    _bridge->owner = self;
    _bridge->marked_style = [self markForStyle:kTSMHiliteConvertedText atRange:NSMakeRange(NSNotFound, 0)];
    __weak DIMEInputController* weak = self;
    Panels::Places places;
    places.char_box = [weak](int i, Box& out) {
        return ask_app("where a character is", [&] {
            id c = [weak currentClient];
            if (!c) return false;
            NSRect r = NSZeroRect;
            NSDictionary* attrs = [c attributesForCharacterIndex:static_cast<NSUInteger>(i) lineHeightRectangle:&r];
            if (dlog_on()) {  // (only then: one more question to the app each time)
                id font = [attrs isKindOfClass:NSDictionary.class] ? attrs[NSFontAttributeName] : nil;
                NSString* face = [font isKindOfClass:NSFont.class]
                                     ? [NSString stringWithFormat:@"%@ %.2f", [font fontName], [font pointSize]]
                                     : @"-";
                dlog(@"  char %d at %@ (marked %@, selected %@, font %@, %@)", i, NSStringFromRect(r),
                     NSStringFromRange([c markedRange]), NSStringFromRange([c selectedRange]), face,
                     [c bundleIdentifier]);
            }
            if (!rect_ok(r)) return false;
            NSScreen* top = NSScreen.screens.firstObject;
            double h = top ? NSMaxY(top.frame) : 0;
            out = Box{NSMinX(r), h - NSMaxY(r), NSMaxX(r), h - NSMinY(r)};
            if (DIMEInputController* me = weak; me && i == 0) xterm_place(c, *me->_bridge, r, out);
            return true;
        });
    };
    places.caret_box = [weak](Box& out) {
        return ask_app("where the caret is", [&] {
            id c = [weak currentClient];
            if (!c) return false;
            NSRect r = NSZeroRect;
            [c attributesForCharacterIndex:0 lineHeightRectangle:&r];
            if (!rect_ok(r)) {
                NSRange sel = [c selectedRange];
                if (sel.location != NSNotFound)
                    r = [c firstRectForCharacterRange:NSMakeRange(sel.location, 0) actualRange:nil];
            }
            if (!rect_ok(r)) return false;
            NSScreen* top = NSScreen.screens.firstObject;
            double h = top ? NSMaxY(top.frame) : 0;
            out = Box{NSMinX(r), h - NSMaxY(r), NSMaxX(r), h - NSMinY(r)};
            return true;
        });
    };
    places.log = [](const std::string& line) { if (dlog_on()) dlog(@"%s", line.c_str()); };
    places.terminal = [weak] {
        return ask_app("which app it is", [&] {
            DIMEInputController* me = weak;
            return terminal_app([[weak currentClient] bundleIdentifier]) || (me && me->_bridge->xterm);
        });
    };
    places.window_level = [weak] {
        int level = 0;
        ask_app("its window's level", [&] {
            id<IMKTextInput> c = [weak currentClient];
            level = c ? static_cast<int>([c windowLevel]) : 0;
            return true;
        });
        return level;
    };
    Panels::Clicks clicks;
    // (a click on one of the windows: through AppKit's mouse handling, where an exception ends the input method too)
    auto click = [weak](const char* what, auto f) {
        guarded(what, [&] { if (Frontend* fe = [weak frontend]) f(*fe); });
    };
    clicks.pick = [click](int i) { click("a click on a candidate", [&](Frontend& fe) { fe.pick_candidate(i); }); };
    clicks.pick_at = [click](int i) { click("a click on a candidate", [&](Frontend& fe) { fe.pick_candidate_at(i); }); };
    clicks.pick_replacement = [click](int i) {
        click("a click on the replacement bar", [&](Frontend& fe) { fe.pick_replacement(i); });
    };
    clicks.pick_fill = [click](int i) { click("a click on 快速填入", [&](Frontend& fe) { fe.pick_fill(i); }); };
    clicks.symbol_page = [click](int p) {
        click("a click on the symbol keyboard", [&](Frontend& fe) { fe.symbol_page(p); });
    };
    clicks.symbol_key = [click](char k) {
        click("a click on the symbol keyboard", [&](Frontend& fe) { fe.symbol_key(k); });
    };
    clicks.candidates_op = [click](const char* op) {
        click("a click on the candidates", [&](Frontend& fe) { fe.candidates_op(op); });
    };
    clicks.close_symbols = [click] {
        click("closing the symbol keyboard", [&](Frontend& fe) { fe.close_symbols(); });
    };
    _panels = std::make_unique<Panels>(std::move(places), std::move(clicks), app().user_dir);
    _fe = std::make_unique<Frontend>(app().host.get(), *_bridge, *_panels, app().mode,
                                     [](std::function<void()> job) {
                                         dispatch_async(g_warm, ^{ guarded("the warm-up", job); });
                                     });
    [g_controllers addObject:self];
    return self;
}

- (Frontend*)frontend {
    return _fe.get();
}

- (id)currentClient {
    return _client ?: self.client;
}

- (void)engineReady {
    guarded("starting the engine", [&] { if (_fe) _fe->set_host(app().host.get()); });
}

// #92: a key while the engine still loads (the input method just started: after login, an update, a crash) waits for
// the load - until 2.5 s after the key at most, as upstream's first key does (kStartWaitMs) - not to the app as a
// letter. A wait that runs out: the load is stuck, keys go to the app again, and none waits for 10 s
- (void)waitForEngine:(NSEvent*)event {
    if (app().host || !g_loading) return;
    double now = NSProcessInfo.processInfo.systemUptime;
    if (now - g_wait_spent_at < 10) return;
    double left = std::max(0.1, 2.5 - std::max(0.0, now - event.timestamp));
    if (dispatch_group_wait(g_loading, dispatch_time(DISPATCH_TIME_NOW, static_cast<int64_t>(left * NSEC_PER_SEC))) != 0) {
        g_wait_spent_at = NSProcessInfo.processInfo.systemUptime;
        dlog(@"the engine still loading after %.1f s: the key to the app", left);
        return;
    }
    take_loaded_engine();
}

- (NSUInteger)recognizedEvents:(id)sender {
    return NSEventMaskKeyDown | NSEventMaskFlagsChanged;
}

- (BOOL)handleEvent:(NSEvent*)event client:(id)sender {
    if (sender) _client = sender;
    if (!_fe) return NO;
    if (event.type == NSEventTypeFlagsChanged) {
        NSEventModifierFlags f = event.modifierFlags;
        dlog(@"flags %lx code %d (%@) english %d", (unsigned long)f, event.keyCode, [_client bundleIdentifier], app().mode.english);
        guarded("a modifier key", [&] {
            _fe->modifiers(f & NSEventModifierFlagShift, f & NSEventModifierFlagControl, f & NSEventModifierFlagOption,
                           f & NSEventModifierFlagCommand, event.timestamp);
        });
        return NO;  // (the modifier keys go on to the app)
    }
    if (event.type != NSEventTypeKeyDown) return NO;
    [self waitForEngine:event];
    KeyEvent k = key_event(event);
    dlog(@"key code %d chars [%@] plain [%@] flags %lx -> key '%c' ch U+%04X shift %d ctrl %d opt %d (%@) english %d",
         event.keyCode, event.characters, event.charactersIgnoringModifiers, (unsigned long)event.modifierFlags,
         k.key ? k.key : '-', static_cast<unsigned>(k.ch), k.shift, k.control, k.option, [_client bundleIdentifier],
         app().mode.english);
    bool took = false;  // (failed: the key goes to the app instead)
    guarded("a key", [&] { took = _fe->key_down(k); });
    dlog(@"  -> %s, english %d", took ? "taken" : "to the app", app().mode.english);
    if (!took) {  // (the caret may move there: where the text before started is no help any more)
        _bridge->start_x = NAN;
        _bridge->after_start.clear();
    }
    return took;
}

- (void)activateServer:(id)sender {
    if (sender) _client = sender;
    guarded("choosing the field", [&] {
        // Standard / 大千 zhuyin is by key position: the keys as on the ABC layout, whatever the user types English with
        [sender overrideKeyboardWithKeyboardNamed:@"com.apple.keylayout.ABC"];
        // (chosen just now, not a change of field: 開啟時的模式 applies; macOS may tell either before or after this)
        bool switched_to = app().just_switched || !app().ours_selected;
        dlog(@"activate (%@) switched_to %d english %d", [sender bundleIdentifier], switched_to, app().mode.english);
        _bridge->focus_at = _bridge->sent_count;
        _bridge->start_x = NAN;  // (where the text before started: maybe another field's)
        app().just_switched = false;
        app().ours_selected = true;
        if (_fe) _fe->activate(switched_to);
    });
}

- (void)deactivateServer:(id)sender {
    guarded("leaving the field", [&] { dlog(@"deactivate (%@)", [sender bundleIdentifier]); });
    [self leaveField];
    app().ours_selected = ours_selected_now();
}

- (void)commitComposition:(id)sender {
    // the app wants the text now (a click elsewhere in it): what is shown stays, nothing is learned from it
    if (sender) _client = sender;
    [self leaveField];
}

- (void)leaveField {
    // (the field may be gone already)
    if (!guarded("leaving the field", [&] { if (_fe) _fe->leave(); }))
        guarded("hiding the windows", [&] { if (_panels) _panels->hide(); });
}

- (void)dealloc {
    _fe.reset();  // (before the bridge and the windows it uses)
    _panels.reset();
}

// ---- the input menu ----------------------------------------------------------------------------------------------------

- (NSMenuItem*)item:(NSString*)title action:(SEL)action key:(NSString*)key value:(id)value on:(BOOL)on {
    NSMenuItem* m = [[NSMenuItem alloc] initWithTitle:title action:action keyEquivalent:@""];
    m.target = self;
    m.representedObject = key ? @{@"key" : key, @"value" : value ?: NSNull.null} : nil;
    m.state = on ? NSControlStateValueOn : NSControlStateValueOff;
    return m;
}

- (Json)setting:(NSString*)key {
    return app().host ? app().host->setting(key.UTF8String) : Json();
}

- (NSMenuItem*)toggle:(NSString*)title key:(NSString*)key {
    Json v = [self setting:key];
    return [self item:title action:@selector(setSetting:) key:key value:@(!(v.is_bool() && v.as_bool())) on:v.is_bool() && v.as_bool()];
}

- (NSMenuItem*)choice:(NSString*)title key:(NSString*)key options:(NSArray*)options {
    // options: @[@[title, value], ...] (values: NSString or NSNumber)
    Json v = [self setting:key];
    NSMenuItem* parent = [[NSMenuItem alloc] initWithTitle:title action:nil keyEquivalent:@""];
    NSMenu* sub = [[NSMenu alloc] initWithTitle:title];
    for (NSArray* o in options) {
        id value = o[1];
        BOOL on = [value isKindOfClass:NSString.class]
                      ? (v.is_string() && v.as_string() == std::string([value UTF8String]))
                      : (v.is_number() && v.as_number() == [value doubleValue]);
        [sub addItem:[self item:o[0] action:@selector(setSetting:) key:key value:value on:on]];
    }
    parent.submenu = sub;
    return parent;
}

- (NSMenu*)menu {
    NSMenu* m = nil;
    if (!guarded("the input menu", [&] { m = [self buildMenu]; })) {
        m = [[NSMenu alloc] initWithTitle:@"兩儀輸入法"];
        [m addItem:[self item:@"設定…" action:@selector(openSettings:) key:nil value:nil on:NO]];
    }
    return m;
}

- (NSMenu*)buildMenu {
    NSMenu* m = [[NSMenu alloc] initWithTitle:@"兩儀輸入法"];
    if (!app().host) {
        [m addItemWithTitle:@"載入詞庫中…" action:nil keyEquivalent:@""];
        return m;
    }
    const ImeMode& mode = app().mode;
    const ImeSettings& cfg = _fe ? _fe->settings() : ImeSettings{};
    // the modes: 中英混打／純英文 (the Chinese side), and with 日文輸入 on 中日混打／純日文 (#36: upstream's taskbar menu
    // switches Chinese <-> Japanese, a Shift tap 中日混打 <-> 純日文 there) and the kana lock in use, ticked
    bool ja = cfg.ja_enabled && mode.japanese;
    [m addItem:[self item:@"中英混打" action:@selector(setMode:) key:nil value:nil on:!ja && !mode.english]];
    [m addItem:[self item:@"純英文" action:@selector(setMode:) key:nil value:nil on:!ja && mode.english]];
    if (cfg.ja_enabled) {
        [m addItem:[self item:@"中日混打" action:@selector(setMode:) key:nil value:nil on:ja && mode.ja_mixed]];
        [m addItem:[self item:@"純日文" action:@selector(setMode:) key:nil value:nil on:ja && !mode.ja_mixed]];
    }
    if (ja) {
        std::string lock = _fe ? _fe->state().kana_lock : "auto";
        [m addItem:[self item:@"　自動判斷假名" action:@selector(setKanaLock:) key:@"kana" value:@"auto" on:lock == "auto"]];
        [m addItem:[self item:@"　只打平假名" action:@selector(setKanaLock:) key:@"kana" value:@"hira" on:lock == "hira"]];
        [m addItem:[self item:@"　只打片假名" action:@selector(setKanaLock:) key:@"kana" value:@"kata" on:lock == "kata"]];
    }
    [m addItem:[self item:@"全形（Shift＋空白鍵）" action:@selector(toggleFullWidth:) key:nil value:nil on:cfg.full_width]];
    [m addItem:[self item:@"簡體輸出" action:@selector(toggleSimplified:) key:nil value:nil on:cfg.simplified]];
    [m addItem:NSMenuItem.separatorItem];
    [m addItem:[self toggle:@"注音自動校正" key:@"autocorrect"]];
    [m addItem:[self toggle:@"長句選字加強" key:@"long_sentence"]];
    NSMutableArray* tiers = [NSMutableArray arrayWithObject:@[ @"輕量", @"light" ]];
    if (app().host->has_tier("plus")) [tiers addObject:@[ @"加強", @"plus" ]];
    if (app().host->has_tier("max")) [tiers addObject:@[ @"最強", @"max" ]];
    if (tiers.count > 1) [m addItem:[self choice:@"選字模型" key:@"lm_model" options:tiers]];
    [m addItem:[self toggle:@"參考剛送出的字" key:@"lm_context"]];
    [m addItem:[self toggle:@"Tab 智慧補字" key:@"completion"]];
    [m addItem:[self toggle:@"自動記憶常用英文與 Email" key:@"remember_words"]];
    [m addItem:[self toggle:@"Control＋標點打全形" key:@"ctrl_full_punct"]];
    [m addItem:[self choice:@"標點符號" key:@"punctuation" options:@[ @[ @"半形 , . ?", @"half" ], @[ @"全形 ，。？", @"full" ] ]]];
    [m addItem:[self choice:@"打字過程顯示" key:@"preview"
                    options:@[ @[ @"按鍵＋下方注音", @"keys_hint" ], @[ @"只顯示按鍵", @"keys" ], @[ @"直接顯示注音", @"zhuyin" ] ]]];
    [m addItem:[self toggle:@"Shift 切換中英" key:@"shift_toggle"]];
    NSArray* starts = cfg.ja_enabled ? @[ @[ @"中英混打", @"mixed" ], @[ @"中日混打", @"ja_mixed" ], @[ @"純日文", @"ja_only" ],
                                          @[ @"純英文", @"english" ] ]
                                     : @[ @[ @"中英混打", @"mixed" ], @[ @"純英文", @"english" ] ];
    [m addItem:[self choice:@"開啟時的模式" key:@"start_mode" options:starts]];
    [m addItem:[self toggle:@"日文輸入" key:@"ja_enabled"]];
    [m addItem:NSMenuItem.separatorItem];
    [m addItem:[self choice:@"候選字排列" key:@"cand_layout"
                    options:@[ @[ @"一欄", @"column" ], @[ @"一排", @"row" ], @[ @"格子", @"grid" ] ]]];
    // (the settings page's sizes: 小 中 大 特大)
    [m addItem:[self choice:@"候選字視窗大小" key:@"cand_font_size"
                    options:@[ @[ @"小", @14 ], @[ @"中", @18 ], @[ @"大", @22 ], @[ @"特大", @26 ] ]]];
    [m addItem:[self toggle:@"符號鍵盤選完不關" key:@"symbols_stay_open"]];
    [m addItem:NSMenuItem.separatorItem];
    [m addItem:[self toggle:@"連按 Control 框選查詢" key:@"lookup"]];
    [m addItem:NSMenuItem.separatorItem];
    [m addItem:[self item:@"設定…（個人詞庫、快速填入、外觀、備份）" action:@selector(openSettings:) key:nil value:nil on:NO]];
    [m addItem:[self item:@"打開使用者資料夾" action:@selector(openUserFolder:) key:nil value:nil on:NO]];
    NSString* version = NSBundle.mainBundle.infoDictionary[@"CFBundleShortVersionString"];
    [m addItem:[self item:[NSString stringWithFormat:@"兩儀輸入法 %@", version] action:nil key:nil value:nil on:NO]];
    return m;
}

// (an input menu's action gets the menu item inside a dictionary)
static NSMenuItem* menu_item(id sender) {
    if ([sender isKindOfClass:NSDictionary.class]) return [sender objectForKey:kIMKCommandMenuItemName];
    return [sender isKindOfClass:NSMenuItem.class] ? sender : nil;
}

- (void)setMode:(id)sender {
    guarded("the input menu", [&] {
        NSMenuItem* item = menu_item(sender);
        if (!_fe) return;
        NSString* t = item.title;
        bool ja = [t isEqualToString:@"中日混打"] || [t isEqualToString:@"純日文"];
        if (ja != _fe->japanese_mode()) _fe->switch_side();  // (what is typed sent first, as Ctrl+F2)
        if (ja) {
            if ([t isEqualToString:@"中日混打"] != _fe->ja_mixed_mode()) _fe->toggle_ja_mode();
        } else if ([t isEqualToString:@"純英文"] != _fe->english()) {
            _fe->toggle_mode();
        }
    });
}

- (void)setKanaLock:(id)sender {
    guarded("the input menu", [&] {
        NSString* lock = menu_item(sender).representedObject[@"value"];
        if (_fe && [lock isKindOfClass:NSString.class]) _fe->set_kana_lock(lock.UTF8String);
    });
}

- (void)toggleFullWidth:(id)sender {
    guarded("the input menu", [&] { if (_fe) _fe->toggle_full_width(); });
}

- (void)toggleSimplified:(id)sender {
    guarded("the input menu", [&] { if (_fe) _fe->toggle_simplified(); });
}

- (void)setSetting:(id)sender {
    guarded("the input menu", [&] { [self saveSetting:sender]; });
}

- (void)saveSetting:(id)sender {
    NSDictionary* what = menu_item(sender).representedObject;
    NSString* key = what[@"key"];
    id value = what[@"value"];
    if (!key || !app().host) return;
    Json v;
    if ([value isKindOfClass:NSString.class]) v = Json(std::string([value UTF8String]));
    else if (CFGetTypeID((__bridge CFTypeRef)value) == CFBooleanGetTypeID()) v = Json(static_cast<bool>([value boolValue]));
    else if ([value isKindOfClass:NSNumber.class]) v = Json([value intValue]);
    else return;
    if ([key isEqualToString:@"cand_layout"]) {
        // (as the settings app writes it: cand_per_row too, for versions reading only that - candlayout.h)
        app().host->save_setting("cand_per_row", Json([value isEqualToString:@"row"] ? 9 : 1));
    }
    app().host->save_setting(key.UTF8String, v);
}

- (void)openSettings:(id)sender {
    open_helper(@"DualityIMESettings.app", @[], false);
}

- (void)openUserFolder:(id)sender {
    NSString* dir = [NSString stringWithUTF8String:app().user_dir.c_str()];
    [NSFileManager.defaultManager createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:nil];
    [NSWorkspace.sharedWorkspace openURL:[NSURL fileURLWithPath:dir]];
}

@end

namespace sz::mac {

App& app() {
    static App a;
    return a;
}

void start_engine() {
    g_controllers = [NSHashTable weakObjectsHashTable];
    g_warm = dispatch_queue_create("DualityIME.warm", DISPATCH_QUEUE_SERIAL);
    App& a = app();
    a.data_dir = std::string(NSBundle.mainBundle.resourcePath.UTF8String) + "/data";
    NSString* support = NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES).firstObject;
    a.user_dir = std::string([support stringByAppendingPathComponent:@"DualityIME"].UTF8String);
    // (development: another dictionary or memory folder - the tests never use the real one)
    if (const char* d = std::getenv("DUALITYIME_DATA_DIR")) a.data_dir = d;
    if (const char* u = std::getenv("DUALITYIME_USER_DIR")) a.user_dir = u;
    a.ours_selected = ours_selected_now();
    [NSDistributedNotificationCenter.defaultCenter
        addObserverForName:(__bridge NSString*)kTISNotifySelectedKeyboardInputSourceChanged
                    object:nil
                     queue:NSOperationQueue.mainQueue
                usingBlock:^(NSNotification*) {
                    bool now = ours_selected_now();
                    if (now && !app().ours_selected) app().just_switched = true;
                    app().ours_selected = now;
                }];
    std::string data = a.data_dir, user = a.user_dir;
    g_loading = dispatch_group_create();
    dispatch_group_enter(g_loading);
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        std::unique_ptr<EngineHost> host;
        guarded("loading the dictionary", [&] { host = std::make_unique<EngineHost>(data, user); });
        if (!host || !host->ok()) {
            NSLog(@"DualityIME: no dictionary in %s", data.c_str());
            dispatch_group_leave(g_loading);
            return;
        }
        g_loaded_host = host.release();
        dispatch_group_leave(g_loading);  // (a key waiting for it, waitForEngine, takes it now)
        dispatch_async(dispatch_get_main_queue(), ^{ take_loaded_engine(); });
    });
}

// the engine loaded, to every input controller (on the main queue: once - a key waiting for it, or the load's own block)
void take_loaded_engine() {
    EngineHost* ready = g_loaded_host.exchange(nullptr);
    if (!ready) return;
    app().host.reset(ready);
    for (DIMEInputController* c in g_controllers) [c engineReady];
    // (make live: told when the keys can be typed)
    if (const char* f = std::getenv("DUALITYIME_READY_FILE"))
        if (FILE* out = std::fopen(f, "w")) std::fclose(out);
}

}  // namespace sz::mac
