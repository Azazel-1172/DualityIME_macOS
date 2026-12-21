// make live: upstream's end-to-end key scripts (cpp/tools/*.txt) typed into a real text view through the
// installed input method (~/Library/Input Methods/DualityIME.app) - make e2e's cases again, with macOS's text
// input (InputMethodKit) and an app's own text view in between, as e2e.ps1 types them into a real window on
// Windows. make e2e checks the front end; this checks the input method as installed: its process, how
// controller.mm reads the keys macOS sends and puts the marked and inserted text in the field, its windows.
//
//   dime_live [-v] [--app DualityIME.app] [case files...]   (none: every cpp/tools/*.txt with a case line)
//   dime_live --plain    the test window alone, no input method: its keys checked against make e2e's field
//
// Each file: the input method is started afresh with a memory folder of its own (DUALITYIME_USER_DIR: your typing
// memory is neither read nor changed - checked at the end), a window with a text view comes to the front (a
// process for each file: dime_live --field) and chooses 兩儀輸入法, the lines are typed as the keyboard sends them,
// and the input source you had is chosen again. Keys the input method leaves to the app do in the text view what
// they do in make e2e's pretend field: a text box as on Windows (Home and Up go to the line's start, End and Down
// to its end, Esc and shortcuts do nothing), with no automatic capitals, quotes or predictions.
// It needs the screen unlocked and secure input off (a password field, Terminal's Secure Keyboard Entry: macOS
// turns input methods off then), and takes the keyboard focus for a few minutes: don't type meanwhile.
#import <Carbon/Carbon.h>
#import <Cocoa/Cocoa.h>

#include <fcntl.h>
#include <libproc.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "keyscript.h"

extern char** environ;

using namespace sz;
using namespace sz::keyscript;

namespace {

volatile sig_atomic_t g_stop = 0;  // Ctrl+C (or the run's end in a hurry): stop after the line being typed
void on_signal(int) { g_stop = 1; }

double now() { return NSProcessInfo.processInfo.systemUptime; }
std::string str(NSString* s) { return s ? std::string(s.UTF8String) : std::string(); }
NSString* ns(const std::string& s) { return [NSString stringWithUTF8String:s.c_str()]; }

// ---- input sources --------------------------------------------------------------------------------------------------

NSString* source_id(TISInputSourceRef s) {
    return s ? (__bridge NSString*)TISGetInputSourceProperty(s, kTISPropertyInputSourceID) : nil;
}

NSString* current_source() {
    TISInputSourceRef s = TISCopyCurrentKeyboardInputSource();
    NSString* sid = source_id(s);
    if (s) CFRelease(s);
    return sid;
}

OSStatus select_source(NSString* sid) {
    NSDictionary* q = @{(__bridge NSString*)kTISPropertyInputSourceID : sid ?: @""};
    NSArray* list = CFBridgingRelease(TISCreateInputSourceList((__bridge CFDictionaryRef)q, true));
    return list.count ? TISSelectInputSource((__bridge TISInputSourceRef)list[0]) : paramErr;
}

// what is chosen to type with the input method (its mode); nil if macOS does not know it
NSString* source_of(NSString* bundle, bool& enabled) {
    NSDictionary* q = @{(__bridge NSString*)kTISPropertyBundleID : bundle};
    NSArray* list = CFBridgingRelease(TISCreateInputSourceList((__bridge CFDictionaryRef)q, true));
    NSString* found = nil;
    bool method = true;  // the input method itself enabled (its modes say enabled by default whether it is or not)
    for (id o in list) {
        auto s = (__bridge TISInputSourceRef)o;
        bool on = CFBooleanGetValue((CFBooleanRef)TISGetInputSourceProperty(s, kTISPropertyInputSourceIsEnabled));
        NSString* type = (__bridge NSString*)TISGetInputSourceProperty(s, kTISPropertyInputSourceType);
        if ([type isEqualToString:(__bridge NSString*)kTISTypeKeyboardInputMethodModeEnabled]) method = on;
        if (!CFBooleanGetValue((CFBooleanRef)TISGetInputSourceProperty(s, kTISPropertyInputSourceIsSelectCapable)))
            continue;
        if (found && ![type isEqualToString:(__bridge NSString*)kTISTypeKeyboardInputMode]) continue;  // (a mode first)
        found = source_id(s);
        enabled = on;
    }
    enabled = enabled && method;
    return found;
}

NSString* ascii_layout() {
    TISInputSourceRef s = TISCopyCurrentASCIICapableKeyboardLayoutInputSource();
    NSString* sid = source_id(s);
    if (s) CFRelease(s);
    return sid;
}

// why macOS has input methods off ("" if it has not); secure: also when an app holds secure input
std::string input_methods_off(bool secure) {
    NSDictionary* s = CFBridgingRelease(CGSessionCopyCurrentDictionary());
    if (!s) return "no screen session here (ssh?): run make live in a terminal on the Mac";
    if ([s[@"CGSSessionScreenIsLocked"] boolValue])
        return "the screen is locked - macOS turns input methods off then. Unlock it and run make live again";
    if (secure && IsSecureEventInputEnabled()) {
        int pid = [s[@"kCGSSessionSecureInputPID"] intValue];
        char name[2 * MAXCOMLEN + 1] = "?";
        if (pid > 0) proc_name(pid, name, sizeof name);
        return std::string("secure input is on (") + name + ", pid " + std::to_string(pid) +
               ") - macOS turns input methods off then: a password field, or Terminal's Secure Keyboard Entry";
    }
    return "";
}

// ---- the test window ----------------------------------------------------------------------------------------------

// the app's events for a while (the input method's answers come in with them)
void run_for(double seconds) {
    NSDate* until = [NSDate dateWithTimeIntervalSinceNow:seconds];
    while (until.timeIntervalSinceNow > 0) {
        NSEvent* e = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:until inMode:NSDefaultRunLoopMode dequeue:YES];
        if (e) [NSApp sendEvent:e];
    }
}

