// #36: drives sz::JaSession (cpp/engine/ja_session.cpp, what the engine process answers Japanese requests with)
// without the pipe, for tests/test_ja_session.py.
//   sz_jasession <data dir> < request lines
// Each UTF-8 line is one JSON request as the IME sends it ({"op": "key", "ch": "k", "ja": true}, {"op": "ja_kana",
// "lock": "kata"}, {"op": "ja_flush"}), {"set": {"ja_enabled": false, ...}} to change a setting in memory, or
// {"mixed": <a Chinese request>} for its 中日混打 flag (JaSession::mixed: {"mixed": {"on": ..., "ja_off": ...}}).
// Each request gives one line: {"reply": <the reply>, "loaded": <the Japanese data read yet>}.
// Settings start at their defaults (日文輸入 off).
#include <cstdio>
#include <iostream>
#include <string>
#include <vector>

#include "config.h"
#include "ja_session.h"
#include "json.h"
#include "util.h"

static int wmain(int argc, wchar_t** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: sz_jasession <data dir> < request lines\n");
        return 2;
    }
    sz::Config config;
    sz::JaData data;
    data.dir = argv[1];
    sz::JaSession session;
    std::ios::sync_with_stdio(false);
    std::string line;
    while (std::getline(std::cin, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
        if (line.empty()) continue;
        bool ok = false;
        sz::Json req = sz::Json::parse(line, &ok);
        sz::Json out = sz::Json::object();
        if (!ok) {
            out["error"] = sz::Json("not JSON");
        } else if (const sz::Json* set = req.get("set")) {
            for (auto& [k, v] : set->members()) config.set(k, v);
            out["set"] = sz::Json(true);
        } else if (req.get("context_lost")) {  // ({"context_lost": true}: the engine's op context_lost, #37)
            session.context_lost();
            out["context_lost"] = sz::Json(true);
        } else if (const sz::Json* m = req.get("mixed")) {  // ({"mixed": <a Chinese request>}: its 中日混打 flag)
            auto r = sz::JaSession::mixed(*m, data, config);
            sz::Json o = sz::Json::object();
            o["on"] = sz::Json(r.on);
            o["ja_off"] = sz::Json(r.ja_off);
            out["mixed"] = o;
        } else if (!sz::JaSession::is_japanese(req)) {
            out["not_japanese"] = sz::Json(true);
        } else {
            out["reply"] = session.handle(req, data, config);
        }
        out["loaded"] = sz::Json(data.tried && data.dict != nullptr);
        std::string s = out.dump() + "\n";
        std::fwrite(s.data(), 1, s.size(), stdout);
        std::fflush(stdout);
    }
    return 0;
}

// (macOS: main's arguments are UTF-8; wmain takes them as the engine's wide strings, UTF-16 units)
int main(int argc, char** argv) {
    std::vector<std::wstring> wide;
    for (int i = 0; i < argc; ++i) {
        std::wstring w;
        for (char32_t c : sz::from_utf8(argv[i])) {
            if (c >= 0x10000) {
                c -= 0x10000;
                w += static_cast<wchar_t>(0xD800 + (c >> 10));
                w += static_cast<wchar_t>(0xDC00 + (c & 0x3FF));
            } else {
                w += static_cast<wchar_t>(c);
            }
        }
        wide.push_back(w);
    }
    std::vector<wchar_t*> args;
    for (auto& w : wide) args.push_back(w.data());
    args.push_back(nullptr);
    return wmain(argc, args.data());
}
