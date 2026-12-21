// See panels.h. Each window below follows its class in upstream's cpp/tip/ui.cpp: the constants, the layout
// and the place next to the text are its own; the drawing is AppKit's.
#import "panels.h"

#import <Cocoa/Cocoa.h>
#include <sys/stat.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <map>

#include "anim_image.h"
#include "json.h"
#include "photo_frame.h"
#include "symbols.h"
#include "util.h"

namespace sz::mac {
namespace {

// ---- screen coordinates: y downwards from the top of the main screen, as upstream's sums are written -----------

double screen_top() {
    NSScreen* main = NSScreen.screens.firstObject;  // (the one with the menu bar: its frame starts at 0, 0)
    return main ? NSMaxY(main.frame) : 0;
}

Box flip(NSRect r) {
    double top = screen_top();
    return Box{NSMinX(r), top - NSMaxY(r), NSMaxX(r), top - NSMinY(r)};
}

NSRect unflip(double x, double y, double w, double h) { return NSMakeRect(x, screen_top() - y - h, w, h); }

// the usable part of the screen the rectangle is on (the menu bar and the Dock left out)
Box work_area(const Box& near) {
    NSPoint p = NSMakePoint(near.left, screen_top() - near.bottom);
    for (NSScreen* s in NSScreen.screens)
        if (NSPointInRect(p, s.frame)) return flip(s.visibleFrame);
    NSScreen* s = NSScreen.mainScreen ?: NSScreen.screens.firstObject;
    return s ? flip(s.visibleFrame) : Box{0, 0, 1440, 900};
}

// ---- colors (ui.cpp Theme, appearance.cpp 自訂外觀) -------------------------------------------------------------

struct RGB {
    double r = 0, g = 0, b = 0;  // 0-255
};

NSColor* color(RGB c) { return [NSColor colorWithSRGBRed:c.r / 255 green:c.g / 255 blue:c.b / 255 alpha:1]; }

double luminance(RGB c) {
    auto lin = [](double v) {
        double x = v / 255.0;
        return x <= 0.03928 ? x / 12.92 : std::pow((x + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * lin(c.r) + 0.7152 * lin(c.g) + 0.0722 * lin(c.b);
}

RGB mix(RGB a, RGB b, double t) {  // t of b
    auto ch = [&](double x, double y) { return std::round(x + (y - x) * t); };
    return RGB{ch(a.r, b.r), ch(a.g, b.g), ch(a.b, b.b)};
}

RGB shade(RGB c, double t) { return mix(c, luminance(c) > 0.5 ? RGB{0, 0, 0} : RGB{255, 255, 255}, t); }

struct Theme {
    RGB bg, key, key_border, dim, text, label, accent, accent_text, border, hint, hint_border, hint_text, key_face;
};

const Theme kDark = {{12, 12, 12},    {30, 30, 30},    {58, 58, 58},    {17, 17, 17},    {240, 240, 240},
                     {130, 130, 130}, {0, 103, 192},   {255, 255, 255}, {70, 70, 70},    {64, 64, 64},
                     {64, 64, 64},    {245, 245, 245}, {30, 30, 30}};
const Theme kLight = {{243, 243, 243}, {255, 255, 255}, {210, 210, 210}, {232, 232, 232}, {26, 26, 26},
                      {125, 125, 125}, {0, 103, 192},   {255, 255, 255}, {190, 190, 190}, {255, 255, 255},
                      {200, 200, 200}, {30, 30, 30},    {255, 255, 255}};

Theme derive_theme(RGB bg, RGB text, RGB select) {
    Theme t{};
    t.bg = bg;
    t.key = bg;  // (the background of the candidate list, 快速填入 and the bar)
    t.key_face = shade(bg, 0.06);
    t.key_border = shade(bg, 0.12);
    t.dim = shade(bg, 0.04);
    t.text = text;
    t.label = mix(text, bg, 0.45);
    t.accent = select;
    t.accent_text = luminance(select) > 0.55 ? RGB{0, 0, 0} : RGB{255, 255, 255};
    t.border = mix(text, bg, 0.75);
    t.hint = bg;
    t.hint_border = t.border;
    t.hint_text = text;
    return t;
}

bool parse_color(const Json* v, RGB& out) {
    if (!v || !v->is_string()) return false;
    const std::string& s = v->as_string();
    if (s.size() != 7 || s[0] != '#') return false;
    unsigned value = 0;
    for (size_t i = 1; i < 7; ++i) {
        char c = s[i];
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return false;
        value = value * 16 + static_cast<unsigned>(d);
    }
    out = RGB{static_cast<double>((value >> 16) & 0xff), static_cast<double>((value >> 8) & 0xff),
              static_cast<double>(value & 0xff)};
    return true;
}

// a window's photo: fade 0-85 (the veil's alpha in %), zoom 100-300, x y the point of the photo at the frame's centre
struct Look {
    double fade = 45, zoom = 100, x = 0.5, y = 0.5;
    std::string image;
    bool own_image = false;
};

struct Appearance {
    bool on = false;
    RGB bg{0xf3, 0xe7, 0xd9}, text{0x4a, 0x34, 0x26}, select{0xe0, 0x8a, 0x4c};
    Look all;
    std::map<std::string, Look> windows;  // the windows adjusted separately: cand tip mode fill keyboard bar
    std::string dir;
};

double number(const Json* o, const char* key, double def, double lo, double hi) {
    const Json* v = o ? o->get(key) : nullptr;
    return v && v->is_number() ? std::clamp(v->as_number(), lo, hi) : def;
}

bool safe_name(const std::string& n) {  // a file of the appearance folder: nothing with a path in it
    return !n.empty() && n.find_first_of("\\/:") == std::string::npos && n.find("..") == std::string::npos;
}

Look parse_look(const Json* o, const Look& base, bool window) {
    Look l = base;
    if (!o || !o->is_object()) return l;
    l.fade = number(o, "fade", base.fade, 0, 85);
    l.zoom = number(o, "zoom", base.zoom, 100, 300);
    l.x = number(o, "x", base.x, 0, 1);
    l.y = number(o, "y", base.y, 0, 1);
    if (const Json* im = o->get("image"); im && im->is_string()) {
        l.image = safe_name(im->as_string()) ? im->as_string() : "";
        l.own_image = window;
    }
    return l;
}

Appearance parse_appearance(const Json& a, const std::string& dir) {
    Appearance out;
    out.dir = dir;
    if (!a.is_object()) return out;
    const Json* on = a.get("on");
    out.on = on && on->is_bool() && on->as_bool();
    parse_color(a.get("bg"), out.bg);
    parse_color(a.get("text"), out.text);
    parse_color(a.get("select"), out.select);
    out.all = parse_look(a.get("all"), Look{}, false);
    if (const Json* ws = a.get("windows"); ws && ws->is_object())
        for (auto& [k, v] : ws->members()) {
            static const char* const known[] = {"cand", "tip", "mode", "fill", "keyboard", "bar"};
            if (std::none_of(std::begin(known), std::end(known), [&](const char* w) { return k == w; }) ||
                !v.is_object())
                continue;
            Look l = parse_look(&v, out.all, true);
            if (!l.own_image) l.image = out.all.image;
            out.windows[k] = l;
        }
    return out;
}

Appearance g_look;
std::string g_look_key;

Theme current_theme() {
    if (g_look.on) return derive_theme(g_look.bg, g_look.text, g_look.select);
    NSAppearanceName name = [NSApp.effectiveAppearance
        bestMatchFromAppearancesWithNames:@[ NSAppearanceNameAqua, NSAppearanceNameDarkAqua ]];
    Theme t = [name isEqualToString:NSAppearanceNameDarkAqua] ? kDark : kLight;
    // (the selection in the system's accent color, as the rest of macOS)
    NSColor* accent = [NSColor.controlAccentColor colorUsingColorSpace:NSColorSpace.sRGBColorSpace];
    if (accent) {
        t.accent = RGB{accent.redComponent * 255, accent.greenComponent * 255, accent.blueComponent * 255};
        t.accent_text = luminance(t.accent) > 0.55 ? RGB{0, 0, 0} : RGB{255, 255, 255};
    }
    return t;
}

// photos: loaded once, kept until the file changes (all of them let go when the look changes: an animated one holds
// up to MAX_ANIM_BYTES - appearance.cpp prune_photos)
constexpr size_t MAX_ANIM_BYTES = 64u << 20;  // (an animated photo's frames together at most: else its first frame)

struct Photo {
    NSImage* image = nil;
    long long written = 0;
    bool alpha = false;
    // 動圖 (#56): an animated GIF or APNG, every frame composited (cpp/common/anim_image.h); empty for a still
    std::vector<NSImage*> frames;
    std::vector<int> delays_ms;
    int loops = 0;
};
std::map<std::string, Photo> g_photos;

// 動圖 (#56): the time since the window being drawn was shown (Popup sets it before drawing), and after
// draw_background the time since then of the photo's next frame change (-1: none), for the window's timer
struct AnimClock {
    long long elapsed_ms = 0;
    long long next_ms = -1;
};
AnimClock g_clock;

// a frame (32-bit premultiplied BGRA) as an image
NSImage* frame_image(const std::vector<uint8_t>& px, int w, int h) {
    CFDataRef data = CFDataCreate(nullptr, px.data(), static_cast<CFIndex>(px.size()));
    CGDataProviderRef provider = CGDataProviderCreateWithCFData(data);
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGImageRef cg = CGImageCreate(w, h, 8, 32, w * 4, space, kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little,
                                  provider, nullptr, false, kCGRenderingIntentDefault);
    NSImage* im = cg ? [[NSImage alloc] initWithCGImage:cg size:NSMakeSize(w, h)] : nil;
    if (cg) CGImageRelease(cg);
    CGColorSpaceRelease(space);
    CGDataProviderRelease(provider);
    CFRelease(data);
    return im;
}

bool load_animated(const std::string& path, Photo& p) {
    AnimImage im;
    if (!load_anim(wide_path(path), im, MAX_ANIM_BYTES)) return false;
    std::vector<NSImage*> frames;
    bool alpha = false;
    for (auto& fr : im.frames) {
        for (size_t i = 3; i < fr.size() && !alpha; i += 4) alpha = fr[i] != 255;
        NSImage* f = frame_image(fr, im.w, im.h);
        if (!f) return false;
        frames.push_back(f);
    }
    p.frames = std::move(frames);
    p.delays_ms = std::move(im.delays_ms);
    p.loops = im.loops;
    p.image = p.frames[0];
    p.alpha = alpha;
    return true;
}

NSImage* photo(const std::string& path, bool& alpha, Photo** out = nullptr) {
    struct stat st;
    if (stat(path.c_str(), &st) != 0) return nil;
    long long written = static_cast<long long>(st.st_mtimespec.tv_sec) * 1000000000LL + st.st_mtimespec.tv_nsec;
    Photo& p = g_photos[path];
    if (!p.image || p.written != written) {
        p = Photo{};
        p.written = written;
        if (!load_animated(path, p)) {
            p = Photo{};
            p.written = written;
            p.image = [[NSImage alloc] initWithContentsOfFile:[NSString stringWithUTF8String:path.c_str()]];
            NSBitmapImageRep* rep = (NSBitmapImageRep*)p.image.representations.firstObject;
            p.alpha = [rep isKindOfClass:NSBitmapImageRep.class] && rep.hasAlpha;
        }
        if (p.image.size.width < 1 || p.image.size.height < 1 || p.image.size.width > 8000 ||
            p.image.size.height > 8000)
            p = Photo{};
    }
    alpha = p.alpha;
    if (out) *out = &p;
    return p.image;
}

// ---- drawing (ui.cpp Canvas) ---------------------------------------------------------------------------------------

NSFont* font(const std::string& face, double size) {
    NSFont* f = face.empty() ? nil : [NSFont fontWithName:[NSString stringWithUTF8String:face.c_str()] size:size];
    // (a font this Mac lacks - Microsoft JhengHei UI, the Windows default - is the system's Chinese one)
    if (!f) f = [NSFont fontWithName:@"PingFang TC" size:size];
    return f ?: [NSFont systemFontOfSize:size];
}
NSFont* ui_font(double size) { return font("", size); }
NSFont* label_font(double size) { return [NSFont systemFontOfSize:size]; }

NSString* ns(const std::u16string& s) {
    return [NSString stringWithCharacters:reinterpret_cast<const unichar*>(s.data()) length:s.size()];
}

NSSize measure(NSString* t, NSFont* f) {
    NSSize s = [t sizeWithAttributes:@{NSFontAttributeName : f}];
    return NSMakeSize(std::ceil(s.width), std::ceil(s.height));
}

void box(double x, double y, double w, double h, RGB fill, RGB edge, double radius = 8) {
    NSBezierPath* p = [NSBezierPath bezierPathWithRoundedRect:NSMakeRect(x + 0.5, y + 0.5, w - 1, h - 1)
                                                      xRadius:radius / 2
                                                      yRadius:radius / 2];
    [color(fill) setFill];
    [p fill];
    [color(edge) setStroke];
    p.lineWidth = 1;
    [p stroke];
}

enum Align { Left, Center, Right };

void text(NSString* t, double x, double y, double w, double h, RGB c, NSFont* f, Align align = Left,
          bool ellipsis = false) {
    NSMutableParagraphStyle* p = [[NSMutableParagraphStyle alloc] init];
    p.alignment = align == Center ? NSTextAlignmentCenter : align == Right ? NSTextAlignmentRight : NSTextAlignmentLeft;
    p.lineBreakMode = ellipsis ? NSLineBreakByTruncatingTail : NSLineBreakByClipping;
    NSDictionary* a = @{NSFontAttributeName : f, NSForegroundColorAttributeName : color(c), NSParagraphStyleAttributeName : p};
    double th = measure(t, f).height;
    [t drawInRect:NSMakeRect(x, y + (h - th) / 2, w, th) withAttributes:a];  // (centred in the line, as DT_VCENTER)
}

// 自訂外觀: the window's photo under a veil, clipped to its rounded box, with its border; false if it has none
bool draw_background(const char* window, double w, double h, double radius, RGB border, const PhotoFrame* frame) {
    const Appearance& a = g_look;
    if (!a.on || a.dir.empty()) return false;
    auto it = a.windows.find(window);
    const Look& l = it != a.windows.end() ? it->second : a.all;
    if (l.image.empty()) return false;
    bool alpha = false;
    Photo* p = nullptr;
    NSImage* img = photo(a.dir + "/" + l.image, alpha, &p);
    if (!img) return false;
    if (p && !p->frames.empty()) {  // 動圖 (#56): the frame of the time since the window was shown, and the next one's
        long long next = -1;
        int k = frame_at(p->delays_ms, p->loops, g_clock.elapsed_ms, &next);
        if (k >= 0 && k < static_cast<int>(p->frames.size())) img = p->frames[static_cast<size_t>(k)];
        g_clock.next_ms = next;
    }
    PhotoFrame fr = frame ? *frame : photo_frame(window, 9, 1, 18);
    PhotoPlace pl = photo_place(fr, l.zoom, l.x, l.y, w, h, img.size.width, img.size.height);
    [NSGraphicsContext saveGraphicsState];
    NSBezierPath* clip = [NSBezierPath bezierPathWithRoundedRect:NSMakeRect(0, 0, w, h) xRadius:radius / 2 yRadius:radius / 2];
    [clip addClip];
    if (alpha) {  // see-through pixels show the background color
        [color(a.bg) setFill];
        NSRectFill(NSMakeRect(0, 0, w, h));
    }
    [img drawInRect:NSMakeRect(pl.left, pl.top, pl.w, pl.h) fromRect:NSZeroRect operation:NSCompositingOperationSourceOver
           fraction:1 respectFlipped:YES hints:nil];
    RGB veil = luminance(a.text) > 0.5 ? RGB{0, 0, 0} : RGB{255, 255, 255};
    [[color(veil) colorWithAlphaComponent:l.fade / 100] setFill];
    NSRectFillUsingOperation(NSMakeRect(0, 0, w, h), NSCompositingOperationSourceOver);
    [NSGraphicsContext restoreGraphicsState];
    NSBezierPath* edge = [NSBezierPath bezierPathWithRoundedRect:NSMakeRect(0.5, 0.5, w - 1, h - 1) xRadius:radius / 2 yRadius:radius / 2];
    [color(border) setStroke];
    [edge stroke];
    return true;
}

void glass(double x, double y, double w, double h, RGB c, double alpha, double radius) {
    NSBezierPath* p = [NSBezierPath bezierPathWithRoundedRect:NSMakeRect(x, y, w, h) xRadius:radius / 2 yRadius:radius / 2];
    [[color(c) colorWithAlphaComponent:alpha] setFill];
    [p fill];
}

}  // namespace
}  // namespace sz::mac

// ---- the window ------------------------------------------------------------------------------------------------------

@interface DIMEView : NSView
@property(nonatomic, copy) void (^drawer)(NSRect bounds);
@property(nonatomic, copy) void (^mouseDown)(NSPoint at, NSInteger clicks);
@property(nonatomic, copy) void (^mouseDragged)(NSPoint at);
@property(nonatomic, copy) void (^mouseUp)(NSPoint at);
@end

@implementation DIMEView
- (BOOL)isFlipped {
    return YES;  // (y downwards, as upstream lays its windows out)
}
- (BOOL)acceptsFirstMouse:(NSEvent*)event {
    return YES;
}
- (void)drawRect:(NSRect)dirty {
    if (self.drawer) self.drawer(self.bounds);
}
- (void)mouseDown:(NSEvent*)e {
    if (self.mouseDown) self.mouseDown([self convertPoint:e.locationInWindow fromView:nil], e.clickCount);
}
- (void)mouseDragged:(NSEvent*)e {
    if (self.mouseDragged) self.mouseDragged([self convertPoint:e.locationInWindow fromView:nil]);
}
- (void)mouseUp:(NSEvent*)e {
    if (self.mouseUp) self.mouseUp([self convertPoint:e.locationInWindow fromView:nil]);
}
@end

@interface DIMEPanel : NSPanel
@end

@implementation DIMEPanel
- (instancetype)init {
    self = [super initWithContentRect:NSMakeRect(0, 0, 10, 10)
                            styleMask:NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel
                              backing:NSBackingStoreBuffered
                                defer:YES];
    if (self) {
        self.opaque = NO;
        self.backgroundColor = NSColor.clearColor;
        self.hasShadow = YES;
        self.hidesOnDeactivate = NO;
        self.releasedWhenClosed = NO;
        self.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces |
                                  NSWindowCollectionBehaviorFullScreenAuxiliary | NSWindowCollectionBehaviorStationary |
                                  NSWindowCollectionBehaviorIgnoresCycle;
        self.contentView = [[DIMEView alloc] initWithFrame:NSMakeRect(0, 0, 10, 10)];
    }
    return self;
}
- (BOOL)canBecomeKeyWindow {
    return NO;  // (clicking it must not take the focus from the app)
}
- (BOOL)canBecomeMainWindow {
    return NO;
}
@end

namespace sz::mac {
namespace {

int g_level = NSPopUpMenuWindowLevel;

// a window of the input method (ui.cpp Popup)
struct Popup {
    DIMEPanel* panel = nil;
    bool visible = false;
    double shown_at = 0;  // (when it was shown: an animated photo plays from there, #56)
    NSTimer* anim = nil;  // (an animated photo's next frame)
    // (blocks AppKit may still run after this is gone - a redraw, a timer - check it is alive first)
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);
    virtual ~Popup() {
        *alive = false;
        [anim invalidate];
        if (!panel) return;
        DIMEView* v = (DIMEView*)panel.contentView;
        v.drawer = nil;
        v.mouseDown = nil;
        v.mouseDragged = nil;
        v.mouseUp = nil;
        [panel orderOut:nil];
    }
    DIMEView* view() {
        if (!panel) {
            panel = [[DIMEPanel alloc] init];
            Popup* self = this;
            std::weak_ptr<bool> live = alive;
            DIMEView* v = (DIMEView*)panel.contentView;
            v.drawer = ^(NSRect b) {
                if (auto a = live.lock(); a && *a) self->paint(b.size.width, b.size.height);
            };
            v.mouseDown = ^(NSPoint p, NSInteger clicks) {
                if (auto a = live.lock(); a && *a) self->down(p.x, p.y, static_cast<int>(clicks));
            };
            v.mouseDragged = ^(NSPoint p) {
                if (auto a = live.lock(); a && *a) self->dragged(p.x, p.y);
            };
            v.mouseUp = ^(NSPoint p) {
                if (auto a = live.lock(); a && *a) self->up(p.x, p.y);
            };
        }
        return (DIMEView*)panel.contentView;
    }
    // x y w h: in screen coordinates y downwards (Box)
    // draw, the animated photo's frame of the time since shown; its next frame drawn when due (ui.cpp Popup::paint)
    void paint(double w, double h) {
        long long elapsed = static_cast<long long>((NSDate.timeIntervalSinceReferenceDate - shown_at) * 1000);
        g_clock = AnimClock{elapsed, -1};
        draw(w, h);
        [anim invalidate];
        anim = nil;
        if (g_clock.next_ms >= 0 && visible) {
            double wait = std::clamp<long long>(g_clock.next_ms - elapsed, 20, 60000) / 1000.0;
            std::weak_ptr<bool> live = alive;
            DIMEPanel* pn = panel;
            anim = [NSTimer scheduledTimerWithTimeInterval:wait repeats:NO block:^(NSTimer*) {
                if (auto a = live.lock(); a && *a) [pn.contentView setNeedsDisplay:YES];
            }];
        }
    }
    void place(double x, double y, double w, double h) {
        view();
        if (!visible) shown_at = NSDate.timeIntervalSinceReferenceDate;  // (shown again: an animated photo starts over)
        panel.level = g_level;
        [panel setFrame:unflip(x, y, w, h) display:NO];
        [panel.contentView setNeedsDisplay:YES];
        [panel orderFrontRegardless];
        visible = true;
    }
    void hide() {
        if (panel && visible) [panel orderOut:nil];
        [anim invalidate];  // (hidden: no frame plays)
        anim = nil;
        visible = false;
    }
    virtual void draw(double w, double h) = 0;
    virtual void down(double x, double y, int clicks) {}
    virtual void dragged(double x, double y) {}
    virtual void up(double x, double y) {}
};

// ---- candidate list ------------------------------------------------------------------------------------------------

constexpr double CAND_PAD = 6, ROW_GAP = 2, ITEM_PAD_X = 10, ITEM_PAD_Y = 3, TITLE_H = 30;
constexpr int GRID_SHOWN = 4;
constexpr double COL_GAP = 4, SCROLL_H = 6, ARROW_W = 30;

struct Rect {
    double left = 0, top = 0, right = 0, bottom = 0;
    bool contains(double x, double y) const { return left <= x && x < right && top <= y && y < bottom; }
};

struct CandidateWindow : Popup {
    std::function<void(int)> on_pick, on_pick_at;
    std::function<void()> on_expand, on_fold;
    std::vector<std::u16string> items;
    std::vector<Rect> hit;
    Rect arrow, track;
    int index = 0, page = 0, pages = 1, font_size = 18, first = 0, columns = 1, per_line = 1, rows = 9;
    std::string face;
    std::u16string labels = u"123456789";
    bool one_row = false, grid = false;
    double width = 0, height = 0;

    NSString* label(size_t i) const {
        size_t k = grid ? i % static_cast<size_t>(rows) : i;
        return k < labels.size() ? ns(std::u16string(1, labels[k])) : [NSString stringWithFormat:@"%zu", k + 1];
    }
    NSFont* item_font() const { return font(face, font_size); }
    NSFont* num_font() const { return label_font(std::max(11, font_size * 2 / 3)); }

    void layout() {
        NSFont* f = item_font();
        NSFont* num = num_font();
        hit.clear();
        double top = CAND_PAD + TITLE_H;
        double row_h = measure(@"中", f).height + 2 * ITEM_PAD_Y;
        std::vector<double> widths;
        double max_w = 64;
        for (size_t i = 0; i < items.size(); ++i) {
            widths.push_back(measure(label(i), num).width + 6 + measure(ns(items[i]), f).width + 2 * ITEM_PAD_X);
            max_w = std::max(max_w, widths.back());
        }
        if (one_row) {  // a row: each as wide as it is
            double x = CAND_PAD;
            for (size_t i = 0; i < items.size(); ++i) {
                hit.push_back(Rect{x, top, x + widths[i], top + row_h});
                x += widths[i] + ROW_GAP;
            }
            width = x - ROW_GAP + CAND_PAD;
            height = top + row_h + CAND_PAD;
        } else {  // a column (per_line 1) or a grid: cells as wide as the widest, per_line to a row
            int cols = std::max(1, per_line), n_rows = 0;
            for (size_t i = 0; i < items.size(); ++i) {
                int col = static_cast<int>(i) % cols, row = static_cast<int>(i) / cols;
                double x = CAND_PAD + col * (max_w + COL_GAP), y = top + row * (row_h + ROW_GAP);
                hit.push_back(Rect{x, y, x + max_w, y + row_h});
                n_rows = row + 1;
            }
            int shown = std::max(1, std::min(cols, static_cast<int>(items.size())));
            width = CAND_PAD * 2 + shown * max_w + (shown - 1) * COL_GAP;
            height = top + std::max(n_rows, 1) * (row_h + ROW_GAP) - ROW_GAP + CAND_PAD;
        }
        width = std::max(width, 110.0);  // room for the title
        arrow = Rect{width - CAND_PAD - ARROW_W, CAND_PAD, width - CAND_PAD, CAND_PAD + TITLE_H};
        track = Rect{};
    }

    void layout_grid() {
        NSFont* f = item_font();
        NSFont* num = num_font();
        hit.clear();
        // every column as wide as the widest candidate shown, with room for its label
        double text_w = 0, label_w = 0;
        for (auto& item : items) text_w = std::max(text_w, measure(ns(item), f).width);
        for (int i = 0; i < rows; ++i) label_w = std::max(label_w, measure(label(static_cast<size_t>(i)), num).width);
        double col_w = std::max(64.0, label_w + 6 + text_w + 2 * ITEM_PAD_X);
        double row_h = measure(@"中", f).height + 2 * ITEM_PAD_Y;
        double top = CAND_PAD + TITLE_H;
        for (size_t i = 0; i < items.size(); ++i) {
            int col = static_cast<int>(i) / rows, row = static_cast<int>(i) % rows;
            double x = CAND_PAD + col * (col_w + COL_GAP), y = top + row * (row_h + ROW_GAP);
            hit.push_back(Rect{x, y, x + col_w, y + row_h});
        }
        int shown = std::max(1, std::min(GRID_SHOWN, columns));
        width = CAND_PAD * 2 + shown * col_w + (shown - 1) * COL_GAP;
        double bottom = top + rows * (row_h + ROW_GAP) - ROW_GAP;
        track = Rect{};
        if (columns > GRID_SHOWN) {  // more columns than shown: a scroll bar under them
            track = Rect{CAND_PAD, bottom + CAND_PAD, width - CAND_PAD, bottom + CAND_PAD + SCROLL_H};
            bottom = track.bottom;
        }
        height = bottom + CAND_PAD;
        arrow = Rect{width - CAND_PAD - ARROW_W, CAND_PAD, width - CAND_PAD, CAND_PAD + TITLE_H};
    }

    void show(const std::vector<std::u16string>& list, int idx, int pg, int pgs, const std::string& f, int size,
              const std::u16string& keys, int line, const Box& at) {
        items = list;
        index = idx;
        page = pg;
        pages = std::max(pgs, 1);
        face = f;
        font_size = std::clamp(size, 10, 48);
        labels = keys.empty() ? u"123456789" : keys;
        per_line = std::max(1, line);
        one_row = per_line > 1 && per_line >= static_cast<int>(labels.size());
        grid = false;
        layout();
        place_near(at);
    }

    void show_grid(const std::vector<std::u16string>& list, int idx, int first_col, int cols, const std::string& f,
                   int size, const std::u16string& keys, const Box& at) {
        items = list;
        index = idx;
        first = first_col;
        columns = std::max(cols, 1);
        face = f;
        font_size = std::clamp(size, 10, 48);
        labels = keys.empty() ? u"123456789" : keys;
        rows = static_cast<int>(labels.size());
        per_line = 1;
        one_row = false;
        grid = true;
        layout_grid();
        place_near(at);
    }

    void place_near(const Box& text_rect) {
        Box work = work_area(text_rect);
        double x = std::max(std::min(text_rect.left, work.right - width), work.left);
        double y = text_rect.bottom + 4;
        if (y + height > work.bottom) y = text_rect.top - height - 4;  // no room below: go above
        place(x, y, width, height);
    }

    void draw(double w, double h) override {
        Theme th = current_theme();
        // (the photo's frame: a whole page of these settings; spread out (→) it is the column's, #35)
        PhotoFrame frame = photo_frame("cand", static_cast<int>(labels.size()), grid ? 1 : per_line, font_size);
        if (!draw_background("cand", w, h, 10, th.border, &frame)) box(0, 0, w, h, th.key, th.border, 10);
        NSFont* f = item_font();
        NSFont* num = num_font();
        double label_w = 0;  // (the labels in a column of the spread-out list as wide as the widest)
        if (grid)
            for (int i = 0; i < rows; ++i) label_w = std::max(label_w, measure(label(static_cast<size_t>(i)), num).width);
        int selected_col = index / std::max(rows, 1);
        for (size_t i = 0; i < items.size() && i < hit.size(); ++i) {
            const Rect& r = hit[i];
            bool on = static_cast<int>(i) == index;
            if (on) box(r.left, r.top, r.right - r.left, r.bottom - r.top, th.accent, th.accent, 6);
            // the spread-out list labels only the column with the selection (its keys pick in it)
            bool labelled = !grid || static_cast<int>(i) / rows == selected_col;
            NSString* n = label(i);
            double nw = grid ? label_w : measure(n, num).width;
            if (labelled) text(n, r.left + ITEM_PAD_X, r.top, nw + 2, r.bottom - r.top, on ? th.accent_text : th.label, num);
            text(ns(items[i]), r.left + ITEM_PAD_X + nw + 6, r.top, r.right - r.left, r.bottom - r.top,
                 on ? th.accent_text : th.text, f);
        }
        NSFont* title = ui_font(std::max(12, font_size * 3 / 4));
        text(@"候選字", CAND_PAD + ITEM_PAD_X, CAND_PAD, w, TITLE_H, th.label, title);
        // → more: click or press → to spread the list out (a column only); ←: back to the list
        if (grid || (per_line == 1 && page + 1 < pages))
            text(grid ? @"←" : @"→", arrow.left, arrow.top, arrow.right - arrow.left - ITEM_PAD_X / 2,
                 arrow.bottom - arrow.top, th.label, title, Right);
        if (grid && track.right > track.left) {  // which columns of all are shown
            double tw = track.right - track.left;
            double thumb = std::max(24.0, tw * GRID_SHOWN / columns);
            double x = track.left + (tw - thumb) * first / std::max(1, columns - GRID_SHOWN);
            box(track.left, track.top, tw, SCROLL_H, th.key, th.border, SCROLL_H);
            box(x, track.top, thumb, SCROLL_H, th.dim, th.dim, SCROLL_H);
        }
    }

    void up(double x, double y) override {
        if (arrow.contains(x, y)) {
            if (grid && on_fold) on_fold();
            else if (!grid && per_line == 1 && page + 1 < pages && on_expand) on_expand();  // (a row, a grid: none)
            return;
        }
        for (size_t i = 0; i < hit.size(); ++i)
            if (hit[i].contains(x, y)) {
                if (grid && on_pick_at) on_pick_at(first * rows + static_cast<int>(i));
                else if (!grid && on_pick) on_pick(static_cast<int>(i));
                break;
            }
    }
};

// ---- 快速填入 (#21) ---------------------------------------------------------------------------------------------------

constexpr int FILL_ROWS = 9;
constexpr double FILL_TEXT_W = 200, FILL_KEY_W = 90;

struct FillWindow : Popup {
    std::function<void(int)> on_pick;
    std::u16string typed;
    std::string face;
    std::vector<std::pair<std::u16string, std::u16string>> items;
    int index = 0, first = 0, font_size = 18, rows_shown = 0;
    double row_h = 30, w_ = 260;

    void show(const std::u16string& t, const std::vector<std::pair<std::u16string, std::u16string>>& list, int idx,
              const std::string& f, int size, const Box& text_rect) {
        typed = t;
        items = list;
        index = std::clamp(idx, 0, std::max(0, static_cast<int>(list.size()) - 1));
        face = f;
        font_size = std::clamp(size, 10, 48);
        // the rows shown follow the highlighted one
        if (index < first) first = index;
        if (index >= first + FILL_ROWS) first = index - FILL_ROWS + 1;
        first = std::clamp(first, 0, std::max(0, static_cast<int>(items.size()) - FILL_ROWS));
        rows_shown = std::max(1, std::min(FILL_ROWS, static_cast<int>(items.size())));
        row_h = measure(@"中", font(face, font_size)).height + 2 * ITEM_PAD_Y + 4;
        w_ = CAND_PAD * 2 + ITEM_PAD_X * 3 + FILL_TEXT_W + FILL_KEY_W;
        double h = CAND_PAD * 2 + TITLE_H + rows_shown * row_h;
        Box work = work_area(text_rect);
        double x = std::max(work.left, std::min(text_rect.left, work.right - w_));
        double y = text_rect.bottom + 4;
        if (y + h > work.bottom) y = text_rect.top - h - 4;
        place(x, y, w_, h);
    }

    void draw(double w, double h) override {
        Theme th = current_theme();
        PhotoFrame frame = photo_frame("fill", 0, 0, font_size);  // (9 rows, #35)
        if (!draw_background("fill", w, h, 10, th.border, &frame)) box(0, 0, w, h, th.key, th.border, 10);
        NSFont* f = font(face, font_size);
        NSFont* minor = font(face, std::max(11, font_size * 3 / 4));
        NSFont* title = ui_font(std::max(12, font_size * 3 / 4));
        text(typed.empty() ? @"快速填入" : ns(typed), CAND_PAD + ITEM_PAD_X, CAND_PAD, w_, TITLE_H, th.label, title);
        if (items.empty()) {
            text(typed.empty() ? @"尚未設定快速填入的項目" : @"沒有符合的捷徑", CAND_PAD + ITEM_PAD_X, CAND_PAD + TITLE_H,
                 w_, row_h, th.label, minor);
            return;
        }
        for (int k = 0; k < rows_shown && first + k < static_cast<int>(items.size()); ++k) {
            int i = first + k;
            double y = CAND_PAD + TITLE_H + k * row_h;
            bool on = i == index;
            if (on) box(CAND_PAD, y, w_ - 2 * CAND_PAD, row_h - 2, th.accent, th.accent, 6);
            text(ns(items[i].first), CAND_PAD + ITEM_PAD_X, y, FILL_TEXT_W, row_h - 2, on ? th.accent_text : th.text, f,
                 Left, true);
            text(ns(u"[" + items[i].second + u"]"), CAND_PAD + ITEM_PAD_X * 2 + FILL_TEXT_W, y, FILL_KEY_W, row_h - 2,
                 on ? th.accent_text : th.label, minor, Right, true);
        }
    }

    void up(double x, double y) override {
        double yy = y - CAND_PAD - TITLE_H;
        int k = yy >= 0 ? static_cast<int>(yy / row_h) : -1;
        if (k >= 0 && k < rows_shown && first + k < static_cast<int>(items.size()) && on_pick) on_pick(first + k);
    }
};

// ---- the replacement bar ---------------------------------------------------------------------------------------------

constexpr double BAR_PAD = 8, BAR_ITEM_X = 14, BAR_FONT = 18, BAR_ICON_W = 36;

struct ReplacementBar : Popup {
    std::function<void(int)> on_pick;
    std::vector<std::u16string> items;
    std::vector<Rect> hit;
    int index = -1;
    double width = 0, height = 0;

    void show(const std::vector<std::u16string>& list, int idx, const Box& r) {
        items = list;
        index = idx;
        NSFont* f = ui_font(BAR_FONT);
        hit.clear();
        double x = BAR_PAD, h = measure(@"中", f).height + 12;
        for (auto& item : items) {
            double w = measure(ns(item), f).width + 2 * BAR_ITEM_X;
            hit.push_back(Rect{x, BAR_PAD, x + w, BAR_PAD + h});
            x += w + 4;
        }
        width = x + BAR_ICON_W;
        height = BAR_PAD * 2 + h;
        Box work = work_area(r);
        double px = std::max(std::min(r.left - BAR_PAD, work.right - width), work.left);
        double py = r.top - height - 4;
        if (py < work.top) py = r.bottom + 4;  // no room above: below
        place(px, py, width, height);
    }

    void draw(double w, double h) override {
        Theme th = current_theme();
        if (!draw_background("bar", w, h, 10, th.border, nullptr)) box(0, 0, w, h, th.key, th.border, 10);
        NSFont* f = ui_font(BAR_FONT);
        for (size_t i = 0; i < items.size() && i < hit.size(); ++i) {
            const Rect& r = hit[i];
            bool on = static_cast<int>(i) == index;
            if (on) box(r.left, r.top, r.right - r.left, r.bottom - r.top, th.accent, th.accent, 6);
            text(ns(items[i]), r.left, r.top, r.right - r.left, r.bottom - r.top, on ? th.accent_text : th.text, f, Center);
        }
        // ↑ to go in; once in, ↵ takes the highlighted one
        text(index < 0 ? @"↑" : @"↵", w - BAR_ICON_W, 0, BAR_ICON_W - 4, h, th.label, label_font(BAR_FONT), Center);
    }

    void up(double x, double y) override {
        for (size_t i = 0; i < hit.size(); ++i)
            if (hit[i].contains(x, y) && on_pick) {
                on_pick(static_cast<int>(i));
                break;
            }
    }
};

// ---- the Tab hint, and the 中／英 box ------------------------------------------------------------------------------

constexpr double HINT_FONT = 16, HINT_PAD_X = 7, HINT_PAD_Y = 3;

struct HintWindow : Popup {
    std::u16string shown;
    std::string look = "tip";  // its photo in 自訂外觀: "tip" (the Tab hint) or "mode" (the 中／英 box)
    double w_ = 0, h_ = 0;
    bool below = false;
    unsigned generation = 0;

    // text right after `r` (the text being typed); hides itself after `ms` if not 0. below: under the line instead
    void show(const std::u16string& t, const Box& r, unsigned ms = 0, bool under = false) {
        shown = t;
        below = under;
        NSSize sz = measure(ns(t), ui_font(HINT_FONT));
        w_ = sz.width + 2 * HINT_PAD_X;
        h_ = sz.height + 2 * HINT_PAD_Y;
        Box work = work_area(r);
        if (below) {  // (as ZhuyinTip::show places its box)
            double x = std::max(work.left, std::min(r.left, work.right - w_));
            double y = r.bottom + 2;
            if (y + h_ > work.bottom) y = r.top - 2 - h_;
            place(x, y, w_, h_);
        } else {
            double x = std::min(r.right + 3, work.right - w_);
            double line = r.bottom - r.top;
            double y = line >= h_ ? r.top + (line - h_) / 2 : r.bottom - h_;  // a thin caret line: its bottom
            place(x, y, w_, h_);
        }
        unsigned g = ++generation;
        if (ms) {
            HintWindow* self = this;
            std::weak_ptr<bool> live = alive;
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, static_cast<int64_t>(ms) * NSEC_PER_MSEC),
                           dispatch_get_main_queue(), ^{
                               auto a = live.lock();
                               if (a && *a && self->generation == g) self->hide();
                           });
        }
    }

    void draw(double w, double h) override {
        Theme th = current_theme();
        if (!draw_background(look.c_str(), w, h, 6, th.hint_border, nullptr)) box(0, 0, w, h, th.hint, th.hint_border, 6);
        text(ns(shown), 0, 0, w, h, th.hint_text, ui_font(HINT_FONT), Center);
    }
};

// ---- the zhuyin under the keys (英文字母＋注音提示) ------------------------------------------------------------------

struct ZhuyinTip : Popup {
    std::u16string shown;
    void show(const std::u16string& t, const Box& r) {
        shown = t;
        NSSize sz = measure(ns(t), ui_font(HINT_FONT));
        double w = sz.width + 2 * HINT_PAD_X, h = sz.height + 2 * HINT_PAD_Y;
        Box work = work_area(r);
        double x = std::max(work.left, std::min(r.left, work.right - w));
        double y = r.bottom + 2;
        if (y + h > work.bottom) y = r.top - 2 - h;
        place(x, y, w, h);
    }
    void draw(double w, double h) override {
        Theme th = current_theme();
        box(0, 0, w, h, th.accent, th.accent, 4);
        text(ns(shown), 0, 0, w, h, th.accent_text, ui_font(HINT_FONT), Center);
    }
};

// ---- symbol keyboard ---------------------------------------------------------------------------------------------------

constexpr double UNIT = 56, GAP = 6, KEY_H = 50, PAD = 14, TAB_H = 46;

struct SymbolKeyboard : Popup {
    std::function<void(char)> on_key;
    std::function<void(int)> on_page;
    std::function<void()> on_close;
    std::string state_path;  // keyboard.json: where the user dragged it