bool wait_for_source(NSString* sid, double seconds) {
    for (double end = now() + seconds; ![current_source() isEqualToString:sid];) {
        if (now() > end) return false;
        run_for(0.02);
    }
    return true;
}

struct Look {
    std::string text;
    NSRange marked, selected;
    bool operator==(const Look& o) const {
        return text == o.text && NSEqualRanges(marked, o.marked) && NSEqualRanges(selected, o.selected);
    }
};

Look look(NSTextView* v) { return {str(v.string), v.markedRange, v.selectedRange}; }

// after a key: the app's events until the field stays the same a while (the input method answers each key before
// the app goes on, but what it puts in the field can come a moment later)
void settle(NSTextView* v, double quiet = 0.02) {
    double start = now(), changed = start;
    Look was = look(v);
    while (now() - start < 5) {
        run_for(0.003);
        Look is = look(v);
        if (!(is == was)) {
            was = is;
            changed = now();
        } else if (now() - changed >= quiet) {
            return;
        }
    }
}

}  // namespace

// a text view that does with the keys the input method leaves what make e2e's pretend field does (a text box as on
// Windows)
@interface DIMELiveTextView : NSTextView
@end

@implementation DIMELiveTextView

- (void)doCommandBySelector:(SEL)action {
    NSEvent* e = NSApp.currentEvent;
    if (e.type == NSEventTypeKeyDown &&
        (e.modifierFlags & (NSEventModifierFlagControl | NSEventModifierFlagOption | NSEventModifierFlagCommand)))
        return;  // (shortcuts: a plain box does nothing with these)
    static NSDictionary<NSString*, NSString*>* as = @{
        @"moveUp:" : @"moveToBeginningOfParagraph:",
        @"moveToBeginningOfLine:" : @"moveToBeginningOfParagraph:",
        @"moveToLeftEndOfLine:" : @"moveToBeginningOfParagraph:",
        @"moveToBeginningOfDocument:" : @"moveToBeginningOfParagraph:",
        @"scrollToBeginningOfDocument:" : @"moveToBeginningOfParagraph:",
        @"moveDown:" : @"moveToEndOfParagraph:",
        @"moveToEndOfLine:" : @"moveToEndOfParagraph:",
        @"moveToRightEndOfLine:" : @"moveToEndOfParagraph:",
        @"moveToEndOfDocument:" : @"moveToEndOfParagraph:",
        @"scrollToEndOfDocument:" : @"moveToEndOfParagraph:",
        @"cancelOperation:" : @"",  // (Esc: NSTextView would offer completions)
        @"complete:" : @"",
        @"pageUp:" : @"",
        @"pageDown:" : @"",
        @"scrollPageUp:" : @"",
        @"scrollPageDown:" : @"",
        @"insertBacktab:" : @"",
    };
    NSString* to = as[NSStringFromSelector(action)];
    if (to && !to.length) return;
    [super doCommandBySelector:to ? NSSelectorFromString(to) : action];
}

- (void)insertText:(id)text replacementRange:(NSRange)range {
    NSString* s = [text isKindOfClass:NSAttributedString.class] ? [text string] : text;
    if (s.length == 1 && ([s characterAtIndex:0] < 0x20 || [s characterAtIndex:0] == 0x7f) &&
        [s characterAtIndex:0] != '\n' && [s characterAtIndex:0] != '\t')
        return;  // (a control character: a plain box types nothing)
    [super insertText:text replacementRange:range];
}

@end

