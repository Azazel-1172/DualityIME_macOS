// 兩儀輸入法 設定 on macOS: upstream's settings page (settings/ui, brought in by make sync as it is) in a window
// (WKWebView), and what the page asks for - a port of upstream's installer/src/Settings.cs: Backend.Handle's
// operations on the settings, the 個人詞庫, 快速填入, 自訂外觀's photos and the backup. macos/apps/mac.js joins the
// page: it gives it the WebView2 messaging it talks through, and hides or words for macOS what is Windows' only
// (Windows' own input settings, its hotkeys window, games, updates, removing).
//
//   DualityIMESettings [--page general|typing|complete|dict|look|help|faq|about] [--data <folder>] [--dev]
//   DualityIMESettings --op <op> [<args as JSON>]     one request of the page, its reply printed (tests)
//   DualityIMESettings --check [--size 1000x680] [--snapshot <folder>]
//                                  the page loaded, every page of it shown: what each shows printed (its rows, the
//                                  help topics, the questions, any "Windows" left); --snapshot: each page's picture
//                                  too, <page>.png (the window on the screen for a moment) - test_helpers.py
//   --data: another user folder (tests); --dev: the page can be inspected (Safari's developer menu)
#import <Cocoa/Cocoa.h>
#import <ImageIO/ImageIO.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#import <WebKit/WebKit.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

#include "anim_image.h"
#include "userdata.h"

using namespace dime;

