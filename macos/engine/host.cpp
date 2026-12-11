// See host.h. handle(), state() and cfg_json() follow upstream's cpp/server/engine_main.cpp line by line: a
// change there (make sync lists it under "to port by hand") is made here the same way.
#include "host.h"

#include <sys/stat.h>

#include <algorithm>
#include <optional>

#include "lm_pool.h"
#include "symbols.h"

namespace sz {

std::wstring wide_path(const std::string& utf8) {
    ustr u = from_utf8(utf8);
    return std::wstring(u.begin(), u.end());
}

namespace {

std::optional<char32_t> one_char(const Json* v) {
    if (!v || !v->is_string()) return std::nullopt;
    ustr u = from_utf8(v->as_string());
    if (u.size() != 1) return std::nullopt;
    return u[0];
}

std::string with_slash(std::string dir) {
    if (dir.empty() || dir.back() != '/') dir += '/';
    return dir;
}

}  // namespace

EngineHost::EngineHost(const std::string& data_dir, const std::string& user_dir)
    : data_dir_(data_dir), user_dir_(with_slash(user_dir)), res_(Resources::load(wide_path(data_dir))) {
    mkdir(user_dir_.c_str(), 0755);  // (the engine makes the folder itself on its first save too)
    user_ = std::make_unique<UserModel>(wide_path(user_dir_ + "user.json"));
    config_ = std::make_unique<Config>(wide_path(user_dir_ + "config.json"));
    ja_.dir = wide_path(data_dir);  // (read when Japanese is first typed)
    // (a key with a large batch for the model: a few threads, #59 - engine_main's wWinMain; the input method is one
    // process here, as the engine program is there)
    lmq::set_threads(lmq::default_threads());
    ok_ = res_.lexicon && res_.lexicon->ok();
    if (ok_ && config_->flag("long_sentence")) res_.lm->get();  // (now, not on the first key typed)
}

std::unique_ptr<EngineHost::Session> EngineHost::open() {
    std::lock_guard<std::mutex> guard(lock_);
    auto s = std::make_unique<Session>();
    s->c = std::make_unique<Composer>(*res_.table, *res_.lexicon, res_.english, *user_, res_.bigram.get(), *config_,
                                      res_.lm.get());
    s->config_gen = config_gen_;
    return s;
}

void EngineHost::close(Session& s) {
    std::lock_guard<std::mutex> guard(lock_);
    s.c.reset();
}

Json EngineHost::cfg_json(const Config& c) const {
    // what the IME needs to know of the settings; 自訂外觀 (#22) with the folder its photos are in. (Not
    // engine_main's game_keys: macOS has no game detection.)
    Json o = Json::object();
    for (const char* k : {"shift_toggle", "start_mode", "lookup", "space", "full_width", "ctrl_full_punct",
                          "cand_font", "cand_font_size", "theme", "appearance", "simplified", "simplified_hotkey",
                          "simplified_key", "symbols_stay_open",
                          // 日文 (#36): whether it is on, its keys
                          "ja_enabled", "ja_switch_key", "ja_hira_key", "ja_kata_key", "ja_auto_key", "ja_fkeys",
                          "ja_space_convert"})  // (the layout comes in cand_per_line, cand_labels)
        if (auto* v = c.values().get(k)) o[k] = *v;
    o["appearance_dir"] = Json(user_dir_ + "appearance");
    return o;
}

Json EngineHost::state(Session& s, bool handled) {
    Composer& c = *s.c;
    Json o = Json::object();
    o["handled"] = Json(handled);
    o["commit"] = Json(to_utf8(c.commit));
    o["composition"] = Json(to_utf8(c.composition));
    o["cursor"] = Json(c.cursor);
    auto [page, index] = c.page_candidates();
    Json cands = Json::array();
    for (auto& p : page) cands.push(Json(to_utf8(p)));
    o["candidates"] = cands;
    o["cand_index"] = Json(index);
    int size = c.page_size();
    o["cand_page"] = Json(c.cand_index / size);
    o["cand_pages"] = Json(static_cast<int>((c.candidates.size() + size - 1) / size));
    // the list's keys (a page's labels) and how many side by side: 1 a column, a page a row, else a grid (#23)
    o["cand_labels"] = Json(c.cand_labels());
    o["cand_per_line"] = Json(c.per_line());
    // → spread the list out: the columns shown (from column cand_first), the selection among them
    o["cand_expanded"] = Json(c.cand_expanded);
    if (c.cand_expanded) {
        auto [grid, at] = c.grid_candidates();
        Json shown = Json::array();
        for (auto& p : grid) shown.push(Json(to_utf8(p)));
        o["cand_grid"] = shown;
        o["cand_grid_index"] = Json(at);
        o["cand_first"] = Json(c.cand_first);
    }
    // Tab hint: just the next character (or the rest of the word) right after the text
    bool hint = !c.suggestions.empty() && !c.composition.empty() && c.candidates.empty();
    o["hint"] = Json(hint ? to_utf8(c.suggestions[0]) : std::string());
    // 英文字母＋注音提示: the unfinished syllable as zhuyin, in a box under its keys (from character tip_at)
    auto [tip, tip_at] = c.zhuyin_tip();
    o["zhuyin_tip"] = Json(to_utf8(tip));
    o["zhuyin_tip_at"] = Json(tip_at);
    Json repl = Json::array();  // the replacement bar above the text
    for (auto& r : c.replacements) repl.push(Json(to_utf8(r)));
    o["replacements"] = repl;
    o["repl_index"] = Json(c.repl_index);
    // the page shown in symbol_tab; symbol_page as well, never above 2 (engine_main: for a Windows DLL of before an
    // update - here the front end is always this version's, it reads symbol_tab)
    int tab = c.symbol_page ? std::min(*c.symbol_page, c.user.symbols.count() - 1) : -1;
    o["symbol_page"] = Json(tab < 0 ? -1 : std::min(tab, 2));
    o["symbol_tab"] = Json(tab);
    o["symbol_cursor"] = Json(c.symbol_cursor);
    // 符號鍵盤自訂 (#69): while it is up, the pages shown and the open page's 47 symbols - the front end keeps no table
    if (c.symbol_page) {
        Json names = Json::array();
        for (auto& n : c.user.symbols.names()) names.push(Json(n));
        o["symbol_names"] = names;
        Json keys = Json::array();
        // (tab: in range - another session's composer may have read a shorter table since this one's last key, #125)
        for (size_t i = 0; i < sz::symbols::KEYS.size(); ++i)
            keys.push(Json(to_utf8(c.user.symbols.symbol(tab, static_cast<int>(i)))));
        o["symbol_keys"] = keys;
    }
    // 快速填入 while open (#21): what was typed, the items of the shortcuts starting so, the highlighted one
    if (auto f = c.fill_shown()) {
        Json fill = Json::object();
        fill["typed"] = Json(f->typed);
        Json items = Json::array();
        for (auto& [text, shortcut] : f->items) {
            Json row = Json::array();
            row.push(Json(to_utf8(text)));
            row.push(Json(to_utf8(shortcut)));
            items.push(row);
        }
        fill["items"] = items;
        fill["index"] = Json(f->index);
        o["fill"] = fill;
    }
    o["can_undo"] = Json(c.can_undo());
    if (c.japanese()) o["kana_lock"] = Json(c.ja_lock());  // (中日混打, #36: the menu's kana lock, 中ア)
    // the settings the IME needs: on a session's first reply and when config.json changed, not on every key
    if (s.cfg_sent != cfg_gen_) {
        o["cfg"] = cfg_json(c.config);
        s.cfg_sent = cfg_gen_;
    }
    return o;
}

Json EngineHost::handle(Session& s, const Json& req) {
    try {
        s.ja_off = false;
        Json o = handle_now(s, req);
        if (s.ja_off && o.is_object()) o["ja_off"] = Json(true);  // (中日混打 not possible, #171)
        return o;
    } catch (...) {  // never take the input method down for one bad request (engine_main serve())
        Json o = Json::object();
        o["error"] = Json("internal");
        return o;
    }
}

Json EngineHost::handle_now(Session& s, const Json& req) {
    std::lock_guard<std::mutex> guard(lock_);
    if (config_->reload_if_changed()) {
        ++config_gen_;
        ++cfg_gen_;
    }
    Composer& c = *s.c;
    if (s.config_gen != config_gen_) {
        s.config_gen = config_gen_;
        c.settings_changed();
    }
    if (JaSession::is_japanese(req)) {  // 日文 (#36): a key on the Japanese side, a kana lock, switching away
        // (the kana lock holds on 中日混打's Japanese too, the Chinese composer's; switching away sets it back)
        const Json* opj = req.get("op");
        std::string jop = opj && opj->is_string() ? opj->as_string() : "";
        const Json* keep = req.get("keep_lock");
        if (jop == "ja_kana") {
            const Json* lock = req.get("lock");
            c.set_ja_lock(lock && lock->is_string() ? lock->as_string() : "auto");
        } else if (jop == "ja_flush" && !(keep && keep->is_bool() && keep->as_bool())) {
            c.set_ja_lock("auto");  // (switching to Chinese; Shift between 中日混打 and 純日文 keeps it)
        }
        Json o = s.ja.handle(req, ja_, *config_, &user_->ja_phrases, user_.get());
        const Json* jm = req.get("ja_mixed");
        if (jop == "ja_kana" && jm && jm->is_bool() && jm->as_bool()) {
            // (asked in 中日混打: what is typed is the Chinese composer's - its state, not 純日文's empty one; the mode
            // set first: a lock right after Ctrl+F2, nothing typed yet, still says kana_lock - findings #170)
            auto m = JaSession::mixed(req, ja_, *config_);
            c.set_japanese(m.on ? ja_.mixed.get() : nullptr);
            o = state(s, true);
            if (m.ja_off) o["ja_off"] = Json(true);
            c.commit.clear();
            return o;
        }
        if (s.cfg_sent != cfg_gen_) {
            o["cfg"] = cfg_json(c.config);
            s.cfg_sent = cfg_gen_;
        }
        return o;
    }
    // 中日混打 (#36): the IME says on every request to the Chinese composer whether it is in that mode ("ja_mixed"); the
    // composer reads its letters as romaji then (only with 日文輸入 on and the Japanese data there)
    if (const Json* jm = req.get("ja_mixed"); jm && jm->is_bool()) {
        auto m = JaSession::mixed(req, ja_, *config_);
        c.set_japanese(m.on ? ja_.mixed.get() : nullptr);
        s.ja_off = m.ja_off;  // (the reply says so: the IME goes back to Chinese - findings #171)
    }
    const Json* opv = req.get("op");
    std::string op = opv && opv->is_string() ? opv->as_string() : "";
    auto text = [&](const char* k) -> std::string {
        auto* v = req.get(k);
        return v && v->is_string() ? v->as_string() : std::string();
    };
    auto flag = [&](const char* k) {
        auto* v = req.get(k);
        return v && v->is_bool() && v->as_bool();
    };
    bool handled = true;
    {
        if (op == "key") {
            handled = c.key(one_char(req.get("ch")), text("special"), flag("caps"));
        } else if (op == "ctrl_punct") {
            // Ctrl + a punctuation key (the setting ctrl_full_punct): its full-width mark
            if (auto ch = one_char(req.get("ch"))) handled = c.type_full_punct(*ch);
        } else if (op == "paste") {
            // Ctrl+V while typing (#107): the clipboard's text the input method read - at the caret, or sent with what is
            // before the caret (several lines, or more than 500 characters)
            handled = c.paste(from_utf8(text("text")));
        } else if (op == "pick_fill") {
            // clicked in 快速填入: that one
            auto* v = req.get("index");
            if (v && v->is_number()) c.pick_fill(static_cast<int>(v->as_number()));
            handled = true;
        } else if (op == "pick_at") {
            // clicked in the spread-out list: that one, as Enter would take it
            auto* v = req.get("index");
            int i = v && v->is_number() ? static_cast<int>(v->as_number()) : -1;
            if (i >= 0 && i < static_cast<int>(c.candidates.size())) {
                c.cand_index = i;
                handled = c.key(std::nullopt, "ENTER");
            }
        } else if (op == "fold") {
            // the ← at the top of the spread-out list: back to the list
            c.cand_expanded = false;
            c.cand_first = 0;
        } else if (op == "literal") {
            if (auto ch = one_char(req.get("ch"))) c.type_literal(*ch);
        } else if (op == "undo") {
            ustr deleted = c.undo_commit();
            Json o = state(s, !deleted.empty());
            o["deleted"] = Json(to_utf8(deleted));
            return o;
        } else if (op == "reset") {
            c.reset();
            s.ja.reset();  // (日文 #36: the Japanese side's too)
        } else if (op == "context_lost") {  // 接續前文選字 (#37): what is before the caret is not what was sent
            c.context_lost();
            s.ja.context_lost();  // (純日文's context too - findings #177)
        } else if (op == "forget_undo") {
            c.forget_undo();
        } else if (op == "close_symbols") {  // (the symbol keyboard, or 快速填入 opened from it)
            c.close_symbols();
            c.close_fill();
        } else if (op == "simplified") {  // 簡體輸出's key (#32)
            c.toggle_simplified();
            ++cfg_gen_;  // (saved by the engine, as full_width)
        } else if (op == "full_width") {
            c.toggle_full_width();
            ++cfg_gen_;  // (saved by the engine: config_gen does not see it)
        } else if (op == "flush") {
            // first key after switching to English with text still being typed: send that text, plus the
            // character of this key (a box still open - 快速填入, the candidates, the spread-out grid, the replacement
            // bar - closed first, nothing picked, or the Enter below would pick in it and send nothing, #68)
            c.close_boxes();
            ustr out;
            if (!flag("esc")) {
                c.key(std::nullopt, "ENTER");
                out = c.commit;
                if (auto ch = one_char(req.get("ch")))
                    out += c.config.flag("full_width") ? to_full_width(ustr(1, *ch)) : ustr(1, *ch);
            }
            ustr context = c.lm_context(), units = c.lm_units();  // (what was just sent stays before the caret: #37)
            c.reset();
            c.keep_context(context, units);
            c.commit = out;
        }
    }
    Json o = state(s, handled);
    c.commit.clear();  // sent once
    return o;
}

void EngineHost::warm(Session& s) {
    std::lock_guard<std::mutex> guard(lock_);
    try {
        if (s.c) s.c->after_reply();  // (#80: what a send learned written, then warm)
    } catch (...) {
    }
}

Json EngineHost::setting(const std::string& key) {
    std::lock_guard<std::mutex> guard(lock_);
    config_->reload_if_changed();
    return config_->get(key);
}

void EngineHost::save_setting(const std::string& key, Json value) {
    std::lock_guard<std::mutex> guard(lock_);
    config_->reload_if_changed();
    config_->save(key, std::move(value));
    ++config_gen_;  // (every session's Composer takes it: settings_changed at its next request)
    ++cfg_gen_;
}

bool EngineHost::has_tier(const std::string& tier) const {
    if (tier == "light") return true;
    struct stat st;
    std::string file = data_dir_ + (tier == "plus" ? "/lm_plus.bin" : tier == "max" ? "/lm_max.bin" : "/none");
    return stat(file.c_str(), &st) == 0;
}

}  // namespace sz