namespace {

// the defaults the window starts with (as arguments: over the user's own): text typed as typed
const char* const kPlainText[] = {
    "-NSAutomaticCapitalizationEnabled",    "NO", "-NSAutomaticPeriodSubstitutionEnabled", "NO",
    "-NSAutomaticQuoteSubstitutionEnabled", "NO", "-NSAutomaticDashSubstitutionEnabled",   "NO",
    "-NSAutomaticSpellingCorrectionEnabled", "NO", "-NSAutomaticTextCompletionEnabled",    "NO",
    "-NSAutomaticInlinePredictionEnabled",  "NO"};

DIMELiveTextView* make_window(NSString* title, NSWindow* __strong& window) {
    NSRect frame = NSMakeRect(0, 0, 820, 260);
    window = [[NSWindow alloc] initWithContentRect:frame
                                         styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskMiniaturizable
                                           backing:NSBackingStoreBuffered
                                             defer:NO];
    window.title = title;
    window.releasedWhenClosed = NO;
    NSScrollView* scroll = [[NSScrollView alloc] initWithFrame:frame];
    scroll.hasVerticalScroller = YES;
    DIMELiveTextView* v = [[DIMELiveTextView alloc] initWithFrame:frame];
    v.richText = NO;
    v.font = [NSFont systemFontOfSize:22];
    v.verticallyResizable = YES;
    v.horizontallyResizable = NO;
    v.autoresizingMask = NSViewWidthSizable;
    v.textContainer.widthTracksTextView = YES;
    v.maxSize = NSMakeSize(1e7, 1e7);
    v.allowsUndo = NO;
    v.automaticQuoteSubstitutionEnabled = NO;
    v.automaticDashSubstitutionEnabled = NO;
    v.automaticTextReplacementEnabled = NO;
    v.automaticSpellingCorrectionEnabled = NO;
    v.continuousSpellCheckingEnabled = NO;
    v.grammarCheckingEnabled = NO;
    v.automaticLinkDetectionEnabled = NO;
    v.automaticDataDetectionEnabled = NO;
    v.smartInsertDeleteEnabled = NO;
    v.automaticTextCompletionEnabled = NO;
    if (@available(macOS 14.0, *)) v.inlinePredictionType = NSTextInputTraitTypeNo;
    scroll.documentView = v;
    window.contentView = scroll;
    [window center];
    return v;
}

// the key on a US keyboard (the input method types on the ABC layout: controller.mm us_key, the other way)
unsigned short key_code(char key, bool numpad) {
    static const char keys[] = "abcdefghijklmnopqrstuvwxyz0123456789`-=[]\\;',./ ";
    static const unsigned short codes[] = {
        kVK_ANSI_A, kVK_ANSI_B, kVK_ANSI_C, kVK_ANSI_D, kVK_ANSI_E, kVK_ANSI_F, kVK_ANSI_G, kVK_ANSI_H, kVK_ANSI_I,
        kVK_ANSI_J, kVK_ANSI_K, kVK_ANSI_L, kVK_ANSI_M, kVK_ANSI_N, kVK_ANSI_O, kVK_ANSI_P, kVK_ANSI_Q, kVK_ANSI_R,
        kVK_ANSI_S, kVK_ANSI_T, kVK_ANSI_U, kVK_ANSI_V, kVK_ANSI_W, kVK_ANSI_X, kVK_ANSI_Y, kVK_ANSI_Z,
        kVK_ANSI_0, kVK_ANSI_1, kVK_ANSI_2, kVK_ANSI_3, kVK_ANSI_4, kVK_ANSI_5, kVK_ANSI_6, kVK_ANSI_7, kVK_ANSI_8,
        kVK_ANSI_9, kVK_ANSI_Grave, kVK_ANSI_Minus, kVK_ANSI_Equal, kVK_ANSI_LeftBracket, kVK_ANSI_RightBracket,
        kVK_ANSI_Backslash, kVK_ANSI_Semicolon, kVK_ANSI_Quote, kVK_ANSI_Comma, kVK_ANSI_Period, kVK_ANSI_Slash,
        kVK_Space};
    static const unsigned short pad[] = {kVK_ANSI_Keypad0, kVK_ANSI_Keypad1, kVK_ANSI_Keypad2, kVK_ANSI_Keypad3,
                                         kVK_ANSI_Keypad4, kVK_ANSI_Keypad5, kVK_ANSI_Keypad6, kVK_ANSI_Keypad7,
                                         kVK_ANSI_Keypad8, kVK_ANSI_Keypad9};
    if (numpad) return key >= '0' && key <= '9' ? pad[key - '0'] : 0xFFFF;
    const char* at = key ? std::strchr(keys, key) : nullptr;
    return at ? codes[at - keys] : 0xFFFF;
}

// what Ctrl makes of a character in the event's characters (the input method reads charactersIgnoringModifiers)
unichar with_control(unichar c) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) return c & 0x1f;
    switch (c) {
        case '[': return 0x1b;
        case '\\': return 0x1c;
        case ']': return 0x1d;
        case '^': return 0x1e;
        case '_': return 0x1f;
        default: return c;
    }
}