    struct Item {
        double x, y, w, h;
        enum Kind { Key, Tab, Close } kind;
        int value;
    };
    std::vector<Item> items;
    double width = 0, height = 0;
    int page = 0, cursor = 0;
    std::vector<std::u16string> names, keys;  // the pages shown, the open page's 47 symbols (符號鍵盤自訂, #69)
    bool dragging = false;
    NSPoint drag_mouse{}, drag_origin{};

    void build() {
        items.clear();
        double inner = 13 * UNIT + 13 * GAP + UNIT * 1.5;  // row 0: 13 keys + backspace
        double y0 = PAD + TAB_H;
        int index = 0;
        // (Tab, Caps, Shift, Enter and ⌫ are not drawn - they type nothing and 符號鍵盤內容 cannot set them - but the
        // rows keep their stagger, as the settings page lays the keys out: ui.cpp, the user 2026-11-25)
        for (int r = 0; r < 4; ++r) {
            double y = y0 + r * (KEY_H + GAP);
            double x = PAD;
            int n = static_cast<int>(std::char_traits<char>::length(symbols::ROWS[r]));
            double left = r == 0 ? 0 : r == 1 ? UNIT * 1.5 : std::floor((inner - n * UNIT - (n + 1) * GAP) / 2);
            if (left) x += left + GAP;
            for (int k = 0; k < n; ++k) {
                items.push_back(Item{x, y, UNIT, KEY_H, Item::Key, index++});
                x += UNIT + GAP;
            }
        }
        // the tabs: 100 wide as ever, narrower when more are shown (at most 10, #69), the × kept free
        int tabs = static_cast<int>(names.size());
        double room = inner - 34 - 8;
        double step = tabs ? std::min(112.0, std::floor(room / tabs)) : 112, tab_w = std::min(100.0, step - 6);
        for (int p = 0; p < tabs; ++p) items.push_back(Item{PAD + p * step, PAD, tab_w, TAB_H - 12, Item::Tab, p});
        items.push_back(Item{PAD + inner - 34, PAD + 2, 30, 30, Item::Close, 0});
        width = PAD * 2 + inner;
        height = y0 + 4 * (KEY_H + GAP) - GAP + PAD;
    }

