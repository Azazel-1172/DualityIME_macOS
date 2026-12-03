// 自訂外觀的動圖 (#56): upstream's cpp/common/anim_image.cpp on macOS. Its header (cpp/common/anim_image.h) is brought
// in as it is; the reading here: upstream reads a GIF's frames with WIC (each frame's own rectangle, its disposal) and
// an APNG with its own chunk reader, each frame a PNG of its own for WIC. Here a GIF is read by hand (its blocks, LZW)
// into the same raw frames, and an APNG's frames are decoded by ImageIO; the compositing, the delays and frame_at are
// upstream's, so the frames are the ones Windows shows (tests/test_anim_image.py checks them through sz_trace --anim).
#include "anim_image.h"

#import <CoreGraphics/CoreGraphics.h>
#import <ImageIO/ImageIO.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>

#include "platform.h"

namespace sz {

namespace {

constexpr size_t MAX_FILE = 64u << 20;  // (a file larger than this is no photo to play)

bool read_all(const std::wstring& path, std::vector<uint8_t>& out) {
    std::FILE* f = sz_fopen(path.c_str(), L"rb");
    if (!f) return false;
    bool ok = std::fseek(f, 0, SEEK_END) == 0;
    long long size = ok ? static_cast<long long>(ftello(f)) : -1;
    ok = ok && size > 0 && static_cast<unsigned long long>(size) <= MAX_FILE && std::fseek(f, 0, SEEK_SET) == 0;
    if (ok) {
        out.resize(static_cast<size_t>(size));
        ok = std::fread(out.data(), 1, out.size(), f) == out.size();
    }
    std::fclose(f);
    return ok;
}

int played_delay(long long ms) { return ms <= 10 ? 100 : static_cast<int>(std::min<long long>(ms, 60000)); }

// a frame's pixels onto the picture at (x, y): over what is there (premultiplied), or replacing it
void put(std::vector<uint8_t>& canvas, int cw, int ch, const std::vector<uint8_t>& px, int fw, int fh, int x, int y,
         bool over) {
    for (int r = 0; r < fh; ++r) {
        int cy = y + r;
        if (cy < 0 || cy >= ch) continue;
        for (int c = 0; c < fw; ++c) {
            int cx = x + c;
            if (cx < 0 || cx >= cw) continue;
            const uint8_t* s = &px[(static_cast<size_t>(r) * fw + c) * 4];
            uint8_t* d = &canvas[(static_cast<size_t>(cy) * cw + cx) * 4];
            if (!over || s[3] == 255) {
                std::memcpy(d, s, 4);
            } else if (s[3]) {
                int keep = 255 - s[3];
                for (int i = 0; i < 4; ++i) d[i] = static_cast<uint8_t>(s[i] + (d[i] * keep + 127) / 255);
            }
        }
    }
}

void clear(std::vector<uint8_t>& canvas, int cw, int ch, int x, int y, int w, int h) {
    for (int r = std::max(0, y); r < std::min(ch, y + h); ++r) {
        int x0 = std::max(0, x), x1 = std::min(cw, x + w);
        if (x1 > x0) std::memset(&canvas[(static_cast<size_t>(r) * cw + x0) * 4], 0, static_cast<size_t>(x1 - x0) * 4);
    }
}

// ---- GIF: its blocks read here, each frame as WIC gives it (its own rectangle, 32-bit premultiplied BGRA) ----------

uint16_t le16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }

// the sub-blocks from `pos` (each a length byte and its bytes, a 0 ends them) joined; pos after them. false: cut short
bool sub_blocks(const std::vector<uint8_t>& f, size_t& pos, std::vector<uint8_t>* out) {
    while (pos < f.size()) {
        size_t n = f[pos++];
        if (!n) return true;
        if (n > f.size() - pos) return false;
        if (out) out->insert(out->end(), &f[pos], &f[pos] + n);
        pos += n;
    }
    return false;
}

// GIF's LZW into `count` colour indices (fewer when the data ends first: the rest stays 0)
void lzw(const std::vector<uint8_t>& data, int min_size, size_t count, std::vector<uint8_t>& out) {
    out.assign(count, 0);
    if (min_size < 2 || min_size > 8) return;
    const int clear_code = 1 << min_size, end_code = clear_code + 1;
    std::vector<uint16_t> prefix(4096);
    std::vector<uint8_t> suffix(4096), first(4096), stack;
    for (int i = 0; i < clear_code; ++i) suffix[i] = first[i] = static_cast<uint8_t>(i);
    int size = min_size + 1, next = end_code + 1, prev = -1;
    size_t at = 0, bit = 0, total = data.size() * 8;
    while (at < count && bit + size <= total) {
        int code = 0;
        for (int i = 0; i < size; ++i, ++bit) code |= ((data[bit >> 3] >> (bit & 7)) & 1) << i;
        if (code == clear_code) {
            size = min_size + 1;
            next = end_code + 1;
            prev = -1;
            continue;
        }
        if (code == end_code) break;
        int c = code;
        stack.clear();
        if (prev < 0) {
            if (code >= clear_code) break;  // (no string yet to refer to)
        } else if (code >= next) {  // (the string being made: the last one and its first character)
            if (code > next) break;
            stack.push_back(first[prev]);
            c = prev;
        }
        while (c >= clear_code) {
            stack.push_back(suffix[c]);
            c = prefix[c];
        }
        stack.push_back(static_cast<uint8_t>(c));
        for (auto it = stack.rbegin(); it != stack.rend() && at < count; ++it) out[at++] = *it;
        if (prev >= 0 && next < 4096) {
            prefix[next] = static_cast<uint16_t>(prev);
            suffix[next] = static_cast<uint8_t>(c);
            first[next] = first[prev];
            ++next;
            if (next == (1 << size) && size < 12) ++size;
        }
        prev = code;
    }
}

bool load_gif(const std::vector<uint8_t>& f, AnimImage& out, size_t max_bytes) {
    if (f.size() < 13) return false;
    int cw = le16(&f[6]), ch = le16(&f[8]), loops = 1;  // (no loop block: played once)
    size_t pos = 13;
    std::vector<uint8_t> global;
    if (f[10] & 0x80) {
        size_t n = 3u << ((f[10] & 7) + 1);
        if (n > f.size() - pos) return false;
        global.assign(&f[pos], &f[pos] + n);
        pos += n;
    }
    struct Raw {
        std::vector<uint8_t> px;
        int w = 0, h = 0, x = 0, y = 0, disposal = 0, delay = 0;
    };
    std::vector<Raw> raws;
    int disposal = 0, delay = 0, transparent = -1;  // (the graphic control block before the next image)
    size_t bytes = 0;
    while (pos < f.size()) {
        uint8_t kind = f[pos++];
        if (kind == 0x3B) break;
        if (kind == 0x21) {
            if (pos >= f.size()) return false;
            uint8_t label = f[pos++];
            std::vector<uint8_t> body;
            if (!sub_blocks(f, pos, &body)) return false;
            if (label == 0xF9 && body.size() >= 4) {
                disposal = (body[0] >> 2) & 7;
                delay = le16(&body[1]) * 10;
                transparent = body[0] & 1 ? body[3] : -1;
            } else if (label == 0xFF && body.size() >= 14 &&
                       (!std::memcmp(body.data(), "NETSCAPE2.0", 11) || !std::memcmp(body.data(), "ANIMEXTS1.0", 11)) &&
                       body[11] == 1) {
                int count = body[12] | (body[13] << 8);
                loops = count == 0 ? 0 : count + 1;  // (NETSCAPE n: n plays more, as browsers)
            }
            continue;
        }
        if (kind != 0x2C || 9 > f.size() - pos) return false;
        Raw r;
        r.x = le16(&f[pos]);
        r.y = le16(&f[pos + 2]);
        r.w = le16(&f[pos + 4]);
        r.h = le16(&f[pos + 6]);
        uint8_t flags = f[pos + 8];
        pos += 9;
        std::vector<uint8_t> local;
        if (flags & 0x80) {
            size_t n = 3u << ((flags & 7) + 1);
            if (n > f.size() - pos) return false;
            local.assign(&f[pos], &f[pos] + n);
            pos += n;
        }
        if (pos >= f.size()) return false;
        int min_size = f[pos++];
        std::vector<uint8_t> data;
        if (!sub_blocks(f, pos, &data)) return false;
        if (!r.w || !r.h || r.w > 8000 || r.h > 8000) return false;
        bytes += static_cast<size_t>(r.w) * r.h * 4;
        if (bytes > max_bytes) return false;
        const std::vector<uint8_t>& pal = local.empty() ? global : local;
        std::vector<uint8_t> idx;
        lzw(data, min_size, static_cast<size_t>(r.w) * r.h, idx);
        std::vector<int> rows(r.h);  // (the row each line of the data is: interlaced in four passes)
        if (flags & 0x40) {
            static const int start[4] = {0, 4, 2, 1}, step[4] = {8, 8, 4, 2};
            int k = 0;
            for (int pass = 0; pass < 4; ++pass)
                for (int y = start[pass]; y < r.h; y += step[pass]) rows[k++] = y;
        } else {
            for (int y = 0; y < r.h; ++y) rows[y] = y;
        }
        r.px.assign(static_cast<size_t>(r.w) * r.h * 4, 0);
        for (int line = 0; line < r.h; ++line)
            for (int c = 0; c < r.w; ++c) {
                int i = idx[static_cast<size_t>(line) * r.w + c];
                if (i == transparent || static_cast<size_t>(i) * 3 + 2 >= pal.size()) continue;
                uint8_t* d = &r.px[(static_cast<size_t>(rows[line]) * r.w + c) * 4];
                d[0] = pal[i * 3 + 2];
                d[1] = pal[i * 3 + 1];
                d[2] = pal[i * 3];
                d[3] = 255;
            }
        r.disposal = disposal;
        r.delay = delay;
        raws.push_back(std::move(r));
        disposal = delay = 0;
        transparent = -1;
    }
    size_t n = raws.size();
    if (n < 2) return false;
    if (!cw || !ch) {  // (no screen size: the first frame's)
        cw = raws[0].w + raws[0].x;
        ch = raws[0].h + raws[0].y;
    }
    if (cw <= 0 || ch <= 0 || cw > 8000 || ch > 8000 || static_cast<size_t>(cw) * ch * 4 * n > max_bytes) return false;
    std::vector<uint8_t> canvas(static_cast<size_t>(cw) * ch * 4, 0), saved;
    out = AnimImage{};
    out.w = cw;
    out.h = ch;
    out.loops = loops;
    for (size_t i = 0; i < n; ++i) {
        const Raw& r = raws[i];
        if (i > 0) {  // the previous frame's disposal: to see-through (as browsers, not the background colour), or back
            const Raw& p = raws[i - 1];
            if (p.disposal == 2) clear(canvas, cw, ch, p.x, p.y, p.w, p.h);
            else if (p.disposal == 3 && !saved.empty()) canvas = saved;
        }
        if (r.disposal == 3) saved = canvas;
        put(canvas, cw, ch, r.px, r.w, r.h, r.x, r.y, true);
        out.frames.push_back(canvas);
        out.delays_ms.push_back(played_delay(r.delay));
    }
    return true;
}

// ---- APNG: its own chunks, each frame a PNG of its own for ImageIO ----------------------------------------------
uint32_t be32(const uint8_t* p) { return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]; }
uint16_t be16(const uint8_t* p) { return static_cast<uint16_t>((p[0] << 8) | p[1]); }

