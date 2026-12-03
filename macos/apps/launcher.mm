// 「兩儀輸入法 設定」in 應用程式 (make install puts it there): the Windows version's Start menu shortcut 兩儀輸入法設定,
// so the settings window is found like any app - Launchpad, Spotlight, the Finder - not only through the input menu.
// It opens the settings window of the installed input method (Contents/SharedSupport: that one stays there, where it
// finds the dictionary and models - userdata.h ime_bundle) and quits. No Dock icon of its own (LSUIElement).
#import <Cocoa/Cocoa.h>

static NSString* const kSettings = @"Contents/SharedSupport/DualityIMESettings.app";

// the installed input method: where make install puts it (~/Library/Input Methods), else the folder for everyone
static NSURL* settings_app() {
    for (NSString* dir in @[[NSHomeDirectory() stringByAppendingPathComponent:@"Library/Input Methods"],
                            @"/Library/Input Methods"]) {
        NSString* p = [[dir stringByAppendingPathComponent:@"DualityIME.app"] stringByAppendingPathComponent:kSettings];
        if ([NSFileManager.defaultManager fileExistsAtPath:p]) return [NSURL fileURLWithPath:p];
    }
    return nil;
}

static void fail(NSString* message, NSString* detail) {
    [NSApp activateIgnoringOtherApps:YES];
    NSAlert* alert = [NSAlert new];
    alert.alertStyle = NSAlertStyleWarning;
    alert.messageText = message;
    alert.informativeText = detail;
    [alert runModal];
}

int main(int argc, const char* argv[]) {
    @autoreleasepool {
        [NSApplication sharedApplication];
        NSURL* url = settings_app();
        if (!url) {
            fail(@"找不到兩儀輸入法", @"「~/Library/Input Methods」裡沒有兩儀輸入法，請重新安裝。");
            return 1;
        }
        // (as the input menu's 設定 opens it: the one already open comes to the front)
        NSWorkspaceOpenConfiguration* c = [NSWorkspaceOpenConfiguration configuration];
        c.activates = YES;
        [NSWorkspace.sharedWorkspace openApplicationAtURL:url configuration:c completionHandler:^(NSRunningApplication*, NSError* e) {
            dispatch_async(dispatch_get_main_queue(), ^{
                if (e) fail(@"打不開兩儀輸入法的設定", e.localizedDescription);
                exit(e ? 1 : 0);
            });
        }];
        [NSApp run];  // (until the settings window is open)
    }
    return 0;
}