namespace {

NSString* const kTitle = @"兩儀輸入法 設定";
NSString* const kAppName = @"兩儀輸入法", *const kOldAppName = @"智慧輸入";
NSString* const kIssues = @"https://github.com/kenny824319/DualityIME/issues/new";

NSError* failure(NSString* message) {
    return [NSError errorWithDomain:@"DualityIME" code:1 userInfo:@{NSLocalizedDescriptionKey : message}];
}

NSString* version() {
    NSBundle* ime = ime_bundle() ? [NSBundle bundleWithPath:ime_bundle()] : NSBundle.mainBundle;
    return ime.infoDictionary[@"CFBundleShortVersionString"] ?: @"";
}

bool system_is_dark() {
    NSAppearanceName n = [NSApp.effectiveAppearance bestMatchFromAppearancesWithNames:@[
        NSAppearanceNameAqua, NSAppearanceNameDarkAqua
    ]];
    return [n isEqualToString:NSAppearanceNameDarkAqua];
}

void open_url(NSString* url) {  // only the project's pages on GitHub, in the browser
    if ([url hasPrefix:@"https://github.com/"]) [NSWorkspace.sharedWorkspace openURL:[NSURL URLWithString:url]];
}

// 簡體輸出's key (#32), 日文's (#36): what is wrong with it, or nil. Ctrl and / or Alt (Shift may join) and one key: A-Z,
// 0-9, F1-F12; or ⌘ (the page calls it Win) with an F key (the input method reads them so: frontend.cpp parse_hotkey)
NSString* hotkey_problem(NSString* text) {
    bool ctrl = false, alt = false, shift = false, win = false;
    NSString* main = nil;
    for (NSString* part in [text ?: @"" componentsSeparatedByString:@"+"]) {
        if ([part isEqualToString:@"Ctrl"]) ctrl = true;
        else if ([part isEqualToString:@"Alt"]) alt = true;
        else if ([part isEqualToString:@"Shift"]) shift = true;
        else if ([part isEqualToString:@"Win"]) win = true;
        else if (!main) main = part;
        else return @"請按下包含 Control 或 Option 的組合鍵";
    }
    bool f_key = main.length >= 2 && main.length <= 3 && [main hasPrefix:@"F"];
    // (⌘ with an F key: ours - frontend.cpp parse_hotkey; ⌘ with a letter or a digit is every program's shortcut)
    if (win && !f_key) return @"⌘ 加字母或數字是各個程式的快速鍵，請換一組（⌘ 可以配 F1～F12）";
    // (macOS's Control+F1 to F8 move the keyboard focus: the system takes them before any input method)
    if (ctrl && !alt && main.length == 2 && [main hasPrefix:@"F"] && [main characterAtIndex:1] >= '1' && [main characterAtIndex:1] <= '8')
        return @"Control＋F1～F8 是 macOS 的鍵盤操作快速鍵，請換一組（例如 ⌘＋F2）";
    if (!main && (ctrl || alt || win)) return @"這組鍵是系統用的，請換一組";
    // (copy, paste, cut, undo, redo, select all, save: every program's, review 2026-11-14)
    if (ctrl && !alt && !shift && main.length == 1 && [@"CVXZYAS" containsString:main])
        return @"這組鍵是複製、貼上這類常用的鍵，請換一組";
    bool key = false;
    if (main.length == 1) {
        unichar c = [main characterAtIndex:0];
        key = (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
    } else if (main.length >= 2 && main.length <= 3 && [main hasPrefix:@"F"]) {
        NSString* n = [main substringFromIndex:1];
        key = all_of(n, [](unichar c) { return c >= '0' && c <= '9'; }) && n.intValue >= 1 && n.intValue <= 12;
    }
    if (!key || !(ctrl || alt || win)) return @"請按下包含 Control、Option 或 ⌘ 的組合鍵";
    return nil;
}

// the hotkey settings: upstream's Control + F1 to F8 (its defaults 簡體輸出 Ctrl+F1, 日文 Ctrl+F2 / F6 / F7 / F8) is ⌘ +
// the same F key on macOS (the input method reads it so: frontend.cpp parse_hotkey) - the page shows it so
NSArray* hotkey_settings() { return @[ @"simplified_key", @"ja_switch_key", @"ja_hira_key", @"ja_kata_key", @"ja_auto_key" ]; }

NSDictionary* as_on_macos(NSDictionary* config) {
    NSMutableDictionary* c = [config mutableCopy];
    NSRegularExpression* re = [NSRegularExpression regularExpressionWithPattern:@"^Ctrl\\+(F[1-8])$" options:0 error:nil];
    for (NSString* k in hotkey_settings())
        if ([c[k] isKindOfClass:NSString.class])
            c[k] = [re stringByReplacingMatchesInString:c[k] options:0 range:NSMakeRange(0, [c[k] length]) withTemplate:@"Win+$1"];
    return c;
}

bool is_one_key(NSString* raw) {  // (engine/lexicon.py is_one_key)
    NSString* r = raw;
    while ([r hasSuffix:@" "]) r = [r substringToIndex:r.length - 1];
    return r.length == 1 && is_alnum([r characterAtIndex:0]);
}

NSUInteger buckets_count(id table) {  // entries of each bucket of {key: {entry: n}}
    NSUInteger n = 0;
    if ([table isKindOfClass:NSDictionary.class])
        for (id bucket in [table allValues])
            if ([bucket isKindOfClass:NSDictionary.class]) n += [bucket count];
    return n;
}

NSDictionary* sub(NSDictionary* d, NSString* key) {
    id v = [d isKindOfClass:NSDictionary.class] ? d[key] : nil;
    return [v isKindOfClass:NSDictionary.class] ? v : nil;
}

// ---- 快速填入 (#21): quick_fill.json {"format": 1, "items": [["內容", "捷徑"]...]} --------------------------------

NSArray* quick_fill_samples() {  // until quick_fill.json is first saved (engine/lexicon.py QUICK_FILL_SAMPLES)
    return @[
        @[ @"sample@example.com", @"email" ], @[ @"王小明", @"name1" ], @[ @"John", @"name2" ], @[ @"Xiaoming Wang", @"name3" ],
        @[ @"0912345678", @"phone" ], @[ @"A123456789", @"id" ], @[ @"西元_年_月_日", @"birth" ],
        @[ @"_市_區_路_巷_號_樓", @"addr" ], @[ @"感謝您的幫忙", @"tks" ], @[ @"(*'∀')~♥", @"em1" ], @[ @"( ˙ 3 ˙ )", @"em2" ],
        @[ @"(\"∀\")", @"em3" ], @[ @"∑( ° Δ °)", @"em4" ]
    ];
}

NSMutableArray* quick_fill_rows(id items) {
    NSMutableArray* rows = [NSMutableArray array];
    if ([items isKindOfClass:NSArray.class])
        for (id r in items)
            if ([r isKindOfClass:NSArray.class] && [r count] == 2 && [r[0] isKindOfClass:NSString.class] &&
                [r[1] isKindOfClass:NSString.class] && [r[0] length])
                [rows addObject:@[ r[0], r[1] ]];
    return rows;
}

NSString* quick_fill_path() { return data_file(@"quick_fill.json"); }

// what the user saved, or nil when never: the backup and restore go by this, never by the samples
NSMutableArray* saved_quick_fill() {
    if (![NSFileManager.defaultManager fileExistsAtPath:quick_fill_path()]) return nil;
    return quick_fill_rows(read_object(quick_fill_path())[@"items"]);
}

NSArray* read_quick_fill() { return saved_quick_fill() ?: quick_fill_samples(); }

// the window's content size it was left at (#90, Settings.cs RememberedSize), else 1160x760; not a sane size: the latter
NSSize remembered_size() {
    NSInteger w = [NSUserDefaults.standardUserDefaults integerForKey:@"SettingsWidth"];
    NSInteger h = [NSUserDefaults.standardUserDefaults integerForKey:@"SettingsHeight"];
    if (w >= 200 && h >= 200 && w <= 10000 && h <= 10000) return NSMakeSize(w, h);
    return NSMakeSize(1160, 760);
}

// ---- 自訂外觀 (#22): the photos, appearance/<slot>.jpg|png next to config.json -------------------------------------

NSArray* image_slots() { return @[ @"all", @"cand", @"tip", @"mode", @"notice", @"fill", @"keyboard", @"bar" ]; }
NSArray* image_exts() { return @[ @".jpg", @".png", @".gif" ]; }  // (.gif: an animated GIF, #56; an APNG is a .png)
NSString* appearance_dir() { return data_file(@"appearance"); }

bool image_name(NSString* name) {  // <slot>.jpg, .png or .gif, no path in it (a backup names them too)
    if (!name.length || [name rangeOfCharacterFromSet:[NSCharacterSet characterSetWithCharactersInString:@"\\/:"]].location != NSNotFound)
        return false;
    NSString* ext = [@"." stringByAppendingString:name.pathExtension.lowercaseString];
    return [image_exts() containsObject:ext] && [image_slots() containsObject:name.stringByDeletingPathExtension];
}

// 動圖 (#56): what an animation may be - its frames, its long side, and its frames composited together (what the input
// method keeps of it: panels.mm MAX_ANIM_BYTES; past that it would show a still). No file size: a GIF or APNG within
// these is copied as it is, whatever its size; one with a longer side, and an animated WebP, is shrunk to the long side
// and written as an APNG (#118, Settings.cs ImportAnimation). macOS's own: an animation whose frames together are past
// MAX_ANIM_BYTES even at that side is made smaller still, not refused (the user 2026-12-04 kept a WebP of 97 frames
// 480 x 480 that way) - down to 160 on its long side
constexpr unsigned long long kMaxAnimBytes = 64ull << 20, kMaxAnimFile = 64ull << 20;  // (the IME: anim_image.mm MAX_FILE)
constexpr size_t kMaxAnimFrames = 300;
constexpr double kMaxAnimSide = 1200, kMinAnimSide = 160;
NSString* const kAnimTooBig = @"動圖太大，請換一張張數較少或畫面較小的";
NSString* const kNotAnImage = @"請選擇 JPG、PNG、GIF 或 WebP 圖片";

// the photo written as <slot><ext>, the slot's files of the other kinds removed
NSString* store_image(NSString* slot, NSString* ext, NSData* bytes) {
    [NSFileManager.defaultManager createDirectoryAtPath:appearance_dir() withIntermediateDirectories:YES attributes:nil error:nil];
    NSString* name = [slot stringByAppendingString:ext];
    [bytes writeToFile:[appearance_dir() stringByAppendingPathComponent:name] atomically:YES];
    for (NSString* e in image_exts())
        if (![e isEqualToString:ext])
            [NSFileManager.defaultManager removeItemAtPath:[appearance_dir() stringByAppendingPathComponent:[slot stringByAppendingString:e]]
                                                     error:nil];
    return name;
}

// ---- 動圖 (#118): WebP, and animations shrunk into an APNG ---------------------------------------------------------

// an animation read frame by frame: each frame the whole picture composited (+1, the caller releases it) with its
// delay in ms; loops: how many times it plays, 0 for ever (an APNG's num_plays)
struct Anim {
    double w = 0, h = 0;
    size_t count = 0;
    int loops = 0;
    std::function<CGImageRef(size_t)> frame;
    std::function<int(size_t)> delay_ms;
};

// a GIF's or APNG's frames by the input method's own reader (anim_image.mm: the frames it shows - ImageIO composites a
// GIF's see-through patch and an APNG's default image otherwise, 2026-12-11); false: no animation it reads
bool read_gif_or_apng(NSString* source, Anim& a, std::shared_ptr<sz::AnimImage>& keep) {
    keep = std::make_shared<sz::AnimImage>();
    // (all its frames at their own size at once: 1 GB at most - more is refused as too big; the path as the engine's
    // files take it, wchar_t UTF-32)
    NSData* path = [source dataUsingEncoding:NSUTF32LittleEndianStringEncoding];
    std::wstring wide(static_cast<const wchar_t*>(path.bytes), path.length / sizeof(wchar_t));
    if (!sz::load_anim(wide, *keep, 1ull << 30)) return false;
    std::shared_ptr<sz::AnimImage> im = keep;
    a.w = im->w;
    a.h = im->h;
    a.count = im->frames.size();
    a.loops = im->loops;
    a.frame = [im](size_t i) -> CGImageRef {
        auto& px = im->frames[i];  // (32-bit premultiplied BGRA)
        CGDataProviderRef data = CGDataProviderCreateWithData(nullptr, px.data(), px.size(), nullptr);
        CGColorSpaceRef rgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        CGImageRef img = CGImageCreate(static_cast<size_t>(im->w), static_cast<size_t>(im->h), 8, 32, static_cast<size_t>(im->w) * 4,
                                       rgb, kCGBitmapByteOrder32Little | kCGImageAlphaPremultipliedFirst, data, nullptr,
                                       false, kCGRenderingIntentDefault);
        CGColorSpaceRelease(rgb);
        CGDataProviderRelease(data);
        return img;
    };
    a.delay_ms = [im](size_t i) { return im->delays_ms[i]; };
    return a.count > 1;
}

// an animated WebP by ImageIO (its frames composited whole, as Pillow has them - 2026-12-04), its delays and plays
void read_webp(CGImageSourceRef src, Anim& a) {
    NSDictionary* first = CFBridgingRelease(CGImageSourceCopyPropertiesAtIndex(src, 0, nullptr));
    NSDictionary* file = CFBridgingRelease(CGImageSourceCopyProperties(src, nullptr));
    a.w = [first[(__bridge NSString*)kCGImagePropertyPixelWidth] doubleValue];
    a.h = [first[(__bridge NSString*)kCGImagePropertyPixelHeight] doubleValue];
    a.count = CGImageSourceGetCount(src);
    a.loops = [file[(__bridge NSString*)kCGImagePropertyWebPDictionary][(__bridge NSString*)kCGImagePropertyWebPLoopCount] intValue];
    CFRetain(src);
    std::shared_ptr<const void> hold(src, [](const void* p) { CFRelease(p); });
    double side = std::max(a.w, a.h);
    a.frame = [src, hold, side](size_t i) {
        NSDictionary* o = @{
            (__bridge NSString*)kCGImageSourceCreateThumbnailFromImageAlways : @YES,
            (__bridge NSString*)kCGImageSourceThumbnailMaxPixelSize : @(side),
        };
        return CGImageSourceCreateThumbnailAtIndex(src, i, (__bridge CFDictionaryRef)o);
    };
    a.delay_ms = [src, hold](size_t i) {
        NSDictionary* props = CFBridgingRelease(CGImageSourceCopyPropertiesAtIndex(src, i, nullptr));
        NSDictionary* webp = props[(__bridge NSString*)kCGImagePropertyWebPDictionary];
        NSNumber* d = webp[(__bridge NSString*)kCGImagePropertyWebPUnclampedDelayTime] ?: webp[(__bridge NSString*)kCGImagePropertyWebPDelayTime];
        return d ? static_cast<int>(std::lround(d.doubleValue * 1000)) : 100;
    };
}

// the frames as an APNG of w x h (each the whole picture: scaled as stills are when smaller), their delays and plays;
// nil: a frame could not be read
NSData* apng_of(const Anim& a, size_t w, size_t h) {
    NSMutableData* bytes = [NSMutableData data];
    CGImageDestinationRef dst = CGImageDestinationCreateWithData((__bridge CFMutableDataRef)bytes,
                                                                (__bridge CFStringRef)UTTypePNG.identifier, a.count, nullptr);
    CGImageDestinationSetProperties(dst, (__bridge CFDictionaryRef) @{
        (__bridge NSString*)kCGImagePropertyPNGDictionary : @{(__bridge NSString*)kCGImagePropertyAPNGLoopCount : @(std::max(0, a.loops))}
    });
    CGColorSpaceRef rgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    bool ok = true;
    for (size_t i = 0; i < a.count && ok; ++i) {
        CGImageRef img = a.frame(i);
        if (!(ok = img != nullptr)) break;
        if (CGImageGetWidth(img) != w || CGImageGetHeight(img) != h) {
            CGContextRef c = CGBitmapContextCreate(nullptr, w, h, 8, 0, rgb, kCGImageAlphaPremultipliedLast);
            CGContextSetInterpolationQuality(c, kCGInterpolationHigh);
            CGContextDrawImage(c, CGRectMake(0, 0, w, h), img);
            CGImageRelease(img);
            img = CGBitmapContextCreateImage(c);
            CGContextRelease(c);
        }
        CGImageDestinationAddImage(dst, img, (__bridge CFDictionaryRef) @{
            (__bridge NSString*)kCGImagePropertyPNGDictionary : @{(__bridge NSString*)kCGImagePropertyAPNGDelayTime : @(a.delay_ms(i) / 1000.0)}
        });
        CGImageRelease(img);
    }
    CGColorSpaceRelease(rgb);
    ok = ok && CGImageDestinationFinalize(dst);
    CFRelease(dst);
    return ok ? bytes : nil;
}

// an animation shrunk to the long side 1200 when longer (and further while its frames together are past what the IME
// keeps, or its file past what it reads), written as an APNG <slot>.png
NSString* store_animation(NSString* slot, const Anim& a, NSError** error) {
    if (a.count > kMaxAnimFrames || a.w < 1 || a.h < 1) {
        *error = failure(kAnimTooBig);
        return nil;
    }
    double long_side = std::max(a.w, a.h);
    double side = std::min({long_side, kMaxAnimSide,
                            std::floor(long_side * 0.99 * std::sqrt(kMaxAnimBytes / (a.w * a.h * 4 * a.count)))});
    for (;; side = std::floor(side * 0.8)) {
        if (side < std::min(kMinAnimSide, long_side)) {
            *error = failure(kAnimTooBig);
            return nil;
        }
        size_t w = static_cast<size_t>(std::max(1.0, std::floor(a.w * side / long_side)));
        size_t h = static_cast<size_t>(std::max(1.0, std::floor(a.h * side / long_side)));
        NSData* bytes = apng_of(a, w, h);
        if (!bytes) {
            *error = failure(kNotAnImage);
            return nil;
        }
        if (bytes.length <= kMaxAnimFile) return store_image(slot, @".png", bytes);
    }
}

// a GIF or APNG copied as it is within the limits (re-encoding would gain nothing), else shrunk into an APNG
NSString* import_animation(NSString* source, NSString* slot, NSString* ext, NSError** error) {
    Anim a;
    std::shared_ptr<sz::AnimImage> keep;
    if (!read_gif_or_apng(source, a, keep)) {
        *error = failure(a.count > kMaxAnimFrames ? kAnimTooBig : kNotAnImage);
        return nil;
    }
    NSData* bytes = [NSData dataWithContentsOfFile:source];
    if (a.count <= kMaxAnimFrames && std::max(a.w, a.h) <= kMaxAnimSide && bytes.length <= kMaxAnimFile &&
        a.w * a.h * 4 * a.count <= kMaxAnimBytes)
        return store_image(slot, ext, bytes);
    return store_animation(slot, a, error);
}

// copies a JPG or PNG in as <slot>.jpg|png (the slot's other files go), turned upright (a phone's EXIF orientation:
// the input method does not read it) and the long side 1200 at most; an animated GIF or APNG as it is (#56:
// <slot>.gif, an APNG <slot>.png) within the limits above, else shrunk into an APNG (#118); a GIF of one frame as a
// PNG; a WebP (#118) a PNG, an animated one an APNG
NSString* import_image(NSString* source, NSString* slot, NSError** error) {
    if (![image_slots() containsObject:slot]) {
        *error = failure([@"unknown slot " stringByAppendingString:slot]);
        return nil;
    }
    CGImageSourceRef src = CGImageSourceCreateWithURL((__bridge CFURLRef)[NSURL fileURLWithPath:source], nullptr);
    NSString* type = src ? (__bridge NSString*)CGImageSourceGetType(src) : nil;
    bool jpeg = [type isEqualToString:UTTypeJPEG.identifier], png = [type isEqualToString:UTTypePNG.identifier];
    bool gif = [type isEqualToString:UTTypeGIF.identifier], webp = [type isEqualToString:UTTypeWebP.identifier];
    if (src && (gif || png || webp) && CGImageSourceGetCount(src) > 1) {  // (an animation: ImageIO counts an APNG's frames too)
        NSString* file = nil;
        if (webp) {
            Anim a;
            read_webp(src, a);
            file = store_animation(slot, a, error);
        } else {
            file = import_animation(source, slot, gif ? @".gif" : @".png", error);
        }
        CFRelease(src);
        return file;
    }
    if (gif || webp) png = true;  // (a GIF of one frame, a WebP: a still, as the others - written as a PNG)
    if (!src || !(jpeg || png)) {
        if (src) CFRelease(src);
        *error = failure(kNotAnImage);
        return nil;
    }
    NSDictionary* props = CFBridgingRelease(CGImageSourceCopyPropertiesAtIndex(src, 0, nullptr));
    double w = [props[(__bridge NSString*)kCGImagePropertyPixelWidth] doubleValue];
    double h = [props[(__bridge NSString*)kCGImagePropertyPixelHeight] doubleValue];
    NSDictionary* options = @{
        (__bridge NSString*)kCGImageSourceCreateThumbnailFromImageAlways : @YES,
        (__bridge NSString*)kCGImageSourceCreateThumbnailWithTransform : @YES,
        (__bridge NSString*)kCGImageSourceThumbnailMaxPixelSize : @(std::min(1200.0, std::max(1.0, std::max(w, h)))),
    };
    CGImageRef img = CGImageSourceCreateThumbnailAtIndex(src, 0, (__bridge CFDictionaryRef)options);
    CFRelease(src);
    if (!img) {
        *error = failure(kNotAnImage);
        return nil;
    }
    NSMutableData* bytes = [NSMutableData data];
    CGImageDestinationRef dst = CGImageDestinationCreateWithData((__bridge CFMutableDataRef)bytes,
                                                                (__bridge CFStringRef)(jpeg ? UTTypeJPEG : UTTypePNG).identifier, 1, nullptr);
    CGImageDestinationAddImage(dst, img, (__bridge CFDictionaryRef) @{(__bridge NSString*)kCGImageDestinationLossyCompressionQuality : @0.9});
    bool ok = CGImageDestinationFinalize(dst);
    CFRelease(dst);
    CGImageRelease(img);
    if (!ok) {
        *error = failure(kNotAnImage);
        return nil;
    }
    return store_image(slot, jpeg ? @".jpg" : @".png", bytes);
}

id image_url(NSString* file) {  // the photo as a data: URL for the page's preview, or null
    if (!image_name(file)) return NSNull.null;
    NSData* d = [NSData dataWithContentsOfFile:[appearance_dir() stringByAppendingPathComponent:file]];
    if (!d) return NSNull.null;
    NSString* e = file.pathExtension.lowercaseString;
    NSString* mime = [e isEqualToString:@"png"] ? @"image/png" : [e isEqualToString:@"gif"] ? @"image/gif" : @"image/jpeg";
    return [NSString stringWithFormat:@"data:%@;base64,%@", mime, [d base64EncodedStringWithOptions:0]];
}

void remove_image(NSString* slot) {
    if (![image_slots() containsObject:slot]) return;
    for (NSString* ext in image_exts())
        [NSFileManager.defaultManager removeItemAtPath:[appearance_dir() stringByAppendingPathComponent:[slot stringByAppendingString:ext]]
                                                 error:nil];
}

NSDictionary* backup_images() {
    NSMutableDictionary* images = [NSMutableDictionary dictionary];
    for (NSString* f in [NSFileManager.defaultManager contentsOfDirectoryAtPath:appearance_dir() error:nil])
        if (image_name(f))
            if (NSData* d = [NSData dataWithContentsOfFile:[appearance_dir() stringByAppendingPathComponent:f]])
                images[f] = [d base64EncodedStringWithOptions:0];
    return images;
}

// ---- 記憶清單 (#65): what the memory holds that affects typing, as the engine reads it -------------------------------
// The same rows as engine/lexicon.py memory_list (tests/data/memory_list/expected.json holds the rule for both: macos/
// tests/test_helpers.py checks this one): counts faded (each FORGET_DAYS days unused halve them; e-mails never fade),
// rounded, at least 1; English words from WORD_MIN_USES uses, a 校正記憶 choice from CORRECTION_MIN_USES and above the
// next, a Mainland word from REPLACE_MIN_USES; with 注音自動校正 off only the codes read as English and the split keys
// act. What the engine is about to remove is left out already: 全部清除 asked and the rows waiting in forget_list.
const int kForgetDays = 20, kWordMinUses = 2, kCorrectionMinUses = 2, kReplaceMinUses = 2;
NSString* const kSplitMark = @"→";
NSString* const kAsEnglish = @"en";

int today() { return static_cast<int>(std::floor(NSDate.date.timeIntervalSince1970 / 86400)); }

bool is_bool(id v) { return [v isKindOfClass:NSNumber.class] && CFGetTypeID((__bridge CFTypeRef)v) == CFBooleanGetTypeID(); }

double num(id v) {  // a JSON number (NaN: none, a bool or a string)
    return [v isKindOfClass:NSNumber.class] && !is_bool(v) ? [v doubleValue] : NAN;
}

NSNumber* day_of(NSDictionary* days, NSString* key) {
    double d = num(days[key]);
    return std::isnan(d) ? nil : @(static_cast<int>(d));
}

double faded(double count, NSNumber* day, int now) {
    return day ? count / std::pow(2, std::floor((now - day.intValue) / static_cast<double>(kForgetDays))) : count;
}

NSDictionary* memory_row(NSString* kind, NSString* key, NSString* value, NSString* shown, NSString* reading,
                         NSNumber* count, NSNumber* day, NSString* note) {
    return @{
        @"kind" : kind, @"key" : key, @"value" : value, @"shown" : shown, @"reading" : reading,
        @"count" : count ? @(std::max(1, static_cast<int>(std::floor(count.doubleValue + 0.5)))) : (id)NSNull.null,
        @"day" : day ?: (id)NSNull.null, @"note" : note
    };
}

// a text's characters (code points, as Python's len counts them: one of Extension B and on is two UTF-16 units)
NSArray<NSString*>* characters(NSString* s) {
    NSMutableArray* out = [NSMutableArray array];
    for (NSUInteger i = 0; i < s.length;) {
        NSUInteger n = CFStringIsSurrogateHighCharacter([s characterAtIndex:i]) && i + 1 < s.length ? 2 : 1;
        [out addObject:[s substringWithRange:NSMakeRange(i, n)]];
        i += n;
    }
    return out;
}

// newest first, the rows of no day last, then by what is shown (as Settings.cs Ordered: stable)
NSArray* ordered(NSArray* rows) {
    return [rows sortedArrayWithOptions:NSSortStable usingComparator:^NSComparisonResult(NSDictionary* a, NSDictionary* b) {
        bool na = a[@"day"] == NSNull.null, nb = b[@"day"] == NSNull.null;
        if (na != nb) return na ? NSOrderedDescending : NSOrderedAscending;
        if (!na && [a[@"day"] intValue] != [b[@"day"] intValue])
            return [a[@"day"] intValue] > [b[@"day"] intValue] ? NSOrderedAscending : NSOrderedDescending;
        return [a[@"shown"] compare:b[@"shown"] options:NSLiteralSearch];
    }];
}

// CorrectionMemory.choice: the best faded count of a bucket, and the next one's
void best_choice(NSDictionary* bucket, NSDictionary* days, int now, NSString** best, double* top, double* second) {
    *best = nil;
    *top = *second = -INFINITY;
    for (NSString* c in bucket) {
        double n = num(bucket[c]);
        double f = std::isnan(n) || n == 0 ? 0 : faded(n, day_of(days, c), now);
        if (f > *top) {
            *second = *top;
            *top = f;
            *best = c;
        } else if (f > *second) {
            *second = f;
        }
    }
}

int applied_forget() { return static_cast<int>(number(read_object(data_file(@"forgot.json")), @"applied")); }

NSArray* forget_items(NSDictionary* config) {
    id list = config[@"forget_list"];
    return [list isKindOfClass:NSArray.class] ? list : @[];
}

NSDictionary* memory_list(int now) {
    NSDictionary* user = read_object(data_file(@"user.json"));
    NSDictionary* keys = sub(read_object(data_file(@"keys.json")), @"standard");
    bool simp_file = [NSFileManager.defaultManager fileExistsAtPath:data_file(@"user_simplified.json")];
    NSDictionary* simp = simp_file ? read_object(data_file(@"user_simplified.json")) : nil;
    NSDictionary* config = read_config();
    bool autocorrect = is_bool(config[@"autocorrect"]) && [config[@"autocorrect"] boolValue];
    bool clear_habits = number(config, @"forget_words") > number(user, @"forgot");
    bool clear_emails = number(config, @"forget_emails") > number(user, @"forgot_emails");
    NSMutableSet* waiting = [NSMutableSet set];  // "kind\0key\0value" of the rows forget_list is about to remove
    int applied = applied_forget();
    for (id o in forget_items(config)) {
        NSDictionary* it = [o isKindOfClass:NSDictionary.class] ? o : nil;
        double id_ = num(it[@"id"]);
        if (std::isnan(id_) || id_ <= applied || ![it[@"kind"] isKindOfClass:NSString.class] ||
            ![it[@"key"] isKindOfClass:NSString.class] || ![it[@"value"] isKindOfClass:NSString.class])
            continue;
        [waiting addObject:[NSString stringWithFormat:@"%@%C%@%C%@", it[@"kind"], (unichar)0, it[@"key"], (unichar)0, it[@"value"]]];
    }
    auto kept = ^NSArray*(NSArray* rows) {
        NSMutableArray* out = [NSMutableArray array];
        for (NSDictionary* r in rows)
            if (![waiting containsObject:[NSString stringWithFormat:@"%@%C%@%C%@", r[@"kind"], (unichar)0, r[@"key"], (unichar)0,
                                                                    r[@"value"]]])
                [out addObject:r];
        return ordered(out);
    };
    NSMutableArray *picks = [NSMutableArray array], *words = [NSMutableArray array], *emails = [NSMutableArray array],
                   *key_rows = [NSMutableArray array];
    NSDictionary* used = sub(user, @"used");
    if (!clear_habits) {
        NSDictionary* phrases = sub(user, @"phrases");
        for (NSString* r in phrases) {
            NSDictionary* bucket = sub(phrases, r);
            NSDictionary* days = sub(sub(used, @"phrases"), r);
            for (NSString* p in bucket) {
                double n = num(bucket[p]);
                if (std::isnan(n) || n <= 0) continue;
                NSNumber* day = day_of(days, p);
                [picks addObject:memory_row(@"pick", r, p, p, [r stringByReplacingOccurrencesOfString:@"-" withString:@" "],
                                            @(faded(n, day, now)), day, @"")];
            }
        }
        NSDictionary* counts = sub(user, @"words");
        for (NSString* w in counts) {
            double n = num(counts[w]);
            NSNumber* day = day_of(sub(used, @"words"), w);
            if (!std::isnan(n) && faded(n, day, now) >= kWordMinUses)
                [words addObject:memory_row(@"word", w, @"", w, @"", @(faded(n, day, now)), day, @"")];
        }
        NSMutableSet* english_done = [NSMutableSet set];
        NSDictionary* key_picks = sub(keys, @"picks");
        for (NSString* k in key_picks) {
            NSDictionary* bucket = sub(key_picks, k);
            if (!bucket) continue;
            NSDictionary* days = sub(sub(keys, @"used"), k);
            NSString* best;
            double top, second;
            best_choice(bucket, days, now, &best, &top, &second);
            if (!best || top < kCorrectionMinUses || top <= second) continue;
            bool split = [k containsString:kSplitMark];
            NSString* shown = [k stringByReplacingOccurrencesOfString:kSplitMark withString:@" "];
            NSNumber* when = day_of(days, best);
            if ([best isEqualToString:kAsEnglish]) {
                [key_rows addObject:memory_row(@"english", k, @"", shown, @"", @(top), when, @"照打成英文")];
                [english_done addObject:k];
                continue;
            }
            if (!autocorrect && !split) continue;
            NSString* note = !best.length ? @"照打，不校正"
                             : split ? [NSString stringWithFormat:@"英文後面的 %@ 讀成這個音",
                                                                  [k substringFromIndex:NSMaxRange([k rangeOfString:kSplitMark])]]
                                     : @"打錯時照這個改（注音自動校正）";
            [key_rows addObject:memory_row(@"correction", k, best, shown, [best stringByReplacingOccurrencesOfString:@"-" withString:@" "],
                                           @(top), when, note)];
        }
        for (id e in [user[@"english"] isKindOfClass:NSArray.class] ? user[@"english"] : @[])
            if ([e isKindOfClass:NSString.class] && !is_one_key(e) && ![english_done containsObject:e])
                [key_rows addObject:memory_row(@"english", e, @"", e, @"", nil, nil, @"照打成英文")];
    }
    if (!clear_emails) {
        NSDictionary* mails = sub(user, @"emails");
        for (NSString* m in mails) {
            double n = num(mails[m]);
            if (!std::isnan(n) && n > 0)
                [emails addObject:memory_row(@"email", m, @"", m, @"", @(n), day_of(sub(used, @"emails"), m), @"")];
        }
    }
    // 標點記憶 (#83): punct.json, {picks, used} at the top; 日文 (#36 plan 7): 常打的詞組 (ja_phrases.json, sent twice and
    // more than another way) and 選字學習 (ja_picks.json, once) in effect
    NSMutableArray *punct_rows = [NSMutableArray array], *ja_rows = [NSMutableArray array];
    if (!clear_habits) {
        NSDictionary* punct = read_object(data_file(@"punct.json"));
        NSDictionary* punct_picks = sub(punct, @"picks");
        for (NSString* k in punct_picks) {
            NSDictionary* bucket = sub(punct_picks, k);
            if (!bucket.count) continue;
            NSDictionary* days = sub(sub(punct, @"used"), k);
            NSString* best;
            double top, second;
            best_choice(bucket, days, now, &best, &top, &second);
            if (!best || top < kCorrectionMinUses || top <= second || [best isEqualToString:k]) continue;
            [punct_rows addObject:memory_row(@"punct", k, best, k, best, @(top), day_of(days, best), @"")];
        }
        for (NSArray* part in @[ @[ @"ja_phrases.json", @"ja_phrase", @(kCorrectionMinUses), @"常打的詞組" ],
                                 @[ @"ja_picks.json", @"ja_pick", @1, @"選字" ] ]) {
            NSDictionary* data = read_object(data_file(part[0]));
            NSDictionary* ja_picks = sub(data, @"picks");
            for (NSString* k in ja_picks) {
                NSDictionary* bucket = sub(ja_picks, k);
                if (!bucket.count) continue;
                NSDictionary* days = sub(sub(data, @"used"), k);
                NSString* best;
                double top, second;
                best_choice(bucket, days, now, &best, &top, &second);
                if (!best || top < [part[2] doubleValue] || top <= second) continue;
                [ja_rows addObject:memory_row(part[1], k, best, best, k, @(top), day_of(days, best), part[3])];
            }
        }
    }
    // #80: the fragments Tab suggests (zh_fragments.json, sent twice and more than another way) - engine/lexicon.py
    // memory_list's "tab"
    NSMutableArray *tab_rows = [NSMutableArray array], *context_rows = [NSMutableArray array];
    if (!clear_habits) {
        NSDictionary* frag = read_object(data_file(@"zh_fragments.json"));
        NSDictionary* frag_picks = sub(frag, @"picks");
        for (NSString* k in frag_picks) {
            NSDictionary* bucket = sub(frag_picks, k);
            if (!bucket.count) continue;
            NSDictionary* days = sub(sub(frag, @"used"), k);
            NSString* best;
            double top, second;
            best_choice(bucket, days, now, &best, &top, &second);
            if (!best || top < kCorrectionMinUses || top <= second) continue;
            [tab_rows addObject:memory_row(@"zh_fragment", k, best, best, [k stringByReplacingOccurrencesOfString:@"-" withString:@" "],
                                           @(top), day_of(days, best), @"")];
        }
        // #98: a spelling learned across words with its neighbours (context.json, key 讀音|左右鄰字 - ^ the start, $ the
        // end - sent twice and more than another way): its readings, and the neighbours with one ＿ a character -
        // engine/lexicon.py memory_list's "context"
        NSDictionary* ctx = read_object(data_file(@"context.json"));
        NSDictionary* ctx_picks = sub(ctx, @"picks");
        for (NSString* k in ctx_picks) {
            NSDictionary* bucket = sub(ctx_picks, k);
            NSRange bar = [k rangeOfString:@"|" options:NSBackwardsSearch];
            // (the two neighbours as characters, not UTF-16 units: one of Extension B and on is two)
            NSArray* sides = bar.location == NSNotFound ? @[] : characters([k substringFromIndex:NSMaxRange(bar)]);
            if (!bucket.count || bar.location == NSNotFound || sides.count != 2) continue;
            NSDictionary* days = sub(sub(ctx, @"used"), k);
            NSString* best;
            double top, second;
            best_choice(bucket, days, now, &best, &top, &second);
            if (!best || top < kCorrectionMinUses || top <= second) continue;
            NSString *left = sides[0], *right = sides[1];
            NSString* blanks = [@"" stringByPaddingToLength:characters(best).count withString:@"＿" startingAtIndex:0];
            NSString* around = [NSString stringWithFormat:@"%@%@%@", [left isEqualToString:@"^"] ? @"開頭" : left, blanks,
                                                          [right isEqualToString:@"$"] ? @"結尾" : right];
            [context_rows addObject:memory_row(@"context", k, best, best,
                                               [[k substringToIndex:bar.location] stringByReplacingOccurrencesOfString:@"-" withString:@" "],
                                               @(top), day_of(days, best), around)];
        }
    }
    id simp_rows = NSNull.null;
    if (simp_file) {
        NSMutableArray* rows = [NSMutableArray array];
        if (!clear_habits && simp) {
            NSDictionary* phrases = sub(simp, @"phrases");
            for (NSString* r in phrases) {
                NSDictionary* bucket = sub(phrases, r);
                for (NSString* p in bucket) {
                    double n = num(bucket[p]);
                    if (std::isnan(n) || n <= 0) continue;
                    NSNumber* day = day_of(sub(sub(sub(simp, @"used"), @"phrases"), r), p);
                    [rows addObject:memory_row(@"simp_pick", r, p, p, [r stringByReplacingOccurrencesOfString:@"-" withString:@" "],
                                               @(faded(n, day, now)), day, @"簡體選字")];
                }
            }
            NSDictionary* terms = sub(simp, @"replacements");
            for (NSString* w in terms) {
                NSDictionary* bucket = sub(terms, w);
                for (NSString* t in bucket) {
                    double n = num(bucket[t]);
                    NSNumber* day = day_of(sub(sub(simp, @"replacements_used"), w), t);
                    if (!std::isnan(n) && faded(n, day, now) >= kReplaceMinUses)
                        [rows addObject:memory_row(@"simp_term", w, t, w, t, @(faded(n, day, now)), day, @"大陸用詞")];
                }
            }
        }
        simp_rows = kept(rows);
    }
    return @{
        @"picks" : kept(picks), @"words" : kept(words), @"emails" : kept(emails), @"keys" : kept(key_rows),
        @"punct" : kept(punct_rows), @"ja" : kept(ja_rows), @"tab" : kept(tab_rows), @"context" : kept(context_rows),
        @"simplified" : simp_rows
    };
}

// 已記憶項目: {N, M, S, J} - the rows of 記憶清單 (#65): N = 選字 + 英文字 + 按鍵 + 標點 (#83) + 補字 (#80) + 前後文 (#98),
// M = Email, S = 簡體模式, -1 without user_simplified.json (#32), J = 日文 (#101: apart, the page shows it while 日文輸入
// is on)
std::vector<long long> remembered_count(NSDictionary* list) {
    auto n = [&](NSString* k) -> long long { return [list[k] isKindOfClass:NSArray.class] ? [list[k] count] : -1; };
    return {n(@"picks") + n(@"words") + n(@"keys") + n(@"punct") + std::max(0LL, n(@"tab")) + std::max(0LL, n(@"context")),
            n(@"emails"), n(@"simplified"), std::max(0LL, n(@"ja"))};
}

// A backup (or the import waiting for the engine) leaves out the rows waiting in forget_list (deleted in 記憶清單, the
// engine not there yet), from where each kind is kept - as engine/lexicon.py forget_items removes them. above: only the
// rows with a higher id
void drop_waiting(NSMutableDictionary* memory, int above = 0) {
    int applied = std::max(applied_forget(), above);
    auto mutable_sub = ^NSMutableDictionary*(NSMutableDictionary* d, NSString* k) {
        id v = [d isKindOfClass:NSDictionary.class] ? d[k] : nil;
        if (![v isKindOfClass:NSDictionary.class]) return (NSMutableDictionary*)nil;
        if (![v isKindOfClass:NSMutableDictionary.class]) d[k] = v = [v mutableCopy];
        return (NSMutableDictionary*)v;
    };
    auto nested = ^(NSMutableDictionary* table, NSString* key, NSString* value) {
        NSMutableDictionary* bucket = mutable_sub(table, key);
        if (!bucket) return;
        [bucket removeObjectForKey:value];
        if (!bucket.count) [table removeObjectForKey:key];
    };
    NSMutableDictionary* used = mutable_sub(memory, @"used");
    NSMutableDictionary* keys = mutable_sub(mutable_sub(memory, @"keys"), @"standard");
    NSMutableDictionary* simp = mutable_sub(memory, @"simplified");
    for (id o in forget_items(read_config())) {
        NSDictionary* it = [o isKindOfClass:NSDictionary.class] ? o : nil;
        double id_ = num(it[@"id"]);
        if (std::isnan(id_) || id_ <= applied) continue;
        NSString *kind = it[@"kind"], *key = it[@"key"], *value = it[@"value"];
        if (![kind isKindOfClass:NSString.class] || ![key isKindOfClass:NSString.class] || ![value isKindOfClass:NSString.class])
            continue;
        if ([kind isEqualToString:@"pick"]) {
            nested(mutable_sub(memory, @"phrases"), key, value);
            nested(mutable_sub(used, @"phrases"), key, value);
        } else if ([kind isEqualToString:@"word"] || [kind isEqualToString:@"email"]) {
            NSString* name = [kind isEqualToString:@"word"] ? @"words" : @"emails";
            [mutable_sub(memory, name) removeObjectForKey:key];
            [mutable_sub(used, name) removeObjectForKey:key];
        } else if ([kind isEqualToString:@"correction"] || [kind isEqualToString:@"english"]) {
            NSString* choice = [kind isEqualToString:@"english"] ? kAsEnglish : value;
            nested(mutable_sub(keys, @"picks"), key, choice);
            nested(mutable_sub(keys, @"used"), key, choice);
            if ([kind isEqualToString:@"english"] && [memory[@"english"] isKindOfClass:NSArray.class])
                memory[@"english"] = [memory[@"english"] filteredArrayUsingPredicate:
                                                             [NSPredicate predicateWithBlock:^BOOL(id e, NSDictionary*) {
                                                                 return ![e isEqual:key];
                                                             }]];
        } else if ([kind isEqualToString:@"simp_pick"]) {
            nested(mutable_sub(simp, @"phrases"), key, value);
            nested(mutable_sub(mutable_sub(simp, @"used"), @"phrases"), key, value);
        } else if ([kind isEqualToString:@"simp_term"]) {
            nested(mutable_sub(simp, @"replacements"), key, value);
            nested(mutable_sub(simp, @"replacements_used"), key, value);
        } else if ([kind isEqualToString:@"punct"] || [kind isEqualToString:@"ja_pick"] || [kind isEqualToString:@"ja_phrase"] ||
                   [kind isEqualToString:@"zh_fragment"] || [kind isEqualToString:@"context"]) {
            // (標點記憶 #83; 日文 #36 plan 7; #80's fragments; #98's spellings with their neighbours: each its own file)
            NSMutableDictionary* part = mutable_sub(memory, [kind isEqualToString:@"punct"]       ? @"punct"
                                                            : [kind isEqualToString:@"ja_pick"]   ? @"ja_picks"
                                                            : [kind isEqualToString:@"ja_phrase"] ? @"ja_phrases"
                                                            : [kind isEqualToString:@"context"]   ? @"context"
                                                                                                  : @"zh_fragments");
            nested(mutable_sub(part, @"picks"), key, value);
            nested(mutable_sub(part, @"used"), key, value);
        }
    }
}

// ---- 符號鍵盤自訂 (#69): symbols.json, written here and read by the engine - the same rules as engine/symbols.py -----
// {"format": 1, "pages": [{"builtin": 0|1|2|null, "name": "...", "hidden": false, "keys": [47 strings]}]} in the order
// shown. A table the engine would refuse is never written: it would show the built-in pages instead.
NSString* symbols_path() { return data_file(@"symbols.json"); }
NSString* const kSymbolKeyNames = @"`1234567890-=qwertyuiop[]\\asdfghjkl;'zxcvbnm,./";  // engine/symbols.py KEYS
// the built-in pages, as engine/symbols.py PAGES (Settings.cs BuiltinPageNames / BuiltinPageKeys)
NSArray* builtin_page_names() { return @[ @"一般", @"數學", @"特殊" ]; }
NSArray* builtin_page_keys() { return @[ @"`1234567890-=《》〈〉“”【】（）〔〕＼※＊○●「」『』：；、！？…‥—｛｝，。／",
                                        @"≦≧＜＞∈∉∃°℃℉±－＝√∞∩∪∂∀∇Δ×÷＋≠≒μαβγδΩ∵∴∑πΦ∫∬∭§ρ∧∨λ′″",
                                        @"〰┌┬┐¿¡☑☒✓✗©®™├┼┤↔↕↖↗↙↘←→↑↓└┴┘♫◉♀♂★■●▲₩¥£€☺☹♥♦♠♣" ]; }

bool symbol_extend(uint32_t cp) {  // never starts a character of its own (engine/symbols.py _EXTEND)
    return (cp >= 0x0300 && cp <= 0x036F) || (cp >= 0x1AB0 && cp <= 0x1AFF) || (cp >= 0x1DC0 && cp <= 0x1DFF) ||
           cp == 0x200D || (cp >= 0x20D0 && cp <= 0x20FF) || (cp >= 0x3099 && cp <= 0x309A) ||
           (cp >= 0xFE00 && cp <= 0xFE0F) || (cp >= 0xFE20 && cp <= 0xFE2F) || (cp >= 0x1F3FB && cp <= 0x1F3FF) ||
           (cp >= 0xE0020 && cp <= 0xE007F);
}

std::vector<std::pair<uint32_t, NSString*>> code_points(NSString* s) {
    std::vector<std::pair<uint32_t, NSString*>> out;
    for (NSUInteger i = 0; i < s.length;) {
        unichar c = [s characterAtIndex:i];
        bool pair = CFStringIsSurrogateHighCharacter(c) && i + 1 < s.length &&
                    CFStringIsSurrogateLowCharacter([s characterAtIndex:i + 1]);
        uint32_t cp = pair ? CFStringGetLongCharacterForSurrogatePair(c, [s characterAtIndex:i + 1]) : c;
        out.emplace_back(cp, [s substringWithRange:NSMakeRange(i, pair ? 2 : 1)]);
        i += pair ? 2 : 1;
    }
    return out;
}

// what a reader sees as one character each (engine/symbols.py _characters)
NSArray<NSString*>* symbol_characters(NSString* s) {
    NSMutableArray<NSString*>* out = [NSMutableArray array];
    bool joined = false, flag = false;
    for (auto& [cp, c] : code_points(s)) {
        if (symbol_extend(cp)) {
            if (!out.count) [out addObject:c];
            else out[out.count - 1] = [out.lastObject stringByAppendingString:c];
            joined = cp == 0x200D;
            continue;
        }
        bool ri = cp >= 0x1F1E6 && cp <= 0x1F1FF;
        if (out.count && (joined || (ri && flag))) {
            out[out.count - 1] = [out.lastObject stringByAppendingString:c];
            flag = false;
        } else {
            [out addObject:c];
            flag = ri;
        }
        joined = false;
    }
    return out;
}

int name_cells(NSString* s) {  // printable ASCII 1 cell, any other character 2 (engine/symbols.py name_cells)
    int n = 0;
    for (NSString* c in symbol_characters(s)) n += c.length == 1 && [c characterAtIndex:0] >= 0x20 && [c characterAtIndex:0] <= 0x7E ? 1 : 2;
    return n;
}

bool blank_name(NSString* s) {  // engine/symbols.py _BLANK
    for (auto& [cp, c] : code_points(s))
        if (!((cp >= 0x09 && cp <= 0x0D) || (cp >= 0x1C && cp <= 0x20) || cp == 0x85 || cp == 0xA0 || cp == 0x1680 ||
              (cp >= 0x2000 && cp <= 0x200A) || cp == 0x2028 || cp == 0x2029 || cp == 0x202F || cp == 0x205F || cp == 0x3000))
            return false;
    return true;
}

bool is_int(id v) {
    return [v isKindOfClass:NSNumber.class] && !is_bool(v) && [v doubleValue] == std::floor([v doubleValue]);
}

// the first thing wrong with a table, in the user's words; nil when the engine will take it
NSString* symbol_problem(id pages) {
    if (![pages isKindOfClass:NSArray.class] || ![pages count]) return @"符號鍵盤至少要有一個類別";
    NSMutableSet* builtins = [NSMutableSet set];
    int shown = 0;
    for (id o in pages) {
        if (![o isKindOfClass:NSDictionary.class]) return @"符號鍵盤的資料格式不對";
        NSDictionary* p = o;
        NSArray* keys = [p[@"keys"] isKindOfClass:NSArray.class] ? p[@"keys"] : nil;
        if (!keys || keys.count != kSymbolKeyNames.length) return @"每個類別要有 47 個鍵";
        id hidden = p[@"hidden"] ?: @NO;
        if (!is_bool(hidden)) return @"符號鍵盤的資料格式不對";
        for (NSUInteger i = 0; i < keys.count; ++i) {
            if (![keys[i] isKindOfClass:NSString.class]) return @"符號鍵盤的資料格式不對";
            if (symbol_characters(keys[i]).count > 1)
                return [NSString stringWithFormat:@"「%@」鍵只能放一個字或一個 emoji（較長的內容請用「快速填入」）",
                                                  [kSymbolKeyNames substringWithRange:NSMakeRange(i, 1)].uppercaseString];
        }
        id b = p[@"builtin"];
        if (!b || b == NSNull.null) {
            NSString* name = [p[@"name"] isKindOfClass:NSString.class] ? p[@"name"] : nil;
            if (!name || blank_name(name)) return @"類別名稱不能空白";
            if (name_cells(name) > 8) return [NSString stringWithFormat:@"類別名稱「%@」太長（最多 4 個中文字或 8 個英文字母）", name];
        } else if (!is_int(b) || [b intValue] < 0 || [b intValue] >= static_cast<int>(builtin_page_names().count) ||
                   [builtins containsObject:b]) {
            return @"符號鍵盤的資料格式不對";
        } else {
            [builtins addObject:b];
        }
        if (![hidden boolValue]) ++shown;
    }
    if (shown == 0) return @"至少要顯示一個類別";
    if (shown > 10) return @"符號鍵盤上最多顯示 10 個類別";
    return nil;
}

NSArray* builtin_symbol_pages() {
    NSMutableArray* pages = [NSMutableArray array];
    for (NSUInteger i = 0; i < builtin_page_names().count; ++i) {
        NSMutableArray* keys = [NSMutableArray array];
        NSString* k = builtin_page_keys()[i];
        for (NSUInteger j = 0; j < k.length; ++j) [keys addObject:[k substringWithRange:NSMakeRange(j, 1)]];
        [pages addObject:@{@"builtin" : @(i), @"name" : builtin_page_names()[i], @"hidden" : @NO, @"keys" : keys}];
    }
    return pages;
}

// the table as the editor needs it: every page, hidden ones too; the built-in three without a file, or with one the
// engine would refuse (it shows the built-in pages then too)
NSDictionary* read_symbols() {
    id pages = read_object(symbols_path())[@"pages"];
    if (symbol_problem(pages)) pages = builtin_symbol_pages();
    return @{@"pages" : pages, @"builtinNames" : builtin_page_names()};
}

// writes symbols.json (a built-in page under its own name, whatever it was sent with), or {"error": ...}
id save_symbols(NSDictionary* a) {
    id pages = [a isKindOfClass:NSDictionary.class] ? a[@"pages"] : nil;
    if (NSString* problem = symbol_problem(pages)) return @{@"error" : problem};
    NSMutableArray* stored = [NSMutableArray array];
    for (NSDictionary* p in pages) {
        id b = p[@"builtin"] ?: NSNull.null;
        [stored addObject:@{
            @"builtin" : b, @"name" : b == NSNull.null ? p[@"name"] : builtin_page_names()[[b intValue]],
            @"hidden" : @([p[@"hidden"] boolValue]), @"keys" : p[@"keys"]
        }];
    }
    [NSFileManager.defaultManager createDirectoryAtPath:data_dir() withIntermediateDirectories:YES attributes:nil error:nil];
    write_json(symbols_path(), @{@"format" : @1, @"pages" : stored});  // (atomically: the engine reads it when it changes)
    return @YES;
}

// ---- 日文自訂詞彙 (#36 plan 7): ja_dictionary.json {"format": 1, "words": [["詞", "讀音"]...]}, a file of its own - the
// engines read it: a reading is hiragana, ー for a long vowel
NSString* ja_dict_path() { return data_file(@"ja_dictionary.json"); }

NSMutableArray* ja_word_rows(id rows) {
    NSMutableArray* out = [NSMutableArray array];
    NSCharacterSet* space = NSCharacterSet.whitespaceAndNewlineCharacterSet;
    if ([rows isKindOfClass:NSArray.class])
        for (id r in rows)
            if ([r isKindOfClass:NSArray.class] && [r count] == 2 && [r[0] isKindOfClass:NSString.class] &&
                [r[1] isKindOfClass:NSString.class])
                [out addObject:@[ [r[0] stringByTrimmingCharactersInSet:space], [r[1] stringByTrimmingCharactersInSet:space] ]];
    return out;
}

NSMutableArray* read_ja_words() { return ja_word_rows(read_object(ja_dict_path())[@"words"]); }

// the problem with a row, or nil: the page checks the same and shows it under the field
NSString* ja_word_problem(NSString* word, NSString* reading) {
    if (!word.length) return @"請輸入詞";
    bool kana = reading.length && all_of(reading, [](unichar c) { return (c >= 0x3041 && c <= 0x3096) || c == 0x30FC; });
    if (!kana) return @"讀音只能用平假名（長音用ー）";
    if (word.length > 30 || reading.length > 30) return @"最多 30 個字";
    return nil;
}

bool write_ja_words(NSArray* rows) {
    [NSFileManager.defaultManager createDirectoryAtPath:data_dir() withIntermediateDirectories:YES attributes:nil error:nil];
    return write_json(ja_dict_path(), @{@"format" : @1, @"words" : rows});
}

id save_ja_words(NSDictionary* a) {
    NSMutableArray* rows = ja_word_rows(a[@"rows"]);
    for (NSArray* r in rows)
        if (NSString* problem = ja_word_problem(r[0], r[1]))
            return @{@"error" : [NSString stringWithFormat:@"%@（%@）：%@", r[0], r[1], problem]};
    write_ja_words(rows);
    return @(rows.count);
}

// ---- the page's requests (Settings.cs Backend) --------------------------------------------------------------------

struct Backend {
    NSMutableDictionary* backup = nil;  // the backup file opened for 匯入, until it is restored

    NSDictionary* state() {
        NSDictionary* dict = read_dictionary();
        NSDictionary* config = read_config();
        auto r = remembered_count(memory_list(today()));
        return @{
            @"config" : as_on_macos(config),
            @"version" : version(),
            @"dataDir" : data_dir(),
            @"remembered" : @(r[0]),
            @"rememberedEmails" : @(r[1]),
            @"rememberedSimplified" : r[2] < 0 ? (id)NSNull.null : @(r[2]),
            @"rememberedJa" : @(r[3]),  // (#101: 日文's rows apart - the page shows them while 日文輸入 is on)
            @"words" : @([dict[@"words"] count]),
            @"shortcuts" : @([dict[@"shortcuts"] count]),
            @"jaWords" : @(read_ja_words().count),  // (日文自訂詞彙, #36 plan 7)
            @"quickFill" : @(read_quick_fill().count),
            @"beta" : @NO,
            @"canUpdate" : @NO,  // (updates: make install - the page leaves out its update rows)
            @"hasPime" : @NO,
            @"dark" : @(system_is_dark()),
        };
    }

    id set_config(NSString* key, id value, NSError** error) {
        if (!config_defaults()[key]) {
            *error = failure([@"unknown setting " stringByAppendingString:key ?: @""]);
            return nil;
        }
        // (簡體輸出's key, as Settings.cs; the Japanese keys too here: macOS takes Control+F1 to F8 itself, and the
        // input method reads them the same way)
        if ([hotkey_settings() containsObject:key]) {
            if (NSString* problem = hotkey_problem([value isKindOfClass:NSString.class] ? value : nil)) {
                *error = failure(problem);
                return nil;
            }
        }
        NSMutableDictionary* c = read_config();
        c[key] = value ?: NSNull.null;
        write_config(c);
        return as_on_macos(c);
    }

    id save_dictionary(NSDictionary* a, NSError** error) {
        NSString* kind = str(a[@"kind"]);
        if (![kind isEqualToString:@"words"] && ![kind isEqualToString:@"shortcuts"]) {
            *error = failure(@"kind");
            return nil;
        }
        NSMutableDictionary* d = read_dictionary();
        NSMutableArray* rows = pairs(@{@"rows" : a[@"rows"] ?: @[]}, @"rows");
        d[kind] = rows;
        write_dictionary(d[@"words"], d[@"shortcuts"]);
        return @(rows.count);
    }

    id save_quick_fill(NSDictionary* a, NSError** error) {
        // the page checked the rows; checked again here (a bad one, or the same 捷徑 twice: nothing written)
        NSMutableArray* rows = [NSMutableArray array];
        NSMutableSet* seen = [NSMutableSet set];
        for (id r in [a[@"rows"] isKindOfClass:NSArray.class] ? a[@"rows"] : @[]) {
            if (![r isKindOfClass:NSArray.class] || [r count] != 2) continue;
            NSString *text = str(r[0]), *shortcut = str(r[1]);
            if (NSString* problem = quick_fill_problem(text, shortcut)) {
                *error = failure(problem);
                return nil;
            }
            if ([seen containsObject:shortcut.lowercaseString]) {
                *error = failure([NSString stringWithFormat:@"捷徑「%@」重複了", shortcut]);
                return nil;
            }
            [seen addObject:shortcut.lowercaseString];
            [rows addObject:@[ text, shortcut ]];
        }
        write_json(quick_fill_path(), @{@"format" : @1, @"items" : rows}, true);
        return @(rows.count);
    }

    // ---- 匯出與匯入: one file with the learned picks (user.json), 個人詞庫 and the settings ----
    // {"app": "兩儀輸入法", "format": 1, "created": "...", "memory": {...}, "dictionary": {...}, "config": {...}}
    NSArray* counters() { return @[ @"forget_words", @"forget_emails", @"forget_list", @"import_memory" ]; }  // (this computer's own)

    // 記憶清單's 刪除: each row [kind, key, value] appended to config.json's forget_list with the next id; the items the
    // engine applied already (forgot.json) dropped, so the list stays short. Returns how many were added.
    int forget_memory(NSDictionary* a) {
        NSMutableDictionary* c = read_config();
        int applied = applied_forget();
        NSMutableArray* list = [NSMutableArray array];
        int next = applied;
        for (id o in forget_items(c)) {
            NSDictionary* it = [o isKindOfClass:NSDictionary.class] ? o : nil;
            double id_ = num(it[@"id"]);
            if (std::isnan(id_) || id_ <= applied) continue;  // (applied, or nothing the engine would read)
            [list addObject:it];
            next = std::max(next, static_cast<int>(id_));
        }
        int added = 0, before = next;
        for (id row in [a[@"items"] isKindOfClass:NSArray.class] ? a[@"items"] : @[]) {
            if (![row isKindOfClass:NSArray.class] || [row count] != 3 || ![row[0] isKindOfClass:NSString.class] ||
                ![row[1] isKindOfClass:NSString.class] || ![row[2] isKindOfClass:NSString.class])
                continue;
            [list addObject:@{@"id" : @(++next), @"kind" : row[0], @"key" : row[1], @"value" : row[2]}];
            ++added;
        }
        c[@"forget_list"] = list;
        write_config(c);
        // a backup restored and not merged yet (import-memory.json waits for the input method): it applies forget_list
        // first and merges the import after, so a row deleted now would come back from it - it goes from there too, the
        // rows of this call only (Settings.cs, findings #116 #119)
        NSString* import_path = data_file(@"import-memory.json");
        if (NSMutableDictionary* waiting = read_object(import_path)) {
            drop_waiting(waiting, before);
            write_json(import_path, waiting);
        }
        return added;
    }

    bool write_backup(NSString* path) {
        NSMutableDictionary* config = read_config();
        [config removeObjectsForKeys:counters()];
        NSMutableDictionary* memory = read_object(data_file(@"user.json"));
        [memory removeObjectForKey:@"forgot"];
        // 校正記憶 and 代碼記憶 (keys.json), 自訂詞彙 taken with Tab (custom_picks.json), 簡體輸出's own memory
        // (user_simplified.json, #32): files of their own, with the memory
        // (and 標點記憶 punct.json #83, 日文's phrases ja_phrases.json and 選字學習 ja_picks.json #36, #80's fragments
        // zh_fragments.json, #98's spellings with their neighbours context.json)
        for (NSArray* f in @[ @[ @"keys.json", @"keys" ], @[ @"custom_picks.json", @"custom_picks" ], @[ @"punct.json", @"punct" ],
                              @[ @"ja_phrases.json", @"ja_phrases" ], @[ @"ja_picks.json", @"ja_picks" ],
                              @[ @"zh_fragments.json", @"zh_fragments" ], @[ @"context.json", @"context" ],
                              @[ @"user_simplified.json", @"simplified" ] ]) {
            NSDictionary* part = read_object(data_file(f[0]));
            if (!part) continue;
            if (!memory) memory = [NSMutableDictionary dictionary];
            memory[f[1]] = part;
        }
        if (memory) drop_waiting(memory);  // 記憶清單 (#65): rows deleted, the input method not there yet
        // 個人詞庫: dictionary.json's words and shortcuts, and the 日文自訂詞彙 (ja_dictionary.json) as "ja_words" - an older
        // version restoring the backup reads words and shortcuts only (#36 plan 7)
        NSMutableDictionary* dictionary = read_dictionary();
        NSArray* ja_words = read_ja_words();
        if (ja_words.count) dictionary[@"ja_words"] = ja_words;
        NSDateFormatter* when = [NSDateFormatter new];
        when.dateFormat = @"yyyy-MM-dd HH:mm";
        NSMutableDictionary* data = [@{
            @"app" : kAppName, @"format" : @1, @"created" : [when stringFromDate:NSDate.date],
            @"memory" : memory ?: @{}, @"dictionary" : dictionary, @"config" : config,
            @"appearance_images" : backup_images()
        } mutableCopy];
        // 快速填入 only once saved: the samples shown before are not the user's (#33)
        if (NSArray* saved = saved_quick_fill()) data[@"quick_fill"] = saved;
        // 符號鍵盤自訂 (#69), restored with its own checkbox; the built-in pages are carried too, as {"builtin": true}:
        // restored, they replace a table of the other computer's own (findings #124)
        data[@"symbols"] = read_object(symbols_path()) ?: @{@"format" : @1, @"builtin" : @YES};
        return write_json(path, data);
    }

    // what the backup holds, for the 匯入 window; {"error": ...} if it is not one
    NSDictionary* read_backup(NSString* path) {
        backup = nil;
        NSMutableDictionary* data = read_object(path);
        NSString* app = data ? str(data[@"app"]) : nil;
        if ([app isEqualToString:kOldAppName])  // (2.x's backups are converted by the Windows version only)
            return @{@"error" : @"這是舊版（智慧輸入）的備份，請先在 Windows 用兩儀輸入法 3.x 匯出一次再匯入"};
        if (![app isEqualToString:kAppName]) return @{@"error" : @"這不是兩儀輸入法匯出的檔案"};
        NSString* format = str(data[@"format"]);
        if (!format.length || !all_of(format, [](unichar c) { return c >= '0' && c <= '9'; }) || format.intValue > 1)
            return @{@"error" : @"這個檔案來自較新版本的兩儀輸入法，請先更新"};
        backup = data;
        NSDictionary* memory = sub(data, @"memory");
        NSUInteger learned = buckets_count(memory[@"phrases"]) + sub(memory, @"words").count + sub(memory, @"emails").count +
                             sub(sub(sub(memory, @"keys"), @"standard"), @"picks").count;
        NSDictionary* dict = backup_dictionary();
        NSDictionary* their_config = sub(data, @"config");
        NSUInteger photos = 0;
        for (NSString* name in sub(data, @"appearance_images"))
            if (image_name(name)) ++photos;
        return @{
            @"created" : str(data[@"created"]), @"memory" : @(learned), @"words" : @([dict[@"words"] count]),
            @"shortcuts" : @([dict[@"shortcuts"] count]),
            @"jaWords" : @(backup_ja_words().count),  // (日文自訂詞彙: with the 自訂詞彙 checkbox, #36 plan 7)
            @"quickFill" : @(backup_quick_fill().count),
            // 自訂外觀 (with its photos) and 符號鍵盤 have checkboxes of their own (#77): offered when the file has them
            @"appearance" : @(their_config[@"appearance"] != nil), @"photos" : @(photos),
            @"symbols" : @([data[@"symbols"] isKindOfClass:NSDictionary.class]), @"config" : @(their_config != nil)
        };
    }

    NSArray* backup_quick_fill() { return quick_fill_rows(backup[@"quick_fill"]); }

    // the 日文自訂詞彙 of the backup opened, the rows the engine would take (#36 plan 7)
    NSArray* backup_ja_words() {
        NSMutableArray* rows = ja_word_rows(sub(backup, @"dictionary")[@"ja_words"]);
        [rows filterUsingPredicate:[NSPredicate predicateWithBlock:^BOOL(NSArray* r, NSDictionary*) {
                  return ja_word_problem(r[0], r[1]) == nil;
              }]];
        return rows;
    }

    NSDictionary* backup_dictionary() {
        NSDictionary* j = sub(backup, @"dictionary");
        NSMutableDictionary* d = [NSMutableDictionary dictionary];
        for (NSString* kind in @[ @"words", @"shortcuts" ]) {
            NSMutableArray* rows = pairs(j, kind);
            [rows filterUsingPredicate:[NSPredicate predicateWithBlock:^BOOL(NSArray* r, NSDictionary*) { return [r[0] length] > 0; }]];
            d[kind] = rows;
        }
        return d;
    }

    // merged into what is here: nothing here is removed, and a row already here is kept as it is. 設定, 自訂外觀 (its
    // photos with it) and 符號鍵盤 are each replaced only when checked (#77: the look and the keyboard apart from 設定)
    id restore_backup(NSDictionary* a, NSError** error) {
        if (!backup) {
            *error = failure(@"no backup opened");
            return nil;
        }
        bool memory = flag(a, @"memory"), words = flag(a, @"words"), shortcuts = flag(a, @"shortcuts"),
             config = flag(a, @"config"), quick_fill = flag(a, @"quickFill"), appearance = flag(a, @"appearance"),
             symbols = flag(a, @"symbols");
        NSMutableDictionary* c = read_config();
        NSDictionary* theirs = sub(backup, @"config");
        if (config && theirs) {
            // a backup of before #23 has no candidate layout: its cand_per_row is the layout then, the keys 1-9
            if (!theirs[@"cand_layout"])
                for (NSString* k in @[ @"cand_layout", @"cand_keys", @"cand_columns" ]) c[k] = config_defaults()[k];
            for (NSString* k in theirs)
                if (config_defaults()[k] && ![counters() containsObject:k] && ![k isEqualToString:@"appearance"]) c[k] = theirs[k];
        }
        if (appearance && theirs[@"appearance"]) {
            c[@"appearance"] = theirs[@"appearance"];
            // its photos (a backup of before #22 has none: those here stay)
            if (NSDictionary* images = sub(backup, @"appearance_images"))
                for (NSString* name in images) {
                    if (!image_name(name) || ![images[name] isKindOfClass:NSString.class]) continue;
                    NSData* bytes = [[NSData alloc] initWithBase64EncodedString:images[name] options:0];
                    if (!bytes) continue;
                    [NSFileManager.defaultManager createDirectoryAtPath:appearance_dir() withIntermediateDirectories:YES attributes:nil error:nil];
                    [bytes writeToFile:[appearance_dir() stringByAppendingPathComponent:name] atomically:YES];
                }
        }
        // 符號鍵盤自訂 (#69), the whole table, when 符號鍵盤 is checked (#77); a backup without it (older) leaves this one.
        // The built-in pages, or a table the engine would refuse, replace this one's own (findings #124)
        if (NSDictionary* their_symbols = symbols ? sub(backup, @"symbols") : nil) {
            if (!symbol_problem(their_symbols[@"pages"])) save_symbols(@{@"pages" : their_symbols[@"pages"]});
            else [NSFileManager.defaultManager removeItemAtPath:symbols_path() error:nil];
        }
        NSUInteger added_words = 0, added_shortcuts = 0, added_fill = 0;
        if (words || shortcuts) {
            NSMutableDictionary* d = read_dictionary();
            NSDictionary* their = backup_dictionary();
            NSMutableArray *mine = d[@"words"], *maps = d[@"shortcuts"];
            if (words)
                for (NSArray* r in their[@"words"]) {
                    bool here = false;
                    for (NSArray* m in mine) here = here || [m[0] caseInsensitiveCompare:r[0]] == NSOrderedSame;
                    if (!here) {
                        [mine addObject:r];
                        ++added_words;
                    }
                }
            if (shortcuts)
                for (NSArray* r in their[@"shortcuts"]) {
                    bool here = false;
                    for (NSArray* m in maps)
                        here = here || [m[0] caseInsensitiveCompare:r[0]] == NSOrderedSame || [m[1] isEqualToString:r[1]];
                    if (!here) {
                        [maps addObject:r];
                        ++added_shortcuts;
                    }
                }
            write_dictionary(mine, maps);
        }
        if (words) {  // 日文自訂詞彙 (#36 plan 7): merged as 自訂詞彙 - one reading may hold several words: the same word and
            // reading once
            NSMutableArray* mine = read_ja_words();
            NSUInteger before = mine.count;
            for (NSArray* r in backup_ja_words())
                if (![mine containsObject:r]) [mine addObject:r];
            if (mine.count > before) {
                added_words += mine.count - before;
                write_ja_words(mine);
            }
        }
        if (quick_fill) {  // 快速填入: a 捷徑 already here is kept as it is
            NSMutableArray* saved = saved_quick_fill();
            NSMutableArray* mine = saved ?: [NSMutableArray array];
            for (NSArray* r in backup_quick_fill()) {
                if (quick_fill_problem(r[0], r[1])) continue;
                bool here = false;
                for (NSArray* m in mine) here = here || [m[1] caseInsensitiveCompare:r[1]] == NSOrderedSame;
                if (here) continue;
                [mine addObject:@[ r[0], r[1] ]];
                ++added_fill;
            }
            if (saved || added_fill) write_json(quick_fill_path(), @{@"format" : @1, @"items" : mine}, true);
        }
        NSDictionary* their_memory = sub(backup, @"memory");
        if (memory && their_memory) {
            // only the input method writes user.json: it merges this file on its next key (import_memory bumped)
            write_json(data_file(@"import-memory.json"), their_memory);
            c[@"import_memory"] = @(number(c, @"import_memory") + 1);
        }
        write_config(c);
        backup = nil;
        return @{@"words" : @(added_words), @"shortcuts" : @(added_shortcuts), @"quickFill" : @(added_fill)};
    }

    // one request; nil and error, or the reply (the ones asking the user through a panel: see SettingsWindow)
    id handle(NSString* op, NSDictionary* a, NSError** error) {
        if ([op isEqualToString:@"state"]) return state();
        if ([op isEqualToString:@"setConfig"]) return set_config(str(a[@"key"]), a[@"value"], error);
        if ([op isEqualToString:@"forgetWords"]) {
            // 全部清除: the engine clears the typing memory (forget_words), the e-mails too when ticked
            NSMutableDictionary* c = read_config();
            for (NSString* k in flag(a, @"emails") ? @[ @"forget_words", @"forget_emails" ] : @[ @"forget_words" ])
                c[k] = @(number(c, k) + 1);
            write_config(c);
            return @0;
        }
        // Windows' own input settings (默認輸入法, 香港的語言): none of the kind here - mac.js leaves those rows out
        if ([op isEqualToString:@"system"] || [op isEqualToString:@"setSystem"]) return @{@"ok" : @NO};
        if ([op isEqualToString:@"openDataFolder"]) {
            [NSFileManager.defaultManager createDirectoryAtPath:data_dir() withIntermediateDirectories:YES attributes:nil error:nil];
            [NSWorkspace.sharedWorkspace openURL:[NSURL fileURLWithPath:data_dir()]];
            return @YES;
        }
        if ([op isEqualToString:@"resetKeyboard"]) {
            [NSFileManager.defaultManager removeItemAtPath:data_file(@"keyboard.json") error:nil];
            return @YES;
        }
        if ([op isEqualToString:@"memory"])  // 記憶清單 (#65) ("today": a day of its own, for tests)
            return memory_list(a[@"today"] ? [a[@"today"] intValue] : today());
        if ([op isEqualToString:@"forgetMemory"]) return @(forget_memory(a));
        if ([op isEqualToString:@"symbols"]) return read_symbols();  // 符號鍵盤自訂 (#69)
        if ([op isEqualToString:@"saveSymbols"]) return save_symbols(a);
        if ([op isEqualToString:@"resetSymbols"]) {
            [NSFileManager.defaultManager removeItemAtPath:symbols_path() error:nil];
            return @YES;
        }
        if ([op isEqualToString:@"jaWords"]) return read_ja_words();  // 日文自訂詞彙 (#36 plan 7)
        if ([op isEqualToString:@"saveJaWords"]) return save_ja_words(a);
        if ([op isEqualToString:@"dictionary"]) return read_dictionary();
        if ([op isEqualToString:@"saveDictionary"]) return save_dictionary(a, error);
        if ([op isEqualToString:@"quickFill"]) return read_quick_fill();
        if ([op isEqualToString:@"saveQuickFill"]) return save_quick_fill(a, error);
        if ([op isEqualToString:@"readings"]) {
            NSMutableArray* out = [NSMutableArray array];
            for (id w in [a[@"words"] isKindOfClass:NSArray.class] ? a[@"words"] : @[]) [out addObject:word_reading(str(w))];
            return out;
        }
        if ([op isEqualToString:@"imageUrl"]) return image_url(str(a[@"file"]));
        if ([op isEqualToString:@"removeImage"]) {
            remove_image(str(a[@"slot"]));
            return @YES;
        }
        // (the ones the window asks a panel for, given the file: for tests - the page never sends a path)
        if ([op isEqualToString:@"exportBackup"] && a[@"path"]) return @(write_backup(str(a[@"path"])));
        if ([op isEqualToString:@"openBackup"] && a[@"path"]) return read_backup(str(a[@"path"]));
        if ([op isEqualToString:@"restoreBackup"] && a[@"path"] && read_backup(str(a[@"path"]))[@"error"]) {
            *error = failure(@"not a backup");
            return nil;
        }
        if ([op isEqualToString:@"pickImage"] && a[@"path"]) {
            NSString* file = import_image(str(a[@"path"]), str(a[@"slot"]), error);
            return file ? @{@"file" : file, @"url" : image_url(file), @"name" : str(a[@"path"]).lastPathComponent} : nil;
        }
        if ([op isEqualToString:@"restoreBackup"]) return restore_backup(a, error);
        if ([op isEqualToString:@"setBeta"]) return @YES;
        if ([op isEqualToString:@"checkUpdate"] || [op isEqualToString:@"runUpdate"])  // (updates: make install)
            return @{@"code" : @0, @"version" : version(), @"stable" : version(), @"beta" : @""};
        if ([op isEqualToString:@"report"]) {
            NSString* body = [NSString stringWithFormat:@"版本：%@\n錯誤代碼：%@\nmacOS：%@\n\n（請描述發生了什麼事）", version(),
                                                        str(a[@"code"]), NSProcessInfo.processInfo.operatingSystemVersionString];
            NSString* title = [@"更新失敗 " stringByAppendingString:str(a[@"code"])];
            NSCharacterSet* ok = NSCharacterSet.URLQueryAllowedCharacterSet;
            open_url([NSString stringWithFormat:@"%@?title=%@&body=%@", kIssues,
                                                [title stringByAddingPercentEncodingWithAllowedCharacters:ok],
                                                [body stringByAddingPercentEncodingWithAllowedCharacters:ok]]);
            return @YES;
        }
        if ([op isEqualToString:@"openUrl"]) {
            open_url(str(a[@"url"]));
            return @YES;
        }
        if ([op isEqualToString:@"hotkeys"]) return @{@"language" : @"", @"layout" : @""};
        if ([op isEqualToString:@"openHotkeys"]) {
            // macOS's own keys for switching input sources (Control+Space): System Settings > Keyboard
            [NSWorkspace.sharedWorkspace openURL:[NSURL URLWithString:@"x-apple.systempreferences:com.apple.Keyboard-Settings.extension"]];
            return @YES;
        }
        if ([op isEqualToString:@"uninstall"]) return @NO;  // (make uninstall; mac.js leaves the row out)
        *error = failure([@"unknown op " stringByAppendingString:op ?: @""]);
        return nil;
    }
};

// what a JSON reply carries (a nil result: null)
NSString* reply_json(id idValue, id result, NSError* error) {
    NSDictionary* reply = @{
        @"id" : idValue ?: NSNull.null, @"ok" : @(error == nil), @"result" : result ?: NSNull.null,
        @"error" : error ? error.localizedDescription : NSNull.null
    };
    NSData* d = json_data(reply);
    return d ? [[NSString alloc] initWithData:d encoding:NSUTF8StringEncoding] : @"{}";
}

}  // namespace

// ---- the window ---------------------------------------------------------------------------------------------------

// the page's files, at dime://settings/... (upstream's virtual host, settings.dualityime): its own origin, so the
// page's Content-Security-Policy ('self') holds
@interface DIMEPageFiles : NSObject <WKURLSchemeHandler>
@property(strong) NSString* root;
@end

@implementation DIMEPageFiles
- (void)webView:(WKWebView*)webView startURLSchemeTask:(id<WKURLSchemeTask>)task {
    NSURL* url = task.request.URL;
    NSString* rel = url.path.length > 1 ? url.path : @"/index.html";
    NSString* file = [self.root stringByAppendingPathComponent:rel].stringByStandardizingPath;
    NSData* data = [file hasPrefix:[self.root stringByAppendingString:@"/"]] ? [NSData dataWithContentsOfFile:file] : nil;
    if (!data) {
        [task didFailWithError:[NSError errorWithDomain:NSURLErrorDomain code:NSURLErrorFileDoesNotExist userInfo:nil]];
        return;
    }
    NSDictionary* types = @{@"html" : @"text/html; charset=utf-8", @"js" : @"text/javascript; charset=utf-8",
                            @"css" : @"text/css; charset=utf-8", @"svg" : @"image/svg+xml", @"png" : @"image/png",
                            @"json" : @"application/json"};
    NSString* type = types[file.pathExtension.lowercaseString] ?: @"application/octet-stream";
    NSHTTPURLResponse* r = [[NSHTTPURLResponse alloc] initWithURL:url statusCode:200 HTTPVersion:@"HTTP/1.1"
                                                     headerFields:@{@"Content-Type" : type, @"Content-Length" : @(data.length).stringValue}];
    [task didReceiveResponse:r];
    [task didReceiveData:data];
    [task didFinish];
}
- (void)webView:(WKWebView*)webView stopURLSchemeTask:(id<WKURLSchemeTask>)task {
}
@end

@interface DIMESettings : NSObject <NSApplicationDelegate, NSWindowDelegate, WKScriptMessageHandler, WKNavigationDelegate, WKUIDelegate>
@property(strong) NSWindow* window;
@property(strong) WKWebView* web;
@property(strong) DIMEPageFiles* files;
@property(strong) NSString* page;
@property BOOL dev;
@property BOOL check;  // --check: out of sight, what the pages show printed, then quit
@property(strong) NSString* snapshots;  // --snapshot <folder>
@property NSSize size;                  // --size WxH (the window's content)
@end

@implementation DIMESettings {
    Backend _backend;
}

- (NSMenu*)mainMenu {
    NSMenu* bar = [[NSMenu alloc] init];
    auto add = [&](NSString* title, NSArray<NSArray*>* items) {
        NSMenuItem* top = [[NSMenuItem alloc] initWithTitle:title action:nil keyEquivalent:@""];
        NSMenu* m = [[NSMenu alloc] initWithTitle:title];
        for (NSArray* i in items) {
            if (!i.count) {
                [m addItem:NSMenuItem.separatorItem];
                continue;
            }
            NSMenuItem* item = [m addItemWithTitle:i[0] action:NSSelectorFromString(i[1]) keyEquivalent:i[2]];
            if (i.count > 3) item.keyEquivalentModifierMask = [i[3] unsignedIntegerValue];
        }
        top.submenu = m;
        [bar addItem:top];
        return m;
    };
    add(@"兩儀輸入法 設定", @[
        @[ @"隱藏兩儀輸入法 設定", @"hide:", @"h" ], @[], @[ @"結束兩儀輸入法 設定", @"terminate:", @"q" ]
    ]);
    add(@"編輯", @[
        @[ @"還原", @"undo:", @"z" ], @[ @"重做", @"redo:", @"Z" ], @[],
        @[ @"剪下", @"cut:", @"x" ], @[ @"拷貝", @"copy:", @"c" ], @[ @"貼上", @"paste:", @"v" ], @[ @"全選", @"selectAll:", @"a" ]
    ]);
    NSMenu* window = add(@"視窗", @[ @[ @"關閉視窗", @"performClose:", @"w" ], @[ @"縮到最小", @"performMiniaturize:", @"m" ] ]);
    NSApp.windowsMenu = window;
    return bar;
}

- (void)applicationDidFinishLaunching:(NSNotification*)n {
    NSApp.mainMenu = [self mainMenu];
    NSString* res = NSBundle.mainBundle.resourcePath;
    self.files = [[DIMEPageFiles alloc] init];
    self.files.root = [res stringByAppendingPathComponent:@"ui"];

    WKWebViewConfiguration* config = [[WKWebViewConfiguration alloc] init];
    [config setURLSchemeHandler:self.files forURLScheme:@"dime"];
    // mac.js before the page's own scripts: the WebView2 messaging bridge.js looks for, then the page's touches
    NSString* mac = [NSString stringWithContentsOfFile:[res stringByAppendingPathComponent:@"mac.js"] encoding:NSUTF8StringEncoding error:nil];
    [config.userContentController addUserScript:[[WKUserScript alloc] initWithSource:mac ?: @""
                                                                        injectionTime:WKUserScriptInjectionTimeAtDocumentStart
                                                                     forMainFrameOnly:YES]];
    [config.userContentController addScriptMessageHandler:self name:@"dime"];
    if (self.snapshots)  // (a window macOS does not show - the screen locked - gets no animation frames: timers then)
        [config.userContentController addUserScript:[[WKUserScript alloc]
                                                        initWithSource:@"window.requestAnimationFrame = (f) => setTimeout(() => f(performance.now()), 16);"
                                                         injectionTime:WKUserScriptInjectionTimeAtDocumentStart
                                                      forMainFrameOnly:YES]];

    // (#90, Settings.cs: 1160x760 - every page's grey line on one line - or the size the window was left at, never past
    // the screen's working area; --size, the tests: that size, nothing kept)
    NSSize want = self.size.width ? self.size : (self.check || self.snapshots ? NSMakeSize(1000, 680) : remembered_size());
    NSRect work = NSScreen.mainScreen.visibleFrame;
    if (!self.size.width && work.size.width > 0) {
        want.width = std::max(760.0, std::min(want.width, work.size.width));
        want.height = std::max(520.0, std::min(want.height, work.size.height - 28));  // (28: the title bar)
    }
    NSRect frame = NSMakeRect(0, 0, want.width, want.height);
    self.window = [[NSWindow alloc] initWithContentRect:frame
                                              styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                                        NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
                                                backing:NSBackingStoreBuffered
                                                  defer:NO];
    self.window.title = kTitle;
    self.window.contentMinSize = NSMakeSize(760, 520);
    self.window.releasedWhenClosed = NO;
    self.window.delegate = self;
    self.web = [[WKWebView alloc] initWithFrame:frame configuration:config];
    self.web.navigationDelegate = self;
    self.web.UIDelegate = self;
    if (@available(macOS 13.3, *)) self.web.inspectable = self.dev;
    [self.web setValue:@NO forKey:@"drawsBackground"];  // (the window's own color until the page is drawn)
    self.window.backgroundColor = system_is_dark() ? [NSColor colorWithWhite:32 / 255.0 alpha:1] : [NSColor colorWithWhite:243 / 255.0 alpha:1];
    self.window.contentView = self.web;
    [self.window center];
    NSString* url = @"dime://settings/index.html";
    if (self.page.length) url = [url stringByAppendingFormat:@"#%@", [self.page stringByAddingPercentEncodingWithAllowedCharacters:NSCharacterSet.URLFragmentAllowedCharacterSet]];
    [self.web loadRequest:[NSURLRequest requestWithURL:[NSURL URLWithString:url]]];
    if (self.snapshots) [self.window orderFront:nil];  // (drawn only when on the screen)
    if (self.check) return [self checkWhenLoaded:0];
    [self.window makeKeyAndOrderFront:nil];
    if (@available(macOS 14.0, *)) [NSApp activate];
    else [NSApp activateIgnoringOtherApps:YES];
}

// --check: once the page has its state (S), each page shown in turn (mac.js tidies it a moment later)
- (void)checkWhenLoaded:(int)tries {
    [self.web evaluateJavaScript:@"typeof S !== 'undefined' && S ? 1 : 0" completionHandler:^(id ready, NSError*) {
        if (![ready isEqual:@1]) {
            if (tries > 100) {
                std::printf("{\"error\": \"the page did not load its state\"}\n");
                return [NSApp terminate:nil];
            }
            return (void)dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 100 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
                [self checkWhenLoaded:tries + 1];
            });
        }
        NSString* body = @"const tick = () => new Promise((r) => setTimeout(r, 50));\n"
                          "const out = {};\n"
                          "const windows = () => (document.body.innerText.match(/[^\\n]*(Windows|工作列)[^\\n]*/g) || []);\n"
                          "for (const [name] of PAGES) {\n"
                          "  show(name); await tick();\n"
                          "  const main = document.getElementById('main');\n"
                          "  const page = main.querySelector('.page').getBoundingClientRect(), room = main.getBoundingClientRect();\n"
                          "  out[name] = {rows: [...main.querySelectorAll('.row-title')].map((e) => e.textContent.trim()), windows: windows(),\n"
                          "    page: [page.left - room.left, room.right - page.right, page.width]};\n"
                          "  if (name === 'help') { main.querySelector('[data-tab=topics]').click(); await tick();\n"
                          "    out.topics = [...main.querySelectorAll('.topic-title')].map((e) => e.textContent.trim());\n"
                          "    out.help_windows = windows(); }\n"
                          "  if (name === 'faq') out.questions = [...main.querySelectorAll('details.faq > summary')].map((e) => e.textContent.trim());\n"
                          "}\n"
                          "return JSON.stringify(out);";
        [self.web callAsyncJavaScript:body arguments:@{} inFrame:nil inContentWorld:WKContentWorld.pageWorld
                    completionHandler:^(id result, NSError* error) {
                        std::printf("%s\n", error ? [NSString stringWithFormat:@"{\"error\": \"%@\"}", error.localizedDescription].UTF8String
                                                    : str(result).UTF8String);
                        if (!self.snapshots || error) return [NSApp terminate:nil];
                        // (no fade-ins: a window macOS does not show - the screen locked - holds them at their start)
                        NSString* still = @"const s = document.createElement('style'); s.textContent = '*, *::before, *::after "
                                           "{ animation: none !important; transition: none !important; }'; document.head.appendChild(s);";
                        [self.web evaluateJavaScript:still completionHandler:^(id, NSError*) {
                            [self snapshot:@[ @"general", @"typing", @"complete", @"dict", @"look", @"help", @"faq", @"about" ] at:0];
                        }];
                    }];
    }];
}

