// 兩儀輸入法 for macOS: the input method's process (an InputMethodKit server, in ~/Library/Input Methods).
//
//   DualityIME                 serve the text fields (started by macOS when the input method is used)
//   DualityIME --register      make macOS know it and put it in the input sources (make install runs it)
//   DualityIME --unregister    take it out of the input sources (make uninstall runs it)
#import <Carbon/Carbon.h>
#import <Cocoa/Cocoa.h>
#import <InputMethodKit/InputMethodKit.h>

#include <cstdio>
#include <cstring>

#include "app.h"

static int register_source(bool on) {
    NSString* bundle = NSBundle.mainBundle.bundleIdentifier;
    if (on) {
        OSStatus status = TISRegisterInputSource((__bridge CFURLRef)NSBundle.mainBundle.bundleURL);
        if (status != noErr) {
            std::fprintf(stderr, "could not register %s (%d)\n", NSBundle.mainBundle.bundlePath.UTF8String,
                         static_cast<int>(status));
            return 1;
        }
    }
    NSDictionary* query = @{(__bridge NSString*)kTISPropertyBundleID : bundle};
    CFArrayRef sources = TISCreateInputSourceList((__bridge CFDictionaryRef)query, true);
    int changed = 0;
    for (CFIndex i = 0; sources && i < CFArrayGetCount(sources); ++i) {
        auto src = (TISInputSourceRef)CFArrayGetValueAtIndex(sources, i);
        // (the input method itself and its mode: the mode is what shows in the input sources)
        if (on) changed += TISEnableInputSource(src) == noErr;
        else changed += TISDisableInputSource(src) == noErr;
    }
    if (sources) CFRelease(sources);
    if (!on) {
        std::printf("%s: removed (%d input sources)\n", bundle.UTF8String, changed);
        return 0;
    }
    // in the input sources only if the input method itself is now enabled (its mode says enabled by default, whatever):
    // macOS 12 and later let only the user add a third-party input method, and TISEnableInputSource quietly does nothing
    bool enabled = false;
    sources = TISCreateInputSourceList((__bridge CFDictionaryRef)query, true);
    for (CFIndex i = 0; sources && i < CFArrayGetCount(sources); ++i) {
        auto src = (TISInputSourceRef)CFArrayGetValueAtIndex(sources, i);
        auto type = (__bridge NSString*)TISGetInputSourceProperty(src, kTISPropertyInputSourceType);
        if ([type isEqualToString:(__bridge NSString*)kTISTypeKeyboardInputMethodModeEnabled] ||
            [type isEqualToString:(__bridge NSString*)kTISTypeKeyboardInputMethodWithoutModes])
            enabled = CFBooleanGetValue((CFBooleanRef)TISGetInputSourceProperty(src, kTISPropertyInputSourceIsEnabled));
    }
    if (sources) CFRelease(sources);
    if (enabled)
        std::printf("%s: registered, in the input sources\n", bundle.UTF8String);
    else
        std::printf("%s: registered. Add it yourself (macOS lets only you): System Settings > Keyboard > Input Sources >"
                    " Edit > + > Chinese, Traditional > 兩儀輸入法 (not listed: log out and in, then add it)\n",
                    bundle.UTF8String);
    return 0;
}

int main(int argc, const char* argv[]) {
    @autoreleasepool {
        if (argc > 1 && std::strcmp(argv[1], "--register") == 0) return register_source(true);
        if (argc > 1 && std::strcmp(argv[1], "--unregister") == 0) return register_source(false);
        NSApplication* application = [NSApplication sharedApplication];
        NSString* name = NSBundle.mainBundle.infoDictionary[@"InputMethodConnectionName"];
        IMKServer* server = [[IMKServer alloc] initWithName:name bundleIdentifier:NSBundle.mainBundle.bundleIdentifier];
        if (!server) {
            NSLog(@"DualityIME: could not start the input method server %@", name);
            return 1;
        }
        sz::mac::start_engine();
        [application run];
    }
    return 0;
}