    bool load_position(double& x, double& y) const {
        std::string saved;
        if (!read_file(wide_path(state_path), saved)) return false;
        bool ok = false;
        Json j = Json::parse(saved, &ok);
        auto* jx = j.get("x");
        auto* jy = j.get("y");
        if (!ok || !jx || !jy || !jx->is_number() || !jy->is_number()) return false;
        x = jx->as_number();
        y = jy->as_number();
        return true;
    }

    void save_position(bool keep) {
        Json j = Json::object();
        if (keep && panel) {
            Box b = flip(panel.frame);
            j["x"] = Json(static_cast<int>(b.left));
            j["y"] = Json(static_cast<int>(b.top));
        }
        write_file_atomic(wide_path(state_path), j.dump());
    }

    void show(int pg, int cur, const std::vector<std::u16string>& page_names, const std::vector<std::u16string>& page_keys,
              const Box& caret) {
        bool was_visible = visible;
        bool tabs_changed = page_names != names;
        names = page_names;
        keys = page_keys;
        if (items.empty() || tabs_changed) build();  // (the tabs follow the table: 符號鍵盤自訂, #69)
        page = pg;
        cursor = cur;
        if (was_visible) {
            [view() setNeedsDisplay:YES];
            return;
        }
        // where the user dragged it last, else under the caret
        double sx, sy;
        if (load_position(sx, sy)) {
            NSPoint centre = NSMakePoint(sx + width / 2, screen_top() - (sy + height / 2));
            for (NSScreen* s in NSScreen.screens)
                if (NSPointInRect(centre, s.frame)) return place(sx, sy, width, height);
        }
        Box work = work_area(caret);
        double x = (work.left + work.right - width) / 2;
        double y = work.bottom - height - 16;
        if (caret.bottom > caret.top && work.top <= caret.bottom && caret.bottom <= work.bottom) {
            x = std::min(std::max(caret.left - width / 3, work.left), work.right - width);
            double below = caret.bottom + 8, above = caret.top - height - 8;
            y = below + height <= work.bottom ? below : std::max(above, work.top);
        }
        place(x, y, width, height);
    }

