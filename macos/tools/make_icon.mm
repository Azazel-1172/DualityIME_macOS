// The input method's icons from upstream's vector source (icons/中英混打.svg: rects and polygons drawn in order, dark
// shapes on a light square).
//   make_icon <icon.svg> <out.tiff>            the menu bar icon. A template image: the dark shapes black, the light
//                                              ones cut out, nothing else, at 16 x 16 and 32 x 32 (Retina) in one TIFF
//   make_icon --app <icon.svg> <out.iconset>   the app icon (the settings window's, its entry in 應用程式): the picture
//                                              in its own colours, as the Windows version's installer/app.ico, in a
//                                              rounded square on macOS's icon grid; the PNGs iconutil makes an .icns of
#import <Cocoa/Cocoa.h>

#include <cstdio>
#include <string>
#include <vector>

struct Shape {
    std::vector<NSPoint> points;
    bool dark;
    NSColor* color;  // (the app icon: drawn in its own colours)
    bool backdrop;   // the light square behind it all
};

static unsigned hex_fill(NSString* fill, bool* ok) {
    unsigned v = 0;
    *ok = fill.length == 7 && [[NSScanner scannerWithString:[fill substringFromIndex:1]] scanHexInt:&v];
    return v;
}

static bool dark_fill(NSString* fill) {
    bool ok = false;
    unsigned v = hex_fill(fill, &ok);
    if (!ok) return true;
    double lum = 0.2126 * ((v >> 16) & 255) + 0.7152 * ((v >> 8) & 255) + 0.0722 * (v & 255);
    return lum < 128;
}

static NSColor* fill_color(NSString* fill) {
    bool ok = false;
    unsigned v = hex_fill(fill, &ok);
    if (!ok) return NSColor.blackColor;
    return [NSColor colorWithSRGBRed:((v >> 16) & 255) / 255.0 green:((v >> 8) & 255) / 255.0 blue:(v & 255) / 255.0
                               alpha:1];
}

static NSString* attr(NSXMLElement* e, NSString* name) { return [e attributeForName:name].stringValue ?: @""; }

static NSBitmapImageRep* bitmap(int px) {
    return [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:nullptr
                                                   pixelsWide:px
                                                   pixelsHigh:px
                                                bitsPerSample:8
                                              samplesPerPixel:4
                                                     hasAlpha:YES
                                                     isPlanar:NO
                                               colorSpaceName:NSDeviceRGBColorSpace
                                                  bytesPerRow:0
                                                 bitsPerPixel:0];
}

// a shape of the size x size picture, scaled by k and moved by (dx, dy), with y running up
static NSBezierPath* shape_path(const Shape& s, double size, double k, double dx, double dy) {
    NSBezierPath* p = [NSBezierPath bezierPath];
    for (size_t i = 0; i < s.points.size(); ++i) {
        NSPoint q = NSMakePoint(dx + s.points[i].x * k, dy + (size - s.points[i].y) * k);  // (SVG's y runs down)
        i ? [p lineToPoint:q] : [p moveToPoint:q];
    }
    [p closePath];
    return p;
}

// the app icon at px x px. macOS's grid: on a 1024 canvas, an 824 square with rounded corners, a shadow under it
static NSBitmapImageRep* app_icon(const std::vector<Shape>& shapes, double size, int px) {
    NSBitmapImageRep* rep = bitmap(px);
    NSGraphicsContext* ctx = [NSGraphicsContext graphicsContextWithBitmapImageRep:rep];
    [NSGraphicsContext saveGraphicsState];
    NSGraphicsContext.currentContext = ctx;
    ctx.shouldAntialias = YES;
    ctx.imageInterpolation = NSImageInterpolationHigh;
    double u = px / 1024.0;
    NSRect square = NSMakeRect(100 * u, 100 * u, 824 * u, 824 * u);
    NSBezierPath* rounded = [NSBezierPath bezierPathWithRoundedRect:square xRadius:185 * u yRadius:185 * u];
    NSColor* back = NSColor.whiteColor;
    for (const Shape& s : shapes)
        if (s.backdrop) back = s.color;
    [NSGraphicsContext saveGraphicsState];
    NSShadow* shadow = [NSShadow new];
    shadow.shadowOffset = NSMakeSize(0, -10 * u);
    shadow.shadowBlurRadius = 20 * u;
    shadow.shadowColor = [NSColor colorWithWhite:0 alpha:0.3];
    [shadow set];
    [back setFill];
    [rounded fill];
    [NSGraphicsContext restoreGraphicsState];
    [NSGraphicsContext saveGraphicsState];
    [rounded addClip];
    double k = square.size.width / size;
    for (const Shape& s : shapes) {
        if (s.backdrop) continue;
        [s.color setFill];
        [shape_path(s, size, k, square.origin.x, square.origin.y) fill];
    }
    [NSGraphicsContext restoreGraphicsState];
    // (an edge, so the light square stays apart from a white window behind it)
    [[NSColor colorWithWhite:0 alpha:0.08] setStroke];
    NSBezierPath* edge = [NSBezierPath bezierPathWithRoundedRect:NSInsetRect(square, 0.5 * u, 0.5 * u)
                                                         xRadius:184.5 * u
                                                         yRadius:184.5 * u];
    edge.lineWidth = std::max(1.0 * u, 0.5);
    [edge stroke];
    [NSGraphicsContext restoreGraphicsState];
    return rep;
}