// a key as macOS's keyboard events have it (false: there is no such key)
bool key_parts(const KeyEvent& k, unsigned short& code, NSString* __strong& chars, NSString* __strong& plain,
               NSEventModifierFlags& flags) {
    flags = (k.shift ? NSEventModifierFlagShift : 0) | (k.control ? NSEventModifierFlagControl : 0) |
            (k.command ? NSEventModifierFlagCommand : 0);
    auto set = [&](unsigned short c, unichar u, NSEventModifierFlags more) {
        code = c;
        chars = plain = [NSString stringWithCharacters:&u length:1];
        flags |= more;
        return true;
    };
    const NSEventModifierFlags fn = NSEventModifierFlagFunction, arrow = fn | NSEventModifierFlagNumericPad;
    static const unsigned short fkeys[12] = {kVK_F1, kVK_F2, kVK_F3, kVK_F4,  kVK_F5,  kVK_F6,
                                             kVK_F7, kVK_F8, kVK_F9, kVK_F10, kVK_F11, kVK_F12};
    switch (k.special) {
        case KeyEvent::Back: return set(kVK_Delete, 0x7f, 0);
        case KeyEvent::Delete: return set(kVK_ForwardDelete, NSDeleteFunctionKey, fn);
        case KeyEvent::Return: return set(kVK_Return, '\r', 0);
        case KeyEvent::Escape: return set(kVK_Escape, 0x1b, 0);
        case KeyEvent::Tab: return set(kVK_Tab, '\t', 0);
        case KeyEvent::Left: return set(kVK_LeftArrow, NSLeftArrowFunctionKey, arrow);
        case KeyEvent::Right: return set(kVK_RightArrow, NSRightArrowFunctionKey, arrow);
        case KeyEvent::Up: return set(kVK_UpArrow, NSUpArrowFunctionKey, arrow);
        case KeyEvent::Down: return set(kVK_DownArrow, NSDownArrowFunctionKey, arrow);
        case KeyEvent::Home: return set(kVK_Home, NSHomeFunctionKey, fn);
        case KeyEvent::End: return set(kVK_End, NSEndFunctionKey, fn);
        case KeyEvent::PageUp: return set(kVK_PageUp, NSPageUpFunctionKey, fn);
        case KeyEvent::PageDown: return set(kVK_PageDown, NSPageDownFunctionKey, fn);
        case KeyEvent::Fn:
            if (k.fn < 1 || k.fn > 12) return false;
            return set(fkeys[k.fn - 1], static_cast<unichar>(NSF1FunctionKey + k.fn - 1), fn);
        case KeyEvent::None:
            break;
    }
    code = key_code(k.key, k.numpad);
    if (code == 0xFFFF || k.ch == 0 || k.ch > 0xFFFF) return false;
    unichar typed = static_cast<unichar>(k.ch), c = k.control ? with_control(typed) : typed;
    plain = [NSString stringWithCharacters:&typed length:1];
    chars = [NSString stringWithCharacters:&c length:1];
    if (k.numpad) flags |= NSEventModifierFlagNumericPad;
    return true;
}

// the keys as the keyboard sends them: into the app's event queue, for the window
struct EventKeys : Keyboard {
    NSWindow* window;
    NSTextView* view;
    NSEventModifierFlags held = 0;
    EventKeys(NSWindow* w, NSTextView* v) : window(w), view(v) {}

    // (built on a CGEvent, as the keyboard's are: InputMethodKit passes over an NSEvent made from parts only)
    // down: the key goes down (a modifier key: is now held)
    void post(NSEventType type, unsigned short code, bool down, NSEventModifierFlags flags) {
        static CGEventSourceRef source = CGEventSourceCreate(kCGEventSourceStatePrivate);
        CGEventRef ce = CGEventCreateKeyboardEvent(source, code, down);
        if (type == NSEventTypeFlagsChanged) CGEventSetType(ce, kCGEventFlagsChanged);
        CGEventFlags f = 0;
        if (flags & NSEventModifierFlagShift) f |= kCGEventFlagMaskShift;
        if (flags & NSEventModifierFlagControl) f |= kCGEventFlagMaskControl;
        if (flags & NSEventModifierFlagCommand) f |= kCGEventFlagMaskCommand;
        if (flags & NSEventModifierFlagFunction) f |= kCGEventFlagMaskSecondaryFn;
        if (flags & NSEventModifierFlagNumericPad) f |= kCGEventFlagMaskNumericPad;
        // (the modifiers exactly these: a modifier key's own event would otherwise keep it held)
        const CGEventFlags mods = kCGEventFlagMaskShift | kCGEventFlagMaskControl | kCGEventFlagMaskAlternate |
                                  kCGEventFlagMaskCommand | kCGEventFlagMaskSecondaryFn | kCGEventFlagMaskNumericPad;
        CGEventSetFlags(ce, (CGEventGetFlags(ce) & ~mods) | f);
        // (no characters set here: macOS works them out from the key and the ABC layout the input method asks for,
        // and InputMethodKit passes over a key event given its characters)
        NSEvent* e = [NSEvent eventWithCGEvent:ce];
        CFRelease(ce);
        [NSApp postEvent:e atStart:NO];
    }
    void modifiers(bool shift, bool control, double) override {
        NSEventModifierFlags want = (shift ? NSEventModifierFlagShift : 0) | (control ? NSEventModifierFlagControl : 0);
        const std::pair<NSEventModifierFlags, unsigned short> keys[] = {{NSEventModifierFlagControl, kVK_Control},
                                                                        {NSEventModifierFlagShift, kVK_Shift}};
        for (auto& [flag, code] : keys)
            if ((want ^ held) & flag) {
                held ^= flag;
                post(NSEventTypeFlagsChanged, code, held & flag, held);
                settle(view);
            }
    }
    void press(const KeyEvent& k, double) override {
        unsigned short code = 0;
        NSString *chars = nil, *plain = nil;
        NSEventModifierFlags flags = 0;
        if (!key_parts(k, code, chars, plain, flags)) {
            std::printf("note: no macOS key for U+%04X\n", static_cast<unsigned>(k.ch));
            return;
        }
        post(NSEventTypeKeyDown, code, true, flags);
        settle(view);
        post(NSEventTypeKeyUp, code, false, flags);
    }
    void wait(double seconds) override { run_for(seconds); }
    // {PASTE:...} (#107): the clipboard's own text, put back when the file is done (restore_clipboard)
    bool clip_saved = false;
    NSString* clip_had = nil;
    bool set_clipboard(const std::string& t) override {
        NSPasteboard* p = NSPasteboard.generalPasteboard;
        if (!clip_saved) {
            clip_saved = true;
            clip_had = [p stringForType:NSPasteboardTypeString];
        }
        [p clearContents];
        return [p setString:[NSString stringWithUTF8String:t.c_str()] forType:NSPasteboardTypeString];
    }
    void restore_clipboard() {
        if (!clip_saved) return;
        clip_saved = false;
        NSPasteboard* p = NSPasteboard.generalPasteboard;
        [p clearContents];
        if (clip_had) [p setString:clip_had forType:NSPasteboardTypeString];
    }
};

