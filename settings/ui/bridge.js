// Talking to settings.exe: api("op", {args}) -> Promise of the result (see Settings.cs, Backend.Handle).
// Opened in a plain browser (to look at the page while working on it), a stand-in answers instead.
"use strict";

const api = (() => {
  const webview = window.chrome && window.chrome.webview;
  if (webview) {
    let next = 1;
    const waiting = new Map();
    webview.addEventListener("message", (e) => {
      const m = e.data;
      const w = waiting.get(m.id);
      if (!w) return;
      waiting.delete(m.id);
      if (m.ok) w.resolve(m.result); else w.reject(new Error(m.error || "error"));
    });
    return (op, args) => new Promise((resolve, reject) => {
      const id = next++;
      waiting.set(id, { resolve, reject });
      webview.postMessage({ id, op, args: args || {} });
    });
  }

  // ---- stand-in (browser preview only) ----
  const config = {
    autocorrect: false, long_sentence: true, lm_context: true, lm_model: "light", lm_context_len_plus: 64, lm_context_len_max: 64, punctuation: "half", space: "half", punct_follow: false, punct_after_zh: "full", punct_after_en: "half", punct_after_ja: "full", full_width: false, ctrl_full_punct: true, symbols_stay_open: false,
    preview: "keys_hint", shift_toggle: true, start_mode: "mixed", completion: true, remember_words: true,
    forget_words: 0, forget_emails: 0, forget_list: [], lookup: true, lookup_size: "small", game_keys: true,
    cand_font: "Microsoft JhengHei UI", cand_font_size: 18, cand_per_row: 1,
    cand_layout: "", cand_keys: "123456789", cand_columns: 0, appearance: {},
    simplified: false, simplified_hotkey: false, simplified_key: "Ctrl+F1",
    // (#36 design: 日文 off as it comes; a key straight to each mode and to each kana choice)
    ja_enabled: false, ja_switch_key: "Ctrl+F2", ja_hira_key: "Ctrl+F6", ja_kata_key: "Ctrl+F7",
    ja_auto_key: "Ctrl+F8", ja_fkeys: true, ja_space_convert: false, ja_predict: true, ja_lm: true, ja_lm_context: true
  };
  let jaWords = [["優衣", "ゆい"], ["推し", "おし"]];  // (日文自訂詞彙 samples, #36 plan 7)
  const dict = { words: [["華碩", "ㄏㄨㄚˊ ㄕㄨㄛˋ"]], shortcuts: [["addr", "台北市信義區…"]] };
  const images = {};  // 自訂外觀's photos: file -> data: URL
  // (the samples a new install starts with, #33: Settings.cs QuickFillSamples)
  let quickFill = [["sample@example.com", "email"], ["王小明", "name1"], ["John", "name2"], ["Xiaoming Wang", "name3"],
    ["0912345678", "phone"], ["A123456789", "id"], ["西元_年_月_日", "birth"], ["_市_區_路_巷_號_樓", "addr"],
    ["感謝您的幫忙", "tks"], ["(*'∀')~♥", "em1"], ["( ˙ 3 ˙ )", "em2"], ["(\"∀\")", "em3"], ["∑( ° Δ °)", "em4"]];
  // 記憶清單 (#65): rows as settings.exe's memory op gives them (Settings.cs MemoryList), shown as stored (注音, 大陸用詞
  // in 繁體); 已記憶項目 counts them, a 刪除 or 全部清除 takes them away. (A run of made-up English words past the 300
  // drawn at once, so the cut line shows.)
  const day = (m, d) => Math.floor(Date.UTC(2026, m - 1, d) / 86400000);
  const mem = (kind, key, value, shown, reading, count, used, note) =>
    ({ kind, key, value, shown, reading, count, day: used ? day(...used) : null, note });
  const memory = {
    picks: [mem("pick", "ㄊㄚ", "她", "她", "ㄊㄚ", 5, [11, 24], ""), mem("pick", "ㄒㄧㄝˇ", "寫", "寫", "ㄒㄧㄝˇ", 1, [11, 24], ""),
      mem("pick", "ㄋㄚˋ", "那", "那", "ㄋㄚˋ", 4, [11, 23], ""), mem("pick", "ㄋㄧˇ", "妳", "妳", "ㄋㄧˇ", 3, [11, 22], ""),
      mem("pick", "ㄌㄧㄠˇ-ㄐㄧㄝˇ", "瞭解", "瞭解", "ㄌㄧㄠˇ ㄐㄧㄝˇ", 3, [11, 21], ""),
      mem("pick", "ㄧㄠˋ-ㄕ˙", "鑰匙", "鑰匙", "ㄧㄠˋ ㄕ˙", 2, [11, 20], ""), mem("pick", "ㄕˋ-ㄕˊ", "適時", "適時", "ㄕˋ ㄕˊ", 1, [11, 18], ""),
      mem("pick", "ㄓㄜˊ", "哲", "哲", "ㄓㄜˊ", 2, [11, 15], "")],
    words: [mem("word", "accelerate", "", "accelerate", "", 3, [11, 24], ""), mem("word", "refactor", "", "refactor", "", 5, [11, 23], ""),
      mem("word", "Kubernetes", "", "Kubernetes", "", 2, [11, 19], ""), mem("word", "recieve", "", "recieve", "", 2, [11, 10], ""),
      ...Array.from({ length: 340 }, (_, i) => {
        const w = "sample" + String(i + 1).padStart(3, "0");
        return mem("word", w, "", w, "", 2, [10, 1 + (i % 28)], "");
      })],
    emails: [mem("email", "sample@example.com", "", "sample@example.com", "", 4, [11, 24], ""),
      mem("email", "work@example.org", "", "work@example.org", "", 2, [11, 20], ""),
      mem("email", "smaple@example.com", "", "smaple@example.com", "", 1, [11, 2], "")],
    keys: [mem("correction", "si3", "ㄋㄧˇ", "si3", "ㄋㄧˇ", 4, [11, 24], "打錯時照這個改（注音自動校正）"),
      mem("correction", "817", "", "817", "", 1, [11, 24], "照打，不校正"),
      mem("correction", "CP→56", "ㄓˊ", "CP 56", "ㄓˊ", 3, [11, 22], "英文後面的 56 讀成這個音"),
      mem("correction", "xi3", "ㄌㄧˇ", "xi3", "ㄌㄧˇ", 2, [11, 21], "打錯時照這個改（注音自動校正）"),
      mem("english", "mp3", "", "mp3", "", 2, [11, 19], "照打成英文"), mem("english", "gpt4", "", "gpt4", "", null, null, "照打成英文")],
    // (#83 標點記憶: the mark as typed, what it types now)
    punct: [mem("punct", "「", "『", "「", "『", 3, [11, 26], ""), mem("punct", "，", "、", "，", "、", 2, [11, 25], ""),
      mem("punct", "？", "！", "？", "！", 2, [11, 20], "")],
    // (#80, a design: the fragments Tab suggests - sent twice or more, newest first)
    // (#98 - the user 2026-11-30 「另開一個分頁」: a spelling learned across words, used only between the same
    // characters - 測是 between 時 and 可, one ＿ a character (the user: 「有幾個字_就幾個」); 開頭／結尾 where a text starts or
    // ends, or English, a digit or a mark is next to it)
    context: [mem("context", "ㄘㄜˋ-ㄕˋ|時可", "測是", "測是", "ㄘㄜˋ ㄕˋ", 2, [11, 28], "時＿＿可"),
      mem("context", "ㄑㄩˋ-ㄕˋ|要一", "去試", "去試", "ㄑㄩˋ ㄕˋ", 2, [11, 26], "要＿＿一"),
      mem("context", "ㄋㄧˇ-ㄏㄠˇ|^$", "你郝", "你郝", "ㄋㄧˇ ㄏㄠˇ", 3, [11, 25], "開頭＿＿結尾")],
    // (findings #435: as settings.exe gives them - kind zh_fragment, keyed by the reading)
    tab: [mem("zh_fragment", "ㄓㄠˋ-ㄐㄧㄢˋ-ㄧˋ", "照建議", "照建議", "ㄓㄠˋ ㄐㄧㄢˋ ㄧˋ", 3, [11, 29], ""),
      mem("zh_fragment", "ㄔㄤˊ-ㄐㄩˋ-ㄒㄩㄢˇ-ㄗˋ", "長句選字", "長句選字", "ㄔㄤˊ ㄐㄩˋ ㄒㄩㄢˇ ㄗˋ", 4, [11, 28], ""),
      mem("zh_fragment", "ㄕㄣˊ-ㄐㄧㄥ", "神經", "神經", "ㄕㄣˊ ㄐㄧㄥ", 2, [11, 27], ""),
      mem("zh_fragment", "ㄅㄨˇ-ㄗˋ-ㄊㄧˊ-ㄕˋ", "補字提示", "補字提示", "ㄅㄨˇ ㄗˋ ㄊㄧˊ ㄕˋ", 2, [11, 25], "")],
    // (#36 plan 7: 日文 - 選字學習 and 常打的詞組 in effect, the 日文 tab while 日文輸入 is on)
    ja: [mem("ja_pick", "はし", "箸", "箸", "はし", 1, [11, 26], "選字"),
      mem("ja_phrase", "ありがとう", "ありがとう", "ありがとう", "ありがとう", 5, [11, 26], "常打的詞組"),
      mem("ja_pick", "ゆうき", "勇気", "勇気", "ゆうき", 2, [11, 22], "選字"),
      mem("ja_phrase", "よろしくおねがいします", "よろしくお願いします", "よろしくお願いします", "よろしくおねがいします", 3, [11, 21], "常打的詞組")],
    simplified: [mem("simp_pick", "ㄓㄜˋ", "這", "這", "ㄓㄜˋ", 6, [11, 24], "簡體選字"),
      mem("simp_term", "軟體", "軟件", "軟體", "軟件", 3, [11, 23], "大陸用詞")]
  };
  const remembered = () => ({ remembered: memory.picks.length + memory.words.length + memory.keys.length,
    rememberedEmails: memory.emails.length, rememberedSimplified: memory.simplified ? memory.simplified.length : null });
  // (#83 標點 in the count; #101: 日文's rows apart, as Settings.cs State - the page shows them while 日文輸入 is on)
  // 自動填入注音's stand-in (Settings.cs Readings reads the IME's dictionary): the whole word - its Chinese characters as 注音,
// English, digits and 注音文 as they are (the user 2026-11-29: AMI新功能 → AMIㄒㄧㄣ ㄍㄨㄥ ㄋㄥˊ, 好ㄉ → ㄏㄠˇㄉ); a character
// the sample does not know: nothing
const SAMPLE_READINGS = { 台: "ㄊㄞˊ", 灣: "ㄨㄢ", 好: "ㄏㄠˇ", 很: "ㄏㄣˇ", 我: "ㄨㄛˇ", 醬: "ㄐㄧㄤˋ", 新: "ㄒㄧㄣ", 功: "ㄍㄨㄥ",
  能: "ㄋㄥˊ", 技: "ㄐㄧˋ", 法: "ㄈㄚˇ", 的: "ㄉㄜ˙", 手: "ㄕㄡˇ", 機: "ㄐㄧ" };
const sampleReading = (w) => {
  let out = "", han = false;
  for (const ch of w) {
    if (/[㐀-鿿豈-﫿]/.test(ch)) {
      if (!SAMPLE_READINGS[ch]) return "";
      out += (han ? " " : "") + SAMPLE_READINGS[ch];
      han = true;
    } else {
      // (a first-tone syllable then 注音文: a space between, as settings.exe - 他ㄚ: ㄊㄚ ㄚ, the user 2026-11-29)
      out += (han && /[ㄅ-ㄩ]/.test(ch) && !/[ˊˇˋ˙]$/.test(out) ? " " : "") + ch;
      han = false;
    }
  }
  return out;
};
const rememberedAll = () => { const r = remembered(); r.remembered += memory.punct.length + memory.tab.length + memory.context.length; r.rememberedJa = memory.ja.length; return r; };
  // 符號鍵盤自訂 (#69): the table as settings.exe keeps it (symbols.json), the built-in pages as engine/symbols.py PAGES
  const BUILTIN_SYMBOL_NAMES = ["一般", "數學", "特殊"];
  const BUILTIN_SYMBOL_KEYS = ["`1234567890-=《》〈〉“”【】（）〔〕＼※＊○●「」『』：；、！？…‥—｛｝，。／",
    "≦≧＜＞∈∉∃°℃℉±－＝√∞∩∪∂∀∇Δ×÷＋≠≒μαβγδΩ∵∴∑πΦ∫∬∭§ρ∧∨λ′″",
    "〰┌┬┐¿¡☑☒✓✗©®™├┼┤↔↕↖↗↙↘←→↑↓└┴┘♫◉♀♂★■●▲₩¥£€☺☹♥♦♠♣"];
  const builtinSymbolPages = () => BUILTIN_SYMBOL_NAMES.map((name, i) => ({ builtin: i, name, hidden: false, keys: [...BUILTIN_SYMBOL_KEYS[i]] }));
  let symbolPages = builtinSymbolPages();
  const sys = { ok: true, default_ime: true, language_hk: false };
  const wait = (ms, v) => new Promise((r) => setTimeout(() => r(v), ms));
  const demo = new URLSearchParams(location.search).get("update") || "";
  return async (op, args = {}) => {
    switch (op) {
      case "state": return { jaWords: jaWords.length,  // (#36 design: 日文詞彙)
        config, version: "2.1.0", dataDir: "C:\\Users\\you\\AppData\\Roaming\\DualityIME",
        ...rememberedAll(), words: dict.words.length, shortcuts: dict.shortcuts.length, quickFill: quickFill.length, beta: false, canUpdate: true, hasPime: false, dark: false };
      case "setConfig": config[args.key] = args.value; return config;
      case "forgetWords":  // (全部清除: the typing memory, the e-mails when ticked)
        for (const k of ["picks", "words", "keys"]) memory[k] = [];
        memory.punct = [];  // (#83 標點記憶)
        memory.tab = [];  // (#80, a design)
        memory.context = [];  // (#98)
        memory.ja = [];  // (日文's picks and phrases go too, as settings.exe lists none after it - findings #269)
        if (memory.simplified) memory.simplified = [];
        if (args.emails) memory.emails = [];
        return 0;
      case "system": return wait(400, sys);
      case "setSystem": sys[args.action] = args.on; return wait(300, sys);
      case "dictionary": return dict;
      case "saveDictionary": dict[args.kind] = args.rows; return args.rows.length;
      // 日文自訂詞彙 (#36 plan 7): as Settings.cs checks them - a reading of hiragana (ー a long vowel), at most 30
      case "jaWords": return jaWords;
      case "saveJaWords": {
        const rows = (args.rows || []).map(([w, r]) => [String(w).trim(), String(r).trim()]);
        for (const [w, r] of rows) {
          const problem = !w ? "請輸入詞" : !/^[\u3041-\u3096\u30fc]+$/.test(r) ? "讀音只能用平假名（長音用ー）" :
            w.length > 30 || r.length > 30 ? "最多 30 個字" : null;
          if (problem) return { error: `${w}（${r}）：${problem}` };
        }
        jaWords = rows;
        return rows.length;
      }
      case "quickFill": return quickFill.map((r) => [...r]);
      case "symbols": return wait(100, { pages: JSON.parse(JSON.stringify(symbolPages)), builtinNames: BUILTIN_SYMBOL_NAMES });
      case "saveSymbols": symbolPages = JSON.parse(JSON.stringify(args.pages)); return wait(100, true);
      case "resetSymbols": symbolPages = builtinSymbolPages(); return wait(100, true);
      case "memory": return wait(150, JSON.parse(JSON.stringify(memory)));
      case "forgetMemory": {
        const gone = new Set(args.items.map((r) => r.join("\u0000")));
        for (const k of Object.keys(memory))
          if (memory[k]) memory[k] = memory[k].filter((r) => !gone.has([r.kind, r.key, r.value].join("\u0000")));
        return wait(200, args.items.length);
      }
      case "pickImage": {  // (a made-up photo: a sunset of two gradients)
        const c = document.createElement("canvas");
        c.width = 600; c.height = 400;
        const g = c.getContext("2d"), sky = g.createLinearGradient(0, 0, 0, 400);
        sky.addColorStop(0, "#7ec8f2"); sky.addColorStop(0.5, "#ffb36b"); sky.addColorStop(1, "#8a5a9e");
        g.fillStyle = sky; g.fillRect(0, 0, 600, 400);
        g.fillStyle = "#fff1b8"; g.beginPath(); g.arc(420, 120, 40, 0, 7); g.fill();
        g.fillStyle = "#3b2f4f"; g.fillRect(0, 300, 600, 100);
        const file = args.slot + ".png";
        images[file] = c.toDataURL();
        return { file, url: images[file], name: "夕陽.png" };
      }
      case "imageUrl": return images[args.file] || null;
      case "removeImage": delete images[args.slot + ".png"]; return true;
      case "saveQuickFill": quickFill = args.rows; return args.rows.length;
      case "hotkeys": return { language: "Ctrl+Shift", layout: "Left Alt+Shift" };
      case "readings": return args.words.map(sampleReading);
      case "exportBackup": return wait(200, true);
      case "openBackup": return wait(200, { created: "2026-10-27 10:30", memory: 128, words: 3, shortcuts: 2, quickFill: 4, appearance: true,
        photos: 2, symbols: true, config: true });
      case "restoreBackup": return wait(300, { words: 1, shortcuts: 0 });
      case "checkUpdate": return wait(900, { code: demo === "available" || demo === "fail" ? 10 : 0, version: "2.2.0", stable: "2.2.0", beta: "2.3.0" });
      case "runUpdate": return wait(1500, { code: demo === "fail" ? 301 : 0, version: "2.2.0" });
      default: return wait(100, true);
    }
  };
})();