    const Item* hit(double x, double y) const {
        for (auto& it : items)
            if (it.x <= x && x < it.x + it.w && it.y <= y && y < it.y + it.h) return &it;
        return nullptr;  // empty spot: grab to drag
    }

    void down(double x, double y, int clicks) override {
        const Item* it = hit(x, y);
        if (!it) {
            if (clicks >= 2) {  // back to following the caret
                save_position(false);
            } else {
                dragging = true;
                drag_mouse = NSEvent.mouseLocation;
                drag_origin = panel.frame.origin;
            }
            return;
        }
        if (it->kind == Item::Key && on_key) on_key(symbols::KEYS[static_cast<size_t>(it->value)]);
        else if (it->kind == Item::Tab && on_page) on_page(it->value);
        else if (it->kind == Item::Close && on_close) on_close();
    }
    void dragged(double, double) override {
        if (!dragging) return;
        NSPoint m = NSEvent.mouseLocation;
        [panel setFrameOrigin:NSMakePoint(drag_origin.x + m.x - drag_mouse.x, drag_origin.y + m.y - drag_mouse.y)];
    }
    void up(double, double) override {
        if (!dragging) return;
        dragging = false;
        save_position(true);
    }

    void draw(double w, double h) override {
        Theme th = current_theme();
        NSFont* sym_font = ui_font(19);
        NSFont* small = label_font(11);
        bool photo_on = draw_background("keyboard", w, h, 14, th.border, nullptr);
        if (!photo_on) box(0, 0, w, h, th.bg, th.border, 14);
        // over a photo a key is see-through: white, more of it under dark text (自訂外觀)
        bool light_text = luminance(th.text) > 0.5;
        auto key_box = [&](const Item& it, RGB face, RGB edge) {
            if (!photo_on) return box(it.x, it.y, it.w, it.h, face, edge);
            glass(it.x, it.y, it.w, it.h, RGB{255, 255, 255}, light_text ? 36 / 255.0 : 140 / 255.0, 6);
            NSBezierPath* p = [NSBezierPath bezierPathWithRoundedRect:NSMakeRect(it.x + 0.5, it.y + 0.5, it.w - 1, it.h - 1)
                                                              xRadius:3
                                                              yRadius:3];
            [color(light_text ? RGB{120, 120, 120} : RGB{255, 255, 255}) setStroke];
            [p stroke];
        };
        for (auto& it : items) {
            if (it.kind == Item::Key) {
                bool on = it.value == cursor;
                if (on) box(it.x, it.y, it.w, it.h, th.accent, th.accent);
                else key_box(it, th.key_face, th.key_border);
                char k = static_cast<char>(std::toupper(static_cast<unsigned char>(symbols::KEYS[static_cast<size_t>(it.value)])));
                text([NSString stringWithFormat:@"%c", k], it.x + 6, it.y + 2, it.w, 16, on ? th.accent_text : th.label, small);
                // (the engine's symbols for the page: an emoji is drawn in colour by AppKit's font fallback - upstream
                // draws those through Direct2D, #69)
                std::u16string sym = it.value < static_cast<int>(keys.size()) ? keys[static_cast<size_t>(it.value)] : u"";
                text(ns(sym), it.x, it.y + 12, it.w, it.h - 12, on ? th.accent_text : th.text, sym_font, Center);
            } else if (it.kind == Item::Tab) {
                bool on = it.value == page;
                if (on) box(it.x, it.y, it.w, it.h, th.accent, th.accent, 8);
                // a page name too wide for its tab (ten tabs, eight wide letters): smaller, 12 at least, then cut with
                // "…" (#131)
                NSString* name = it.value < static_cast<int>(names.size()) ? ns(names[static_cast<size_t>(it.value)]) : @"";
                double size = 16;
                while (size > 12 && measure(name, ui_font(size)).width > it.w - 8) --size;
                text(name, it.x + 4, it.y, it.w - 8, it.h, on ? th.accent_text : th.text, ui_font(size), Center, true);
            } else {
                text(@"✕", it.x, it.y, it.w, it.h, th.text, label_font(20), Center);
            }
        }
    }
};

}  // namespace

// ---- what is shown where (text_service.cpp place_ui) ------------------------------------------------------------------

namespace {
bool wide_char(char16_t c) {  // two terminal cells: Chinese, zhuyin, full-width forms
    return (c >= 0x1100 && c <= 0x115F) || (c >= 0x2E80 && c <= 0xA4CF) || (c >= 0xAC00 && c <= 0xD7A3) ||
           (c >= 0xD800 && c <= 0xDBFF) || (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFE30 && c <= 0xFE4F) ||
           (c >= 0xFF00 && c <= 0xFF60) || (c >= 0xFFE0 && c <= 0xFFE6);
}

int cells(const std::u16string& text, int upto) {  // terminal cells taken by text[0, upto)
    int n = 0;
    for (int i = 0; i < upto && i < static_cast<int>(text.size()); ++i) {
        if (text[i] >= 0xDC00 && text[i] <= 0xDFFF) continue;  // (the second half of a pair)
        n += wide_char(text[i]) ? 2 : 1;
    }
    return n;
}
}  // namespace

int terminal_cells(const std::u16string& text) { return cells(text, static_cast<int>(text.size())); }

struct Panels::Impl {
    Places places;
    Clicks clicks;
    std::string user_dir;
    CandidateWindow cand;
    ReplacementBar bar;
    HintWindow hint, mode;
    ZhuyinTip tip;
    SymbolKeyboard keyboard;
    FillWindow fill;
    Box last_end, last_tip;  // the boxes' last right places, while the text is being typed
    bool last_end_ok = false, last_tip_ok = false;
    Box last_guess;  // the hint's last guessed place (an app that never tells the place after the last character)
    bool last_guess_ok = false;
    Box last_comp;  // ...the text's own, for the candidate box (#102)
    bool last_comp_ok = false;
    ImeState state;
    // (text_service.cpp OnLayoutChange: an app that does not know yet where the text just typed is - browsers, their
    // page drawn in another process - is asked again a moment later, and the boxes put right then)
    ImeSettings cfg;
    unsigned generation = 0;
    bool again = false;
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);
};