// the test window's own keys, with no input method: what make e2e's pretend field makes of them
const Case kPlainCases[] = {
    {"abc{LEFT}{LEFT}X{END}Y{HOME}Z", "ZaXbcY"},
    {"ab{ENTER}cd{UP}X{DOWN}Y", "ab{NL}XcdY"},
    {"abc{BACK}{BACK}d{TAB}e", "ad\te"},
    {"Hello, World!{SPACE}A{SSPACE}B", "Hello, World! A B"},
    {"x{ESC}{ESC}y{PGDN}{PGUP}z", "xyz"},
    {"{#1}{#2}+{^,}{^F1}q", "12+q"},
    {"ab{SBACK}c{SHIFT}d", "acd"},
    {"\"don't\" -- it's...  i think so.  ok", "\"don't\" -- it's...  i think so.  ok"},
    {"ab{ENTER}{ENTER}", "ab"},
};

void empty_field(DIMELiveTextView* view) {
    if (view.hasMarkedText) {
        [view.inputContext discardMarkedText];
        [view unmarkText];
    }
    view.string = @"";
    settle(view);
}

// dime_live --field: one file typed in a window of this process (plain: the window's own check, no input method)
int field(const std::string& path, const std::string& results, NSString* ours, NSString* rest, bool verbose) {
    bool plain = !ours;
    signal(SIGINT, SIG_IGN);
    signal(SIGTERM, SIG_IGN);
    dispatch_source_t stops[2];
    int signals[2] = {SIGINT, SIGTERM};
    for (int i = 0; i < 2; ++i) {
        stops[i] = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, signals[i], 0, dispatch_get_main_queue());
        dispatch_source_set_event_handler(stops[i], ^{ g_stop = 1; });
        dispatch_resume(stops[i]);
    }
    NSApplication* app = NSApplication.sharedApplication;
    app.activationPolicy = NSApplicationActivationPolicyRegular;
    NSString* name = plain ? @"（不經輸入法）" : ns(path.substr(path.rfind('/') + 1));
    NSWindow* window = nil;
    DIMELiveTextView* view = make_window([NSString stringWithFormat:@"兩儀輸入法 實機測試 %@", name], window);
    [app finishLaunching];
    [window makeKeyAndOrderFront:nil];
    [window makeFirstResponder:view];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    [app activateIgnoringOtherApps:YES];
    for (double end = now() + 6; !(app.isActive && window.isKeyWindow) && now() < end;) {
        run_for(0.1);
        if (!app.isActive) [NSRunningApplication.currentApplication activateWithOptions:NSApplicationActivateIgnoringOtherApps];
    }