// --snapshot: each page shown, then drawn into <folder>/<page>.png (after its fade-in)
- (void)snapshot:(NSArray<NSString*>*)pages at:(NSUInteger)i {
    if (i == pages.count) return [NSApp terminate:nil];
    [self.web evaluateJavaScript:[NSString stringWithFormat:@"show('%@')", pages[i]] completionHandler:^(id, NSError*) {
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 500 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
            [self.web takeSnapshotWithConfiguration:nil completionHandler:^(NSImage* image, NSError*) {
                NSBitmapImageRep* rep = image ? [NSBitmapImageRep imageRepWithData:image.TIFFRepresentation] : nil;
                NSString* file = [self.snapshots stringByAppendingPathComponent:[pages[i] stringByAppendingString:@".png"]];
                [[rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:file atomically:YES];
                [self snapshot:pages at:i + 1];
            }];
        });
    }];
}

// kept when closed in its normal state (full screen or minimized: the size it had before is kept) - not by the tests
- (void)rememberSize {
    if (self.size.width || self.check || self.snapshots || !self.window) return;
    NSWindowStyleMask m = self.window.styleMask;
    if ((m & NSWindowStyleMaskFullScreen) || self.window.miniaturized) return;
    NSSize s = [self.window contentRectForFrameRect:self.window.frame].size;
    [NSUserDefaults.standardUserDefaults setInteger:std::lround(s.width) forKey:@"SettingsWidth"];
    [NSUserDefaults.standardUserDefaults setInteger:std::lround(s.height) forKey:@"SettingsHeight"];
}