Panels::Panels(Places places, Clicks clicks, std::string user_dir) : impl_(std::make_unique<Impl>()) {
    impl_->places = std::move(places);
    impl_->clicks = std::move(clicks);
    impl_->user_dir = std::move(user_dir);
    Impl& m = *impl_;
    m.mode.look = "mode";
    m.cand.on_pick = [&m](int i) { if (m.clicks.pick) m.clicks.pick(i); };
    m.cand.on_pick_at = [&m](int i) { if (m.clicks.pick_at) m.clicks.pick_at(i); };
    m.cand.on_expand = [&m] { if (m.clicks.candidates_op) m.clicks.candidates_op("expand"); };
    m.cand.on_fold = [&m] { if (m.clicks.candidates_op) m.clicks.candidates_op("fold"); };
    m.bar.on_pick = [&m](int i) { if (m.clicks.pick_replacement) m.clicks.pick_replacement(i); };
    m.fill.on_pick = [&m](int i) { if (m.clicks.pick_fill) m.clicks.pick_fill(i); };
    m.keyboard.on_key = [&m](char k) { if (m.clicks.symbol_key) m.clicks.symbol_key(k); };
    m.keyboard.on_page = [&m](int p) { if (m.clicks.symbol_page) m.clicks.symbol_page(p); };
    m.keyboard.on_close = [&m] { if (m.clicks.close_symbols) m.clicks.close_symbols(); };
    m.keyboard.state_path = m.user_dir + "/keyboard.json";
}

