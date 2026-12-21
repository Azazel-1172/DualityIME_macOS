// The engine's files on macOS: what json.cpp does on Windows (read_file, write_file_atomic, file_mtime), and the
// C runtime functions the converted engine calls (platform.h).
#include <mach/mach.h>
#include <sys/stat.h>

#include <cerrno>
#include <cstdio>
#include <cwctype>
#include <string>

#include "json.h"

namespace sz {

std::string native_path(const std::wstring& path) {
    std::string out;
    out.reserve(path.size());
    for (size_t i = 0; i < path.size(); ++i) {
        char32_t c = static_cast<char32_t>(path[i]);
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < path.size()) {
            char32_t low = static_cast<char32_t>(path[i + 1]);
            if (low >= 0xDC00 && low < 0xE000) {
                c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00);
                ++i;
            }
        }
        if (c < 0x80) {
            out.push_back(static_cast<char>(c));
        } else if (c < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (c >> 6)));
            out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
        } else if (c < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (c >> 12)));
            out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (c >> 18)));
            out.push_back(static_cast<char>(0x80 | ((c >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
        }
    }
    return out;
}

bool read_file(const std::wstring& path, std::string& out) {
    std::FILE* f = std::fopen(native_path(path).c_str(), "rb");
    if (!f) return false;
    out.clear();
    char buf[65536];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
    std::fclose(f);
    return true;
}

bool write_file_atomic(const std::wstring& path, const std::string& data) {
    // the folder may not exist yet (first run): made, like os.makedirs; then a .tmp renamed over the file, like
    // os.replace (rename(2) replaces it at once: a reader sees the old file or the new one)
    std::string p = native_path(path);
    for (size_t slash = p.find('/', 1); slash != std::string::npos; slash = p.find('/', slash + 1))
        mkdir(p.substr(0, slash).c_str(), 0755);  // (EEXIST for the ones there already)
    std::string tmp = p + ".tmp";
    std::FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) return false;
    bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
    ok = std::fclose(f) == 0 && ok;
    if (!ok) {
        std::remove(tmp.c_str());
        return false;
    }
    return std::rename(tmp.c_str(), p.c_str()) == 0;
}

bool file_mtime(const std::wstring& path, long long& out) {
    struct stat st;
    if (stat(native_path(path).c_str(), &st) != 0) return false;
    // (nanoseconds: two saves within a second still differ, as Windows' 100 ns file times do)
    out = static_cast<long long>(st.st_mtimespec.tv_sec) * 1000000000LL + st.st_mtimespec.tv_nsec;
    return true;
}

}  // namespace sz

std::FILE* sz_fopen(const wchar_t* path, const wchar_t* mode) {
    std::string m;
    for (const wchar_t* c = mode; *c; ++c) m.push_back(static_cast<char>(*c));  // ("rb", "wb": ASCII)
    return std::fopen(sz::native_path(path).c_str(), m.c_str());
}

int sz_wremove(const wchar_t* path) { return std::remove(sz::native_path(path).c_str()); }

int sz_wrename(const wchar_t* from, const wchar_t* to) {
    return std::rename(sz::native_path(from).c_str(), sz::native_path(to).c_str());
}

int sz_wcsicmp(const wchar_t* a, const wchar_t* b) {
    for (;; ++a, ++b) {
        wint_t x = std::towlower(static_cast<wint_t>(*a)), y = std::towlower(static_cast<wint_t>(*b));
        if (x != y || !x) return static_cast<int>(x) - static_cast<int>(y);
    }
}

void sz_print_memory(const char* when) {
    mach_task_basic_info_data_t info{};
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info), &count);
    std::printf("memory %s: resident %.1f MB, peak resident %.1f MB\n", when, info.resident_size / 1048576.0,
                info.resident_size_max / 1048576.0);
}