// the PNGs of an .iconset (iconutil -c icns): each size and its Retina twin, drawn at its own pixel size
static int write_iconset(const std::vector<Shape>& shapes, double size, NSString* dir) {
    NSError* error = nil;
    if (![NSFileManager.defaultManager createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil
                                                       error:&error]) {
        std::fprintf(stderr, "make_icon: %s\n", error.localizedDescription.UTF8String);
        return 1;
    }
    for (int pt : {16, 32, 128, 256, 512}) {
        for (int scale : {1, 2}) {
            NSString* name = scale == 1 ? [NSString stringWithFormat:@"icon_%dx%d.png", pt, pt]
                                        : [NSString stringWithFormat:@"icon_%dx%d@2x.png", pt, pt];
            NSData* png = [app_icon(shapes, size, pt * scale) representationUsingType:NSBitmapImageFileTypePNG
                                                                           properties:@{}];
            if (![png writeToFile:[dir stringByAppendingPathComponent:name] atomically:YES]) {
                std::fprintf(stderr, "make_icon: cannot write %s/%s\n", dir.UTF8String, name.UTF8String);
                return 1;
            }
        }
    }
    return 0;
}

int main(int argc, const char* argv[]) {
    @autoreleasepool {
        bool app = argc == 4 && std::string(argv[1]) == "--app";
        if (argc != 3 && !app) {
            std::fprintf(stderr, "usage: make_icon <icon.svg> <out.tiff>\n"
                                 "       make_icon --app <icon.svg> <out.iconset>\n");
            return 2;
        }
        if (app) ++argv;
        NSError* error = nil;
        NSURL* url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:argv[1]]];
        NSXMLDocument* doc = [[NSXMLDocument alloc] initWithContentsOfURL:url options:0 error:&error];
        if (!doc) {
            std::fprintf(stderr, "make_icon: %s\n", error.localizedDescription.UTF8String);
            return 1;
        }
        NSXMLElement* svg = doc.rootElement;
        NSArray* box = [attr(svg, @"viewBox") componentsSeparatedByCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
        double size = box.count == 4 ? [box[2] doubleValue] : 768;
        std::vector<Shape> shapes;
        for (NSXMLNode* node in svg.children) {
            if (node.kind != NSXMLElementKind) continue;
            NSXMLElement* e = (NSXMLElement*)node;
            Shape s;
            s.dark = dark_fill(attr(e, @"fill"));
            s.color = fill_color(attr(e, @"fill"));
            s.backdrop = false;
            if ([e.name isEqualToString:@"rect"]) {
                double x = attr(e, @"x").doubleValue, y = attr(e, @"y").doubleValue;
                double w = attr(e, @"width").doubleValue, h = attr(e, @"height").doubleValue;
                s.backdrop = !s.dark && w >= size && h >= size;
                s.points = {NSMakePoint(x, y), NSMakePoint(x + w, y), NSMakePoint(x + w, y + h), NSMakePoint(x, y + h)};
            } else if ([e.name isEqualToString:@"polygon"]) {
                NSArray* pairs = [attr(e, @"points") componentsSeparatedByCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
                for (NSString* pair in pairs) {
                    NSArray* xy = [pair componentsSeparatedByString:@","];
                    if (xy.count == 2) s.points.push_back(NSMakePoint([xy[0] doubleValue], [xy[1] doubleValue]));
                }
            } else {
                continue;
            }
            if (s.points.size() >= 3) shapes.push_back(s);
        }
        if (app) return write_iconset(shapes, size, [NSString stringWithUTF8String:argv[2]]);
        NSImage* image = [[NSImage alloc] initWithSize:NSMakeSize(16, 16)];
        for (int px : {16, 32}) {
            NSBitmapImageRep* rep = bitmap(px);
            rep.size = NSMakeSize(16, 16);
            NSGraphicsContext* ctx = [NSGraphicsContext graphicsContextWithBitmapImageRep:rep];
            [NSGraphicsContext saveGraphicsState];
            NSGraphicsContext.currentContext = ctx;
            ctx.shouldAntialias = YES;
            [NSColor.clearColor set];
            NSRectFill(NSMakeRect(0, 0, 16, 16));
            double k = 16 / size;  // (in points: the 32-pixel picture is the same 16 points at twice the density)
            for (const Shape& s : shapes) {
                if (s.backdrop) continue;  // (the light square: nothing in a template image)
                ctx.compositingOperation = s.dark ? NSCompositingOperationSourceOver : NSCompositingOperationClear;
                [NSColor.blackColor setFill];
                [shape_path(s, size, k, 0, 0) fill];
            }
            [NSGraphicsContext restoreGraphicsState];
            [image addRepresentation:rep];
        }
        [image setTemplate:YES];  // (template: a C++ word, so not the property syntax)
        NSData* tiff = [image TIFFRepresentation];
        if (![tiff writeToFile:[NSString stringWithUTF8String:argv[2]] atomically:YES]) {
            std::fprintf(stderr, "make_icon: cannot write %s\n", argv[2]);
            return 1;
        }
    }
    return 0;
}