Panels::~Panels() { *impl_->alive = false; }

void Panels::update(const ImeState& s, const ImeSettings& cfg) {
    Impl& m = *impl_;
    m.state = s;
    m.cfg = cfg;
    if (!m.again) ++m.generation;
    // 自訂外觀: parsed again only when the object or the folder changed
    std::string key = cfg.appearance.dump() + "|" + cfg.appearance_dir;
    if (key != g_look_key) {
        g_look_key = key;
        g_look = parse_appearance(cfg.appearance, cfg.appearance_dir);
        g_photos.clear();
    }
    g_level = std::max<int>(NSPopUpMenuWindowLevel, m.places.window_level ? m.places.window_level() + 1 : 0);

    // where the text is (text_service.cpp place_ui). InputMethodKit tells a character's place - often only a caret line
    // at its start, the place after the last too in most apps - not the whole text's: the text is placed by its first
    // character, the hint after its last
    int len = static_cast<int>(s.composition.size());
    Box comp{}, end{};
    bool have_comp = len && m.places.char_box && m.places.char_box(0, comp);
    // (#102, GitHub Issue #13: an app that told where the text is and just cannot now - still laying it out - the
    // candidate box stays where it was last put right in this text, as the hint does (last_end), not at the caret or
    // the screen's bottom below; one that never told: as before. Windows asks the system caret first: none here)
    if (!len) m.last_comp_ok = false;
    if (have_comp) {
        m.last_comp = comp;
        m.last_comp_ok = true;
    } else if (len && m.last_comp_ok) {
        comp = m.last_comp;
        have_comp = true;
    }
    // nothing being typed (快速填入 opened, the symbol keyboard): where the caret is; nothing known: the bottom of
    // the screen, as upstream's last resort is the window's
    if (!have_comp && !(m.places.caret_box && m.places.caret_box(comp))) {
        Box work = work_area(Box{100, 100, 101, 120});
        comp = Box{work.left + 40, work.bottom - 80, work.left + 41, work.bottom - 60};
    }
    end = comp;
    // Older apps report from the caret to the end of the line, not the character: no character is that wide, so
    // the caret is its left edge.
    bool line_rect = end.width() > 2 * end.height();
    if (line_rect) end.right = end.left;

    // Where character `at` of the text is. A terminal tells only the cell the text starts at (whatever is asked),
    // so it is worked out from there: Chinese and zhuyin take two cells. An app telling only where a character
    // starts (Chrome, VS Code: a caret line) gives its width by where the next one starts; the last one's, when the
    // place after it is not told either, is guessed (the one before's, or its own at the line's size) - not exact.
    bool terminal = len && have_comp && m.places.terminal && m.places.terminal();
    Box cell = comp;
    auto rect_of = [&](int at, Box& out, bool& guessed) {
        guessed = false;
        if (at < 0 || at >= len) return false;
        if (terminal) {
            double h = cell.height(), cw = cell.width();
            if (cw < h / 4 || cw > h) cw = std::max(1.0, h / 2);  // (one cell: about half as wide as high)
            out = cell;
            out.left = cell.left + cells(s.composition, at) * cw;
            out.right = out.left + (wide_char(s.composition[at]) ? 2 : 1) * cw;
            return true;
        }
        if (!m.places.char_box || !m.places.char_box(at, out)) return false;
        if (out.width() > 2 * out.height()) return false;  // (the line from there: not a character)
        // (a character left of the first on its line: not where it is drawn - VS Code's terminal tells the places in
        // a hidden box of its own, scrolled sideways, a key late)
        if (at > 0 && have_comp && out.left < comp.left - 1 && std::fabs(out.top - comp.top) < comp.height() / 2)
            return false;
        if (out.width() <= 1) {
            Box next{}, prev{};
            if (m.places.char_box(at + 1, next) && next.left - out.left > 1 && next.left - out.left <= 2 * out.height()) {
                out.right = next.left;
            } else {
                guessed = true;
                double w = at > 0 && m.places.char_box(at - 1, prev) && out.left - prev.left > 1 ? out.left - prev.left : 0;
                if (w <= 0 || w > 2 * out.height())
                    w = measure(ns(s.composition.substr(at, 1)), [NSFont systemFontOfSize:std::max(10.0, out.height() * 0.82)]).width;
                out.right = out.left + w;
            }
        }
        return true;
    };
    auto rect_at = [&](int at, Box& out) {
        bool guessed = false;
        return rect_of(at, out, guessed);
    };
    // Other apps may not know yet, the text just changed (browsers): then a box stays where it was last put right,
    // not back at the start of the text; asked again a moment later (upstream: when the app says it knows,
    // OnLayoutChange - macOS tells nothing of the kind) and everything is put in place again
    if (!len) m.last_end_ok = m.last_tip_ok = m.last_guess_ok = false;
    Box last{};
    bool guessed = false;
    bool found = len && rect_of(len - 1, last, guessed);
    bool exact_end = found && !guessed, told = exact_end;  // (told: by the app now, not kept from before)
    if (exact_end) {
        end = last;
        m.last_end = last;
        m.last_end_ok = true;
        line_rect = false;
    } else if (m.last_end_ok) {
        end = m.last_end;
        exact_end = true;
    } else if (found) {
        end = last;  // (a guess: the hint goes under the line, where it cannot cover the text)
        m.last_guess = last;
        m.last_guess_ok = true;
    } else if (m.last_guess_ok) {
        end = m.last_guess;  // (the new character's place not told yet: where it was, not back at the text's start)
    }
    if (len && !told && !m.again) {  // (a place kept from the text before may be a character short: asked again too)
        unsigned g = m.generation;
        std::weak_ptr<bool> live = m.alive;
        Panels* self = this;
        for (int ms : {50, 150, 400})
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, static_cast<int64_t>(ms) * NSEC_PER_MSEC),
                           dispatch_get_main_queue(), ^{
                               auto a = live.lock();
                               if (!a || !*a || self->impl_->generation != g) return;
                               Impl& n = *self->impl_;
                               n.again = true;
                               // (nothing may get out of here: an exception from a block on the main queue ends
                               // the input method, and the user is left with ABC)
                               @try {
                                   try {
                                       self->update(n.state, n.cfg);
                                   } catch (const std::exception& e) {
                                       NSLog(@"DualityIME: putting the windows in place again failed: %s", e.what());
                                   }
                               } @catch (NSException* e) {
                                   NSLog(@"DualityIME: putting the windows in place again failed: %@ %@", e.name, e.reason);
                               }
                               n.again = false;
                           });
    }
    Box rc;
    // the 中／英 box is under the line for a moment: gone as soon as another box comes up there
    if (!s.candidates.empty() || !s.zhuyin_tip.empty() || s.symbol_page >= 0) m.mode.hide();
    if (!s.candidates.empty()) {
        if (s.cand_expanded)
            m.cand.show_grid(s.cand_grid, s.cand_grid_index, s.cand_first, s.cand_pages, cfg.cand_font, cfg.cand_font_size,
                             s.cand_labels, comp);
        else
            m.cand.show(s.candidates, s.cand_index, s.cand_page, s.cand_pages, cfg.cand_font, cfg.cand_font_size,
                        s.cand_labels, s.cand_per_line, comp);
    } else {
        m.cand.hide();
    }
    // only while it is open - after ↑ (repl_index >= 0): never by itself when the caret comes before a character,
    // after a pick or after Esc closed another box (#68, the user 2026-11-24)
    if (!s.replacements.empty() && s.repl_index >= 0 && s.candidates.empty() && s.symbol_page < 0) {
        // above the character after the caret
        Box at = comp;
        if (rect_at(s.cursor, rc)) at = rc;
        m.bar.show(s.replacements, s.repl_index, at);
    } else {
        m.bar.hide();
    }
    if (!s.hint.empty() && s.candidates.empty() && s.symbol_page < 0) {
        // (after the last character; with the caret inside - a bracket Tab closes there, #97 - after the character
        // before the caret, where Tab puts it)
        Box hint_at = end;
        bool rough = line_rect || !exact_end;
        if (s.cursor > 0 && s.cursor < len && rect_at(s.cursor - 1, rc)) {
            hint_at = rc;
            rough = false;
        }
        m.hint.show(s.hint, hint_at, 0, rough);
        if (m.places.log) {
            char line[200];
            std::snprintf(line, sizeof line, "  hint %s: len %d, text from %.0f,%.0f, end %.0f-%.0f (%s)%s",
                          line_rect || !exact_end ? "under the line" : "after the text", len, comp.left, comp.top,
                          end.left, end.right, told ? "told" : exact_end ? "kept" : found ? "guessed" : m.last_guess_ok ? "kept guess" : "the start",
                          m.again ? ", asked again" : "");
            m.places.log(line);
        }
    } else {
        m.hint.hide();
    }
    if (!s.zhuyin_tip.empty() && s.candidates.empty() && s.replacements.empty() && s.symbol_page < 0) {
        // under the keys of the unfinished syllable (their first character), like the ASUS IME
        Box at = end;
        if (rect_at(s.zhuyin_tip_at, rc)) {
            at = rc;
            m.last_tip = rc;
            m.last_tip_ok = true;
        } else if (m.last_tip_ok) {
            at = m.last_tip;
        }
        m.tip.show(s.zhuyin_tip, at);
    } else {
        m.tip.hide();
    }
    if (s.symbol_page >= 0) m.keyboard.show(s.symbol_page, s.symbol_cursor, s.symbol_names, s.symbol_keys, comp);
    else m.keyboard.hide();
    if (s.fill_open) m.fill.show(s.fill_typed, s.fill_items, s.fill_index, cfg.cand_font, cfg.cand_font_size, comp);
    else m.fill.hide();
}

void Panels::hide() {
    Impl& m = *impl_;
    // what was typed is gone (sent as shown, the focus elsewhere): the asks again still to come are for it - not made,
    // or they would ask the app where text no longer there is
    ++m.generation;
    m.last_end_ok = m.last_tip_ok = m.last_guess_ok = m.last_comp_ok = false;
    m.cand.hide();
    m.bar.hide();
    m.hint.hide();
    m.tip.hide();
    m.keyboard.hide();
    m.fill.hide();
}

void Panels::show_mode(const std::u16string& text, bool below) {
    Impl& m = *impl_;
    Box rc;
    int len = static_cast<int>(m.state.composition.size());
    bool found = len ? (m.places.char_box && m.places.char_box(m.state.cursor, rc))
                     : (m.places.caret_box && m.places.caret_box(rc));
    if (!found) {
        Box work = work_area(Box{100, 100, 101, 120});
        rc = Box{work.left + 40, work.bottom - 80, work.left + 41, work.bottom - 60};
    }
    m.mode.show(text, rc, 800, below);
}

}  // namespace sz::mac