- (void)windowWillClose:(NSNotification*)n {
    [self rememberSize];
}

- (void)applicationWillTerminate:(NSNotification*)n {
    [self rememberSize];
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication*)app {
    return YES;
}

// only the page; GitHub links open in the browser, anything else is refused
- (void)webView:(WKWebView*)webView decidePolicyForNavigationAction:(WKNavigationAction*)action
    decisionHandler:(void (^)(WKNavigationActionPolicy))decision {
    NSURL* url = action.request.URL;
    if ([url.scheme isEqualToString:@"dime"] || [url.absoluteString isEqualToString:@"about:blank"]) {
        decision(WKNavigationActionPolicyAllow);
        return;
    }
    open_url(url.absoluteString);
    decision(WKNavigationActionPolicyCancel);
}

- (WKWebView*)webView:(WKWebView*)webView createWebViewWithConfiguration:(WKWebViewConfiguration*)c
    forNavigationAction:(WKNavigationAction*)action windowFeatures:(WKWindowFeatures*)features {
    open_url(action.request.URL.absoluteString);
    return nil;
}

- (void)reply:(id)idValue result:(id)result error:(NSError*)error {
    NSString* js = [NSString stringWithFormat:@"window.__dimeReply(%@)", reply_json(idValue, result, error)];
    [self.web evaluateJavaScript:js completionHandler:nil];
}