#pragma clang diagnostic pop
    auto stop = [&](const std::string& why) {
        std::printf("stopped: %s\n", why.c_str());
        std::fflush(stdout);
        if (!plain) select_source(rest);
        return 3;
    };
    if (!plain && !(app.isActive && window.isKeyWindow))
        return stop("the test window did not get the keyboard focus (macOS kept another app in front)");
    if (!plain) {
        std::string why = input_methods_off(true);
        if (!why.empty()) return stop(why);
        OSStatus r = select_source(ours);
        if (r != noErr || !wait_for_source(ours, 3))
            return stop("could not choose 兩儀輸入法 (" + std::to_string(r) + "): is it in the input sources?");
        run_for(0.3);  // (the input method meets the field)
    }
    NSString* had = current_source();  // (plain: typed with the ABC layout, then back)
    if (plain) select_source(ascii_layout());
    Counts n;
    CaseFile script;
    if (plain) script.cases.assign(std::begin(kPlainCases), std::end(kPlainCases));
    else script = read_script(path);
    if (script.imm32) {
        // (an app that does not tell the input method what is before the caret: an NSTextView always does - InputMethodKit
        // takes it from the view itself, past the NSTextInputClient calls - so make e2e's pretend field covers these)
        std::printf("skipped: an app hiding the text before the caret (imm32) cannot be made with a text view here: make e2e covers it\n");
        for (auto& c : script.cases) skipped(n, c, false);
        script.cases.clear();
    }
    EventKeys keys(window, view);
    Typist typist(keys);
    for (auto& c : script.cases) {
        if (g_stop) break;
        empty_field(view);
        if (on_macos(c.keys) && typist.type(c.keys)) {
            settle(view, 0.05);
            check(n, c, shown(str(view.string)), verbose);
        } else {
            skipped(n, c, verbose);
        }
        typist.special(KeyEvent::Escape);
        typist.special(KeyEvent::Escape);
        std::fflush(stdout);
    }
    keys.restore_clipboard();
    empty_field(view);
    if (!plain) {
        select_source(rest);
        wait_for_source(rest, 2);
    }
    if (FILE* f = results.empty() ? nullptr : std::fopen(results.c_str(), "w")) {
        std::fprintf(f, "%d %d %d\n", n.passed, n.failed, n.skipped);
        std::fclose(f);
    }
    if (plain) {
        select_source(had);
        print_counts(n);
        return n.failed ? 1 : 0;
    }
    return g_stop ? 4 : 0;
}

// ---- the run: the input method and a window for each file --------------------------------------------------------

std::vector<std::string> environment() {  // (this one's, without the input method's own settings)
    std::vector<std::string> env;
    for (char** e = environ; *e; ++e)
        if (std::strncmp(*e, "DUALITYIME_", 11) != 0) env.push_back(*e);
    return env;
}