uint32_t crc32(const uint8_t* p, size_t n, uint32_t c = 0xffffffffu) {
    // (made once, safely from any thread)
    static const std::array<uint32_t, 256> table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t k = i;
            for (int j = 0; j < 8; ++j) k = k & 1 ? 0xedb88320u ^ (k >> 1) : k >> 1;
            t[i] = k;
        }
        return t;
    }();
    for (size_t i = 0; i < n; ++i) c = table[(c ^ p[i]) & 0xff] ^ (c >> 8);
    return c;
}

void put_be32(std::vector<uint8_t>& v, uint32_t x) {
    for (int s = 24; s >= 0; s -= 8) v.push_back(static_cast<uint8_t>(x >> s));
}

void chunk(std::vector<uint8_t>& png, const char* type, const uint8_t* data, size_t n) {
    put_be32(png, static_cast<uint32_t>(n));
    size_t at = png.size();
    png.insert(png.end(), type, type + 4);
    if (n) png.insert(png.end(), data, data + n);
    put_be32(png, crc32(&png[at], n + 4) ^ 0xffffffffu);
}

// a PNG in memory as 32-bit premultiplied BGRA of its own size (drawn in its own colours: no colour matching, as WIC)
bool decode_png(const std::vector<uint8_t>& png, uint32_t& w, uint32_t& h, std::vector<uint8_t>& out) {
    CFDataRef data = CFDataCreate(nullptr, png.data(), static_cast<CFIndex>(png.size()));
    CGImageSourceRef src = data ? CGImageSourceCreateWithData(data, nullptr) : nullptr;
    CGImageRef im = src ? CGImageSourceCreateImageAtIndex(src, 0, nullptr) : nullptr;
    bool ok = false;
    if (im) {
        w = static_cast<uint32_t>(CGImageGetWidth(im));
        h = static_cast<uint32_t>(CGImageGetHeight(im));
        if (w && h && w <= 8000 && h <= 8000) {
            CGColorSpaceRef own = CGImageGetColorSpace(im);
            CGColorSpaceRef space = own && CGColorSpaceGetModel(own) == kCGColorSpaceModelRGB
                                        ? CGColorSpaceRetain(own)
                                        : CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
            out.assign(static_cast<size_t>(w) * h * 4, 0);
            CGContextRef cg = CGBitmapContextCreate(out.data(), w, h, 8, w * 4, space,
                                                    kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
            if (cg) {
                CGContextSetBlendMode(cg, kCGBlendModeCopy);
                CGContextSetInterpolationQuality(cg, kCGInterpolationNone);
                CGContextDrawImage(cg, CGRectMake(0, 0, w, h), im);
                CGContextRelease(cg);
                ok = true;
            }
            CGColorSpaceRelease(space);
        }
        CGImageRelease(im);
    }
    if (src) CFRelease(src);
    if (data) CFRelease(data);
    return ok;
}

bool load_apng(const std::vector<uint8_t>& file, AnimImage& out, size_t max_bytes) {
    static const uint8_t SIG[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    if (file.size() < 8 || std::memcmp(file.data(), SIG, 8)) return false;
    struct Frame {
        uint32_t w = 0, h = 0, x = 0, y = 0;
        int delay = 0, dispose = 0, blend = 0;
        std::vector<uint8_t> z;  // the zlib data (IDAT's, or fdAT's without their sequence numbers)
    };
    std::vector<uint8_t> ihdr, shared;  // (shared: PLTE and tRNS, as chunks, for every frame's PNG)
    std::vector<Frame> frames;
    bool actl = false, seen_idat = false, frame_open = false;
    uint32_t plays = 0;
    size_t pos = 8;
    while (pos + 12 <= file.size()) {
        uint32_t n = be32(&file[pos]);
        if (n > file.size() - pos - 12) return false;
        const char* type = reinterpret_cast<const char*>(&file[pos + 4]);
        const uint8_t* d = &file[pos + 8];
        if (!std::memcmp(type, "IHDR", 4) && n == 13) {
            ihdr.assign(d, d + 13);
        } else if (!std::memcmp(type, "acTL", 4) && n == 8 && !seen_idat) {
            actl = true;
            plays = be32(d + 4);
        } else if ((!std::memcmp(type, "PLTE", 4) || !std::memcmp(type, "tRNS", 4)) && !seen_idat) {
            shared.insert(shared.end(), &file[pos], &file[pos + 12 + n]);
        } else if (!std::memcmp(type, "fcTL", 4) && n == 26) {
            Frame fr;
            fr.w = be32(d + 4);
            fr.h = be32(d + 8);
            fr.x = be32(d + 12);
            fr.y = be32(d + 16);
            int num = be16(d + 20), den = be16(d + 22);
            fr.delay = played_delay(num * 1000LL / (den ? den : 100));
            fr.dispose = d[24];
            fr.blend = d[25];
            frames.push_back(std::move(fr));
            frame_open = true;
        } else if (!std::memcmp(type, "IDAT", 4)) {
            seen_idat = true;
            if (frame_open && frames.size() == 1) frames.back().z.insert(frames.back().z.end(), d, d + n);
        } else if (!std::memcmp(type, "fdAT", 4) && n >= 4 && frame_open && !frames.empty()) {
            frames.back().z.insert(frames.back().z.end(), d + 4, d + n);
        } else if (!std::memcmp(type, "IEND", 4)) {
            break;
        }
        pos += 12 + n;
    }
    if (!actl || ihdr.size() != 13 || frames.size() < 2) return false;
    int cw = static_cast<int>(be32(&ihdr[0])), ch = static_cast<int>(be32(&ihdr[4]));
    if (cw <= 0 || ch <= 0 || cw > 8000 || ch > 8000 || static_cast<size_t>(cw) * ch * 4 * frames.size() > max_bytes)
        return false;
    std::vector<uint8_t> canvas(static_cast<size_t>(cw) * ch * 4, 0), saved;
    out = AnimImage{};
    out.w = cw;
    out.h = ch;
    out.loops = static_cast<int>(std::min<uint32_t>(plays, 100000));
    for (size_t i = 0; i < frames.size(); ++i) {
        Frame& fr = frames[i];
        if (fr.z.empty() || !fr.w || !fr.h || fr.x + fr.w > static_cast<uint32_t>(cw) || fr.y + fr.h > static_cast<uint32_t>(ch))
            return false;
        std::vector<uint8_t> png(SIG, SIG + 8), head = ihdr;
        for (int k = 0; k < 4; ++k) {
            head[k] = static_cast<uint8_t>(fr.w >> (24 - 8 * k));
            head[4 + k] = static_cast<uint8_t>(fr.h >> (24 - 8 * k));
        }
        chunk(png, "IHDR", head.data(), head.size());
        png.insert(png.end(), shared.begin(), shared.end());
        chunk(png, "IDAT", fr.z.data(), fr.z.size());
        chunk(png, "IEND", nullptr, 0);
        std::vector<uint8_t> px;
        uint32_t w = 0, h = 0;
        if (!decode_png(png, w, h, px) || w != fr.w || h != fr.h) return false;
        int dispose = fr.dispose == 2 && i == 0 ? 1 : fr.dispose;  // (the first frame's "previous" is "background")
        if (dispose == 2) saved = canvas;
        put(canvas, cw, ch, px, static_cast<int>(w), static_cast<int>(h), static_cast<int>(fr.x), static_cast<int>(fr.y),
            fr.blend == 1);
        out.frames.push_back(canvas);
        out.delays_ms.push_back(fr.delay);
        if (dispose == 1) clear(canvas, cw, ch, static_cast<int>(fr.x), static_cast<int>(fr.y), static_cast<int>(w),
                                static_cast<int>(h));
        else if (dispose == 2) canvas = saved;
        std::vector<uint8_t>().swap(fr.z);
    }
    return true;
}

}  // namespace

bool load_anim(const std::wstring& path, AnimImage& out, size_t max_bytes) {
    std::vector<uint8_t> file;
    if (!read_all(path, file) || file.size() < 8) return false;
    if (!std::memcmp(file.data(), "GIF87a", 6) || !std::memcmp(file.data(), "GIF89a", 6))
        return load_gif(file, out, max_bytes);
    return load_apng(file, out, max_bytes);
}

int frame_at(const std::vector<int>& delays_ms, int loops, long long elapsed_ms, long long* next_ms) {
    long long total = 0;
    for (int d : delays_ms) total += std::max(d, 1);
    int n = static_cast<int>(delays_ms.size());
    if (next_ms) *next_ms = -1;
    if (n == 0 || total <= 0) return 0;
    if (elapsed_ms < 0) elapsed_ms = 0;
    long long cycle = elapsed_ms / total;
    if (loops > 0 && cycle >= loops) return n - 1;
    long long t = elapsed_ms % total, at = 0;
    for (int k = 0; k < n; ++k) {
        at += std::max(delays_ms[k], 1);
        if (t < at) {
            bool last = loops > 0 && cycle == loops - 1 && k == n - 1;
            if (next_ms && !last) *next_ms = cycle * total + at;
            return k;
        }
    }
    return n - 1;
}

}  // namespace sz