// {"id": 1, "op": "setConfig", "args": {...}} from the page (mac.js sends it as JSON text)
- (void)userContentController:(WKUserContentController*)ucc didReceiveScriptMessage:(WKScriptMessage*)message {
    if (![message.body isKindOfClass:NSString.class]) return;
    NSDictionary* msg = [NSJSONSerialization JSONObjectWithData:[message.body dataUsingEncoding:NSUTF8StringEncoding]
                                                        options:NSJSONReadingMutableContainers error:nil];
    if (![msg isKindOfClass:NSDictionary.class] || !msg[@"id"] || !msg[@"op"]) return;
    id idValue = msg[@"id"];
    NSString* op = str(msg[@"op"]);
    NSDictionary* args = [msg[@"args"] isKindOfClass:NSDictionary.class] ? msg[@"args"] : @{};
    // the ones that ask the user first: a panel on the window, answered when it is closed
    if ([op isEqualToString:@"exportBackup"]) {
        NSSavePanel* p = [NSSavePanel savePanel];
        NSDateFormatter* day = [NSDateFormatter new];
        day.dateFormat = @"yyyyMMdd";
        p.nameFieldStringValue = [NSString stringWithFormat:@"兩儀輸入法資料-%@.json", [day stringFromDate:NSDate.date]];
        p.allowedContentTypes = @[ UTTypeJSON ];
        [p beginSheetModalForWindow:self.window completionHandler:^(NSModalResponse r) {
            [self reply:idValue result:@(r == NSModalResponseOK && self->_backend.write_backup(p.URL.path)) error:nil];
        }];
        return;
    }
    if ([op isEqualToString:@"openBackup"] || [op isEqualToString:@"pickImage"]) {
        bool image = [op isEqualToString:@"pickImage"];
        NSOpenPanel* p = [NSOpenPanel openPanel];
        p.allowedContentTypes = image ? @[ UTTypeJPEG, UTTypePNG, UTTypeGIF, UTTypeWebP ] : @[ UTTypeJSON ];
        [p beginSheetModalForWindow:self.window completionHandler:^(NSModalResponse r) {
            if (r != NSModalResponseOK) return [self reply:idValue result:NSNull.null error:nil];
            NSString* path = p.URL.path;
            if (!image) return [self reply:idValue result:self->_backend.read_backup(path) error:nil];
            // (away from the window: an animated WebP made an APNG takes seconds)
            NSString* slot = str(args[@"slot"]);
            dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
                NSError* error = nil;
                NSString* file = import_image(path, slot, &error);
                // (name: the user's file as it was named, shown on the page)
                NSDictionary* result = file ? @{@"file" : file, @"url" : image_url(file), @"name" : path.lastPathComponent} : nil;
                dispatch_async(dispatch_get_main_queue(), ^{
                    [self reply:idValue result:result error:error];
                });
            });
        }];
        return;
    }
    NSError* error = nil;
    id result = _backend.handle(op, args, &error);
    [self reply:idValue result:result error:error];
}