pid_t spawn(const std::vector<std::string>& args, const std::vector<std::string>& env, const std::string& out) {
    std::vector<char*> argv, envp;
    for (auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    for (auto& e : env) envp.push_back(const_cast<char*>(e.c_str()));
    envp.push_back(nullptr);
    posix_spawn_file_actions_t files;
    posix_spawn_file_actions_init(&files);
    if (!out.empty()) {
        posix_spawn_file_actions_addopen(&files, 1, out.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        posix_spawn_file_actions_adddup2(&files, 1, 2);
    }
    pid_t pid = -1;
    if (posix_spawn(&pid, argv[0], &files, nullptr, argv.data(), envp.data()) != 0) pid = -1;
    posix_spawn_file_actions_destroy(&files);
    return pid;
}

// waits for a process we started (false: it took longer than `seconds`, or the run is stopping: then it is ended)
bool wait_child(pid_t pid, double seconds, int& status) {
    for (double end = now() + seconds;;) {
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid || r < 0) return true;
        if (now() > end || g_stop) break;
        usleep(20000);
    }
    kill(pid, SIGTERM);
    for (double end = now() + 3; now() < end; usleep(20000))
        if (waitpid(pid, &status, WNOHANG) == pid) return false;
    kill(pid, SIGKILL);
    waitpid(pid, &status, 0);
    return false;
}

// this user's DualityIME processes
std::vector<pid_t> ime_pids() {
    std::vector<pid_t> pids(8192), out;
    int n = proc_listallpids(pids.data(), static_cast<int>(pids.size() * sizeof(pid_t)));
    for (int i = 0; i < n; ++i) {
        char name[2 * MAXCOMLEN + 1] = {0};
        struct proc_bsdinfo info;
        if (pids[i] > 0 && proc_name(pids[i], name, sizeof name) > 0 && std::strcmp(name, "DualityIME") == 0 &&
            proc_pidinfo(pids[i], PROC_PIDTBSDINFO, 0, &info, sizeof info) == sizeof info && info.pbi_uid == getuid())
            out.push_back(pids[i]);
    }
    return out;
}

// every DualityIME process ended (ours: started by this run, to be waited for)
void stop_imes(pid_t ours) {
    auto reap = [&] {
        if (ours > 0 && waitpid(ours, nullptr, WNOHANG) == ours) ours = 0;
    };
    for (pid_t p : ime_pids()) kill(p, SIGTERM);
    for (double end = now() + 3; now() < end; usleep(20000)) {
        reap();
        if (ime_pids().empty()) break;
    }
    for (pid_t p : ime_pids()) kill(p, SIGKILL);
    if (ours > 0) waitpid(ours, nullptr, 0);
}

std::string tail(const std::string& file) {
    std::string s = read_file(file);
    return s.size() > 2000 ? "..." + s.substr(s.size() - 2000) : s;
}

// the files under `dir`: size and time changed, to see the run left them alone
std::map<std::string, std::pair<long long, long long>> snapshot(const std::string& dir) {
    std::map<std::string, std::pair<long long, long long>> files;
    std::vector<std::string> todo = {dir};
    while (!todo.empty()) {
        std::string d = todo.back();
        todo.pop_back();
        DIR* h = opendir(d.c_str());
        if (!h) continue;
        while (dirent* e = readdir(h)) {
            std::string n = e->d_name, p = d + "/" + n;
            struct stat st;
            if (n == "." || n == ".." || lstat(p.c_str(), &st) != 0) continue;
            if (S_ISDIR(st.st_mode)) todo.push_back(p);
            else files[p] = {st.st_size, st.st_mtimespec.tv_sec * 1000000000LL + st.st_mtimespec.tv_nsec};
        }
        closedir(h);
    }
    return files;
}

struct Run {
    std::string self, app;
    NSString *ours = nil, *rest = nil;  // the input method's source; the one chosen between files
    bool verbose = false;
    bool halted = false;  // a window could not type at all (focus, secure input): the other files would not either
};

Counts run_file(Run& run, const std::string& path) {
    Counts n;
    CaseFile script = read_script(path);
    std::string tmp = temp_dir("dime-live");
    if (tmp.empty()) {
        std::printf("stopped: no temporary folder\n");
        n.failed = 1;
        return n;
    }
    std::string user = tmp + "/user", ready = tmp + "/ready", log = tmp + "/ime.log", results = tmp + "/results";
    mkdir(user.c_str(), 0755);
    auto done = [&](int failed) {
        n.failed += failed;
        remove_tree(tmp);
        return n;
    };
    if (!fill_user_dir(script, path, user)) return done(1);

    // the input method, started afresh with this memory folder; ready when its dictionary is loaded
    stop_imes(0);
    std::vector<std::string> env = environment();
    env.push_back("DUALITYIME_USER_DIR=" + user);
    env.push_back("DUALITYIME_READY_FILE=" + ready);
    // (-SlowStart, #92: the input method at background priority, typed into while it still loads - keyscript.h)
    double slow = slow_start_of(script);
    std::vector<std::string> argv = {run.app + "/Contents/MacOS/DualityIME"};
    if (slow > 0) argv.insert(argv.begin(), {"/usr/sbin/taskpolicy", "-c", "background"});
    pid_t ime = spawn(argv, env, log);
    if (ime < 0) {
        std::printf("stopped: could not start %s\n", run.app.c_str());
        return done(1);
    }
    struct stat st;
    int status = 0;
    if (slow > 0) usleep(100000);
    for (double end = now() + 60; slow <= 0 && stat(ready.c_str(), &st) != 0; usleep(50000)) {
        if (waitpid(ime, &status, WNOHANG) == ime) {
            std::printf("stopped: the input method quit as it started\n%s", tail(log).c_str());
            return done(1);
        }
        if (now() > end || g_stop) {
            std::printf("stopped: %s\n%s", g_stop ? "asked to" : "the input method did not load its dictionary in a minute",
                        tail(log).c_str());
            stop_imes(ime);
            return done(1);
        }
    }
    auto pids = ime_pids();
    if (pids.size() != 1 || pids[0] != ime) {
        std::printf("stopped: another DualityIME is running beside the one started here\n");
        stop_imes(ime);
        return done(1);
    }

    // the window: a process of its own, a new app meeting the input method
    std::vector<std::string> args = {run.self, "--field", path, "--results", results, "--source", str(run.ours),
                                     "--rest", str(run.rest)};
    if (run.verbose) args.push_back("-v");
    for (const char* a : kPlainText) args.push_back(a);
    pid_t window = spawn(args, environment(), "");
    if (window < 0 || !wait_child(window, 60 + 5.0 * script.cases.size(), status))
        std::printf("stopped: %s\n", window < 0 ? "could not open the test window"
                                     : g_stop   ? "asked to"
                                                : "the test window took too long (is the input method stuck?)");
    else if (WIFEXITED(status) && WEXITSTATUS(status) == 3)
        run.halted = true;  // (it said why)
    if (waitpid(ime, &status, WNOHANG) == ime) {
        std::printf("FAIL  the input method quit while typing (crashed? ~/Library/Logs/DiagnosticReports/DualityIME*)\n%s",
                    tail(log).c_str());
        n.failed += 1;
    } else {
        stop_imes(ime);
    }
    Counts got;
    FILE* f = std::fopen(results.c_str(), "r");
    bool read = f && std::fscanf(f, "%d %d %d", &got.passed, &got.failed, &got.skipped) == 3;
    if (f) std::fclose(f);
    n.add(got);
    if (!read || got.passed + got.failed + got.skipped < static_cast<int>(script.cases.size()))
        n.failed += 1;  // (no results, or stopped part way)
    return done(0);
}

int run_all(Run run, std::vector<std::string> files) {
    NSBundle* ime = [NSBundle bundleWithPath:ns(run.app)];
    if (!ime.bundleIdentifier) {
        std::printf("stopped: no input method at %s (make install)\n", run.app.c_str());
        return 2;
    }
    std::string why = input_methods_off(false);
    if (!why.empty()) {
        std::printf("stopped: %s\n", why.c_str());
        return 2;
    }
    bool enabled = false;
    run.ours = source_of(ime.bundleIdentifier, enabled);
    if (!run.ours || !enabled) {
        std::printf("stopped: 兩儀輸入法 is not in your input sources: System Settings > Keyboard > Input Sources > Edit >"
                    " + > Chinese, Traditional (macOS lets only you add it; not listed: log out and in)\n");
        return 2;
    }
    std::string built = "macos/build/DualityIME.app/Contents/MacOS/DualityIME";
    if (access(built.c_str(), R_OK) == 0 && read_file(built) != read_file(run.app + "/Contents/MacOS/DualityIME"))
        std::printf("note: the input method installed is not the one in macos/build (make install to test that)\n");
    NSString* original = current_source();
    run.rest = [original hasPrefix:ime.bundleIdentifier] ? ascii_layout() : original;
    // (not this input method between files: macOS would start one of its own, with your memory, for the app in front)
    if (![original isEqualToString:run.rest]) select_source(run.rest);
    std::string memory = str(NSHomeDirectory()) + "/Library/Application Support/DualityIME";
    auto before = snapshot(memory);
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGHUP, on_signal);
    std::printf("兩儀輸入法 %s (%s) through macOS's text input, into a real text view: don't type meanwhile\n",
                str(ime.infoDictionary[@"CFBundleShortVersionString"]).c_str(), run.app.c_str());
    char cwd[4096];
    std::string here = getcwd(cwd, sizeof cwd) ? cwd : ".";
    Counts all;
    std::vector<std::string> failed;
    size_t ran = 0;
    for (auto& f : files) {
        if (g_stop || run.halted) break;
        std::printf("== %s\n", f.c_str());
        std::fflush(stdout);
        Counts n = run_file(run, f[0] == '/' ? f : here + "/" + f);
        print_counts(n);
        all.add(n);
        ++ran;
        if (n.failed) failed.push_back(f);
    }
    stop_imes(0);  // (macOS starts it again, with your memory, when it is next used)
    select_source(original);
    std::printf("\ninput source: %s again\n", str(current_source()).c_str());
    auto after = snapshot(memory);
    if (before == after) {
        std::printf("your typing memory and settings (%s) were not touched\n", memory.c_str());
    } else {
        std::printf("note: something changed %s meanwhile:\n", memory.c_str());
        for (auto& [file, was] : before)
            if (!after.count(file) || after[file] != was) std::printf("  %s\n", file.c_str());
        for (auto& [file, is] : after)
            if (!before.count(file)) std::printf("  %s (new)\n", file.c_str());
    }
    if (ran < files.size()) std::printf("stopped after %zu of %zu files\n", ran, files.size());
    return print_summary(all, failed, ran);
}

}  // namespace

