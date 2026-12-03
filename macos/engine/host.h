// The engine behind the input method on macOS: what DualityIMEEngine.exe is on Windows (upstream's
// cpp/server/engine_main.cpp), inside the input method's own process.
//
// On Windows every app loads the input method's DLL and talks to one engine process per user through a
// named pipe. On macOS the input method is one process for all apps (InputMethodKit), so the engine lives
// there: the dictionary, the learned picks (user.json) and the settings are loaded once and shared, and each
// text field the input method serves has its own Session (its own Composer), as each pipe connection has.
// The requests and replies are engine_main.cpp's own, as JSON, so the front end (macos/ime/frontend.cpp)
// stays a port of the Windows one (cpp/tip/text_service.cpp).
#pragma once
#include <memory>
#include <mutex>
#include <string>

#include "composer.h"
#include "ja_session.h"
#include "json.h"

namespace sz {

class EngineHost {
public:
    struct Session {
        std::unique_ptr<Composer> c;
        JaSession ja;  // 日文 (#36): the Japanese side, its composer made on the first Japanese key
        unsigned config_gen = 0;
        unsigned cfg_sent = ~0u;  // the cfg_gen whose cfg this session got (sent again only when it changes)
        bool ja_off = false;      // 中日混打 asked for but not possible (no data): the reply says so (findings #171)
    };

    // data_dir: lexicon.txt, bigram.bin, lm*.bin, opencc/...; user_dir: user.json, config.json, keys.json...
    EngineHost(const std::string& data_dir, const std::string& user_dir);
    bool ok() const { return ok_; }  // the dictionary loaded

    std::unique_ptr<Session> open();
    void close(Session& s);  // its Composer goes (under the lock: a warm-up of another thread may hold the Session)
    // one request, engine_main.cpp's handle(): {"op": "key", "ch": "a", "special": "", "caps": false} ...;
    // the reply is the composition's state (and "cfg", the settings the front end needs, when they changed)
    Json handle(Session& s, const Json& request);
    // after a reply, before the next key: what the next sentence reads, read now (#41; engine_main's serve())
    void warm(Session& s);

    // the settings as the input menu shows and changes them: saved into config.json, every session takes
    // them at its next request (as a change of config.json made by the settings app would be)
    Json setting(const std::string& key);
    void save_setting(const std::string& key, Json value);
    // the 選字模型 tiers there are files for (light always): "light", "plus", "max"
    bool has_tier(const std::string& tier) const;
    const std::string& user_dir() const { return user_dir_; }
    const std::string& data_dir() const { return data_dir_; }

private:
    Json handle_now(Session& s, const Json& request);
    Json state(Session& s, bool handled);
    Json cfg_json(const Config& c) const;

    std::string data_dir_, user_dir_;
    Resources res_;
    std::unique_ptr<UserModel> user_;
    std::unique_ptr<Config> config_;
    JaData ja_;  // 日文 (#36): read the first time a session types Japanese
    std::mutex lock_;  // one request at a time touches the engine
    unsigned config_gen_ = 0;  // bumped when config.json changed
    unsigned cfg_gen_ = 0;     // bumped when the settings the front end needs change (cfg sent again)
    bool ok_ = false;
};

// UTF-8 <-> a std::wstring path of the engine's (wchar_t is UTF-32 on macOS)
std::wstring wide_path(const std::string& utf8);

}  // namespace sz