@end

int main(int argc, const char* argv[]) {
    @autoreleasepool {
        NSArray<NSString*>* args = NSProcessInfo.processInfo.arguments;
        NSUInteger at = [args indexOfObject:@"--op"];
        if (at != NSNotFound && at + 1 < args.count) {
            // one request, as the page would make it (no window: the panels' ones are not here)
            NSDictionary* a = @{};
            if (at + 2 < args.count && ![args[at + 2] hasPrefix:@"--"]) {
                id j = [NSJSONSerialization JSONObjectWithData:[args[at + 2] dataUsingEncoding:NSUTF8StringEncoding]
                                                       options:NSJSONReadingMutableContainers error:nil];
                if ([j isKindOfClass:NSDictionary.class]) a = j;
            }
            [NSApplication sharedApplication];  // (dark mode is asked of it)
            Backend backend;
            NSError* error = nil;
            id result = backend.handle(args[at + 1], a, &error);
            std::printf("%s\n", reply_json(@0, result, error).UTF8String);
            return error ? 1 : 0;
        }
        NSApplication* app = NSApplication.sharedApplication;
        app.activationPolicy = NSApplicationActivationPolicyRegular;
        DIMESettings* settings = [[DIMESettings alloc] init];
        NSUInteger page = [args indexOfObject:@"--page"];
        settings.page = page != NSNotFound && page + 1 < args.count ? args[page + 1] : @"";
        settings.dev = [args containsObject:@"--dev"];
        settings.check = [args containsObject:@"--check"];
        NSUInteger shots = [args indexOfObject:@"--snapshot"];
        if (shots != NSNotFound && shots + 1 < args.count) {
            settings.snapshots = args[shots + 1];
            [NSFileManager.defaultManager createDirectoryAtPath:settings.snapshots withIntermediateDirectories:YES attributes:nil error:nil];
        }
        NSUInteger size = [args indexOfObject:@"--size"];
        if (size != NSNotFound && size + 1 < args.count) {
            NSArray* wh = [args[size + 1] componentsSeparatedByString:@"x"];
            if (wh.count == 2) settings.size = NSMakeSize([wh[0] doubleValue], [wh[1] doubleValue]);
        }
        if (settings.check) app.activationPolicy = NSApplicationActivationPolicyProhibited;
        app.delegate = settings;
        [app run];
        (void)argc;
        (void)argv;
    }
    return 0;
}