int main(int argc, char** argv) {
    @autoreleasepool {
        Run run;
        run.app = str(NSHomeDirectory()) + "/Library/Input Methods/DualityIME.app";
        std::string field_path, results;
        NSString *ours = nil, *rest = nil;
        bool as_field = false, plain = false;
        std::vector<std::string> files;
        for (int i = 1; i < argc; ++i) {
            std::string a = argv[i];
            bool more = i + 1 < argc;
            if (a == "-v") run.verbose = true;
            else if (a == "--plain") plain = true;
            else if (a == "--app" && more) run.app = argv[++i];
            else if (a == "--field" && more) as_field = true, field_path = argv[++i];
            else if (a == "--results" && more) results = argv[++i];
            else if (a == "--source" && more) ours = ns(argv[++i]);
            else if (a == "--rest" && more) rest = ns(argv[++i]);
            else if (a.rfind("-NS", 0) == 0 && more) ++i;  // (the window's defaults: NSUserDefaults reads them)
            else files.push_back(a);
        }
        if (as_field) return field(field_path, results, plain ? nil : ours, rest, run.verbose);
        run.self = str(NSBundle.mainBundle.executablePath);
        if (plain) {
            // (in a process of its own, as the files: the window's defaults are its arguments)
            std::vector<std::string> args = {run.self, "--field", "", "--plain", "-v"};
            for (const char* a : kPlainText) args.push_back(a);
            pid_t window = spawn(args, environment(), "");
            int status = 0;
            if (window < 0 || !wait_child(window, 60, status)) return 1;
            return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
        }
        if (files.empty()) files = case_files("cpp/tools");
        if (files.empty()) {
            std::fprintf(stderr, "run from the repository's root, or name the case files\n");
            return 2;
        }
        return run_all(run, files);
    }
}
