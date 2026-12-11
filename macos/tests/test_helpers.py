"""The input method's helper apps (macos/apps): the settings window's requests (settings.mm, a port of upstream's
Settings.cs Backend), upstream's settings page shown with mac.js (Windows' only rows left out), and 框選查詢's
zhuyin and 個人詞庫 (lookup.mm, a port of Lookup.cs). Each in a temporary user folder (--data): the user's own
folder is never touched. Needs the apps built (make): skipped otherwise.
"""
import base64
import json
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SHARED = os.path.join(ROOT, "macos", "build", "DualityIME.app", "Contents", "SharedSupport")
SETTINGS = os.path.join(SHARED, "DualityIMESettings.app", "Contents", "MacOS", "DualityIMESettings")
LOOKUP = os.path.join(SHARED, "DualityIMELookup.app", "Contents", "MacOS", "DualityIMELookup")


class Folder(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp(prefix="dime-helpers-")

    def tearDown(self):
        shutil.rmtree(self.dir, ignore_errors=True)

    def file(self, name):
        return os.path.join(self.dir, name)


@unittest.skipUnless(os.path.exists(SETTINGS), "the settings app is not built (make)")
class SettingsTest(Folder):
    def op(self, op, args=None, folder=None, ok=True):
        p = subprocess.run([SETTINGS, "--data", folder or self.dir, "--op", op, json.dumps(args or {})],
                           capture_output=True, text=True, timeout=60)
        reply = json.loads(p.stdout)
        self.assertEqual(reply["ok"], ok, reply)
        return reply["result"] if ok else reply["error"]

    def test_state(self):
        s = self.op("state")
        self.assertEqual(s["config"]["lm_model"], "light")  # (the defaults, no config.json yet)
        self.assertEqual(s["quickFill"], 13)                 # (the samples, never saved)
        self.assertFalse(s["canUpdate"])                     # (no updater: the page leaves its rows out)
        self.assertEqual(self.op("system"), {"ok": False})    # (Windows' own input settings: none here)

    def test_webp_photo(self):
        # 自訂外觀: a WebP (macOS only: upstream's Windows reads none) is copied in as a PNG, its transparency kept
        webp = self.file("photo.webp")
        with open(webp, "wb") as f:  # (3x2, lossless, one pixel half transparent)
            f.write(base64.b64decode("UklGRiAAAABXRUJQVlA4TBMAAAAvAkAAEA8Q+z//D/yPChMQ0f8IAA=="))
        r = self.op("pickImage", {"path": webp, "slot": "all"})
        self.assertEqual((r["file"], r["name"]), ("all.png", "photo.webp"))
        self.assertTrue(r["url"].startswith("data:image/png;base64,"))
        with open(os.path.join(self.dir, "appearance", "all.png"), "rb") as f:
            png = f.read()
        self.assertEqual(png[:8], b"\x89PNG\r\n\x1a\n")
        self.assertEqual(png[16:24], b"\0\0\0\3\0\0\0\2")  # (IHDR: 3 by 2)
        with open(self.file("nope.webp"), "wb") as f:
            f.write(b"not a picture")
        self.assertIn("WebP", self.op("pickImage", {"path": self.file("nope.webp"), "slot": "all"}, ok=False))

    def test_animated_webp_photo(self):
        # an animated WebP: the input method plays GIF and APNG, so it is copied in as an APNG - its frames, delays
        # (100, 200, 300 ms) and loop count (0: for ever) kept
        webp = self.file("moving.webp")
        with open(webp, "wb") as f:  # (4x3, three frames: red, green, half transparent blue)
            f.write(base64.b64decode(
                "UklGRrQAAABXRUJQVlA4WAoAAAASAAAAAwAAAgAAQU5JTQYAAAAAAAAAAABBTk1GKAAAAAAAAAAAAAMAAAIAAGQAAAJWUDhMDwAAAC8DgAAABxD9j/4H"
                "IqL/AQBBTk1GKAAAAAAAAAAAAAMAAAIAAMgAAABWUDhMDwAAAC8DgAAAB9D/iP4HIqL/AQBBTk1GKAAAAAAAAAAAAAMAAAIAACwBAAJWUDhMDwAAAC8D"
                "gAAQBxDR/wIGIqL/AQA="))
        self.assertEqual(self.op("pickImage", {"path": webp, "slot": "cand"})["file"], "cand.png")
        with open(os.path.join(self.dir, "appearance", "cand.png"), "rb") as f:
            png = f.read()
        chunks, at = [], 8
        while at < len(png):
            n = int.from_bytes(png[at:at + 4], "big")
            chunks.append((png[at + 4:at + 8], png[at + 8:at + 8 + n]))
            at += 12 + n
        actl = [d for t, d in chunks if t == b"acTL"]
        self.assertEqual([(int.from_bytes(d[:4], "big"), int.from_bytes(d[4:], "big")) for d in actl], [(3, 0)])
        delays = [int.from_bytes(d[20:22], "big") * 1000 // (int.from_bytes(d[22:24], "big") or 100)
                  for t, d in chunks if t == b"fcTL"]
        self.assertEqual(delays, [100, 200, 300])

    def test_settings(self):
        self.assertTrue(self.op("setConfig", {"key": "autocorrect", "value": True})["autocorrect"])
        with open(self.file("config.json"), encoding="utf-8") as f:
            self.assertTrue(json.load(f)["autocorrect"])  # (the input method reloads it)
        self.assertIn("unknown setting", self.op("setConfig", {"key": "nope", "value": 1}, ok=False))
        # 簡體輸出's key: Control or Option with a letter, digit or F-key; never ⌘ (the page's Win) or copy / paste
        self.assertEqual(self.op("setConfig", {"key": "simplified_key", "value": "Ctrl+F9"})["simplified_key"], "Ctrl+F9")
        self.assertIn("⌘", self.op("setConfig", {"key": "simplified_key", "value": "Win+X"}, ok=False))
        self.assertIn("複製", self.op("setConfig", {"key": "simplified_key", "value": "Ctrl+C"}, ok=False))
        # (macOS's own: Control+F1 to F8 move the keyboard focus; with Option they are free)
        self.assertIn("macOS", self.op("setConfig", {"key": "simplified_key", "value": "Ctrl+F1"}, ok=False))
        self.assertEqual(self.op("setConfig", {"key": "simplified_key", "value": "Ctrl+Alt+S"})["simplified_key"], "Ctrl+Alt+S")
        self.op("forgetWords", {"emails": True})
        with open(self.file("config.json"), encoding="utf-8") as f:
            c = json.load(f)
        self.assertEqual((c["forget_words"], c["forget_emails"]), (1, 1))

    def test_dictionary_and_readings(self):
        self.assertEqual(self.op("saveDictionary", {"kind": "words", "rows": [["華碩", "ㄏㄨㄚˊ ㄕㄨㄛˋ"], ["iPhone", ""]]}), 2)
        self.assertEqual(self.op("dictionary"), {"words": [["華碩", "ㄏㄨㄚˊ ㄕㄨㄛˋ"], ["iPhone", ""]], "shortcuts": []})
        # each run of Chinese as a word, else character by character; "" when one is unknown (upstream's
        # tools/settings_test.cs cases)
        self.assertEqual(self.op("readings", {"words": ["台灣", "㐀㐁"]}), ["ㄊㄞˊ ㄨㄢ", ""])
        # the whole word (#104): English, digits, spaces and 注音文 as they are; a space after a first-tone syllable
        # before 注音文 (else ㄊㄚㄚ reads as 他 alone)
        self.assertEqual(self.op("readings", {"words": ["PQC功能", "iPhone15手機", "PQC 台灣", "好ㄉ", "AMI新功能", "他ㄚ"]}),
                         ["PQCㄍㄨㄥ ㄋㄥˊ", "iPhone15ㄕㄡˇ ㄐㄧ", "PQC ㄊㄞˊ ㄨㄢ", "ㄏㄠˇㄉ", "AMIㄒㄧㄣ ㄍㄨㄥ ㄋㄥˊ", "ㄊㄚ ㄚ"])

    def test_quick_fill(self):
        self.assertEqual(self.op("quickFill")[0], ["sample@example.com", "email"])
        self.assertIn("重複", self.op("saveQuickFill", {"rows": [["a", "em"], ["b", "EM"]]}, ok=False))
        self.assertIn("換行", self.op("saveQuickFill", {"rows": [["a\nb", "k"]]}, ok=False))
        self.assertEqual(self.op("saveQuickFill", {"rows": [["王小明", "name"]]}), 1)
        self.assertEqual(self.op("quickFill"), [["王小明", "name"]])

    def test_backup_merges_into_what_is_here(self):
        a, b = os.path.join(self.dir, "a"), os.path.join(self.dir, "b")
        self.op("saveDictionary", {"kind": "words", "rows": [["華碩", "ㄏㄨㄚˊ ㄕㄨㄛˋ"], ["iPhone", ""]]}, folder=a)
        self.op("saveDictionary", {"kind": "shortcuts", "rows": [["addr", "台北市"]]}, folder=a)
        self.op("saveQuickFill", {"rows": [["王小明", "name"]]}, folder=a)
        self.op("setConfig", {"key": "cand_font_size", "value": 24}, folder=a)
        with open(os.path.join(a, "user.json"), "w", encoding="utf-8") as f:
            json.dump({"phrases": {"ㄏㄨㄚˊ": {"華": 3}}, "emails": {"a@b.c": 1}, "forgot": 5}, f)
        backup = self.file("backup.json")
        self.assertTrue(self.op("exportBackup", {"path": backup}, folder=a))
        with open(backup, encoding="utf-8") as f:
            data = json.load(f)
        self.assertEqual((data["app"], data["format"]), ("兩儀輸入法", 1))
        self.assertNotIn("forgot", data["memory"])           # (this computer's own counters stay here)
        self.assertNotIn("forget_words", data["config"])
        self.assertEqual(self.op("openBackup", {"path": backup}, folder=b)["memory"], 2)
        self.op("saveDictionary", {"kind": "words", "rows": [["華碩", "x"]]}, folder=b)
        self.op("saveDictionary", {"kind": "shortcuts", "rows": [["ADDR", "別的"]]}, folder=b)
        added = self.op("restoreBackup", {"path": backup, "memory": True, "words": True, "shortcuts": True,
                                          "config": True, "quickFill": True}, folder=b)
        self.assertEqual(added, {"words": 1, "shortcuts": 0, "quickFill": 1})  # (a row already here is kept)
        self.assertEqual(self.op("dictionary", folder=b)["words"], [["華碩", "x"], ["iPhone", ""]])
        with open(os.path.join(b, "config.json"), encoding="utf-8") as f:
            c = json.load(f)
        self.assertEqual((c["cand_font_size"], c["import_memory"]), (24, 1))  # (the engine merges import-memory.json)
        self.assertTrue(os.path.exists(os.path.join(b, "import-memory.json")))

    def test_defaults_as_the_engines(self):
        # (upstream's tests/test_config_defaults.py reads its Windows settings app: here macos/apps/userdata.h's, through
        # the state a fresh folder shows - every setting of engine/config.py, the same value)
        import ast
        with open(os.path.join(ROOT, "engine", "config.py"), encoding="utf-8") as f:
            tree = ast.parse(f.read())
        defaults = ast.literal_eval(next(n.value for n in tree.body if isinstance(n, ast.Assign) and
                                         any(getattr(t, "id", "") == "DEFAULTS" for t in n.targets)))
        # (upstream's Control + F1 to F8 keys - 簡體輸出 Ctrl+F1, 日文 Ctrl+F2 / F6 / F7 / F8 - shown as ⌘ + the same F key,
        # as the input method reads them: macOS takes Control + F1 to F8 itself)
        for k, v in defaults.items():
            if k.endswith("_key") and v in ("Ctrl+F%d" % n for n in range(1, 9)):
                defaults[k] = "Win+" + v[5:]
        self.assertEqual(defaults["ja_switch_key"], "Win+F2")
        self.assertEqual(self.op("state")["config"], defaults)

    def test_memory_list_as_the_engines(self):
        # 記憶清單 (#65): the rows engine/lexicon.py memory_list gives for this folder on day 20800
        fixture = os.path.join(ROOT, "tests", "data", "memory_list")
        for name in os.listdir(fixture):
            if name != "expected.json":
                shutil.copy(os.path.join(fixture, name), self.dir)
        with open(os.path.join(fixture, "expected.json"), encoding="utf-8") as f:
            want = json.load(f)
        want.pop("_about")
        self.assertEqual(self.op("memory", {"today": 20800}), want)

    def test_forgetting_from_the_memory_list(self):
        with open(self.file("user.json"), "w", encoding="utf-8") as f:
            json.dump({"emails": {"a@b.c": 2, "d@e.f": 1}}, f)
        with open(self.file("import-memory.json"), "w", encoding="utf-8") as f:
            json.dump({"emails": {"a@b.c": 5}}, f)  # (a backup restored, the input method not there yet)
        self.assertEqual(self.op("state")["rememberedEmails"], 2)
        self.assertEqual(self.op("forgetMemory", {"items": [["email", "a@b.c", ""], ["bad"]]}), 1)
        with open(self.file("config.json"), encoding="utf-8") as f:
            self.assertEqual(json.load(f)["forget_list"], [{"id": 1, "kind": "email", "key": "a@b.c", "value": ""}])
        self.assertEqual([r["key"] for r in self.op("memory")["emails"]], ["d@e.f"])  # (left out at once)
        self.assertEqual(self.op("state")["rememberedEmails"], 1)
        with open(self.file("import-memory.json"), encoding="utf-8") as f:
            self.assertEqual(json.load(f)["emails"], {})  # (it would come back from the import)
        with open(self.file("forgot.json"), "w", encoding="utf-8") as f:
            json.dump({"applied": 1}, f)  # (the input method applied it: the list starts over)
        self.op("forgetMemory", {"items": [["email", "d@e.f", ""]]})
        with open(self.file("config.json"), encoding="utf-8") as f:
            self.assertEqual([i["id"] for i in json.load(f)["forget_list"]], [2])

    def test_symbol_keyboard(self):
        # 符號鍵盤自訂 (#69): the built-in pages until saved; a table the engine would refuse is never written
        pages = self.op("symbols")["pages"]
        self.assertEqual([p["name"] for p in pages], ["一般", "數學", "特殊"])
        self.assertEqual(len(pages[0]["keys"]), 47)
        mine = {"builtin": None, "name": "表情", "hidden": False, "keys": ["😀", "👍🏽", "🇹🇼"] + [""] * 44}
        self.assertEqual(self.op("saveSymbols", {"pages": [mine] + pages}), True)
        self.assertEqual([p["name"] for p in self.op("symbols")["pages"]], ["表情", "一般", "數學", "特殊"])
        two = dict(mine, keys=["ab"] + [""] * 46)
        self.assertIn("只能放一個字", self.op("saveSymbols", {"pages": [two]})["error"])
        self.assertIn("太長", self.op("saveSymbols", {"pages": [dict(mine, name="一二三四五")]})["error"])
        self.assertIn("至少要顯示", self.op("saveSymbols", {"pages": [dict(mine, hidden=True)]})["error"])
        self.assertEqual(self.op("symbols")["pages"][0]["name"], "表情")  # (nothing written)
        self.op("resetSymbols")
        self.assertFalse(os.path.exists(self.file("symbols.json")))

    def test_japanese_words(self):
        # 日文自訂詞彙 (#36 plan 7): readings in hiragana only
        self.assertIn("平假名", self.op("saveJaWords", {"rows": [["東京", "tokyo"]]})["error"])
        self.assertEqual(self.op("saveJaWords", {"rows": [[" 東京 ", "とうきょう"], ["東京", "ひがしきょう"]]}), 2)
        self.assertEqual(self.op("jaWords"), [["東京", "とうきょう"], ["東京", "ひがしきょう"]])
        self.assertEqual(self.op("state")["jaWords"], 2)
        # (the keys: macOS's own Control+F1 to F8 are refused, as 簡體輸出's)
        self.assertIn("macOS", self.op("setConfig", {"key": "ja_switch_key", "value": "Ctrl+F2"}, ok=False))
        self.assertEqual(self.op("setConfig", {"key": "ja_switch_key", "value": "Ctrl+Alt+J"})["ja_switch_key"], "Ctrl+Alt+J")
        self.assertEqual(self.op("setConfig", {"key": "ja_switch_key", "value": "Win+F3"})["ja_switch_key"], "Win+F3")
        self.assertIn("⌘", self.op("setConfig", {"key": "ja_switch_key", "value": "Win+J"}, ok=False))  # (an app's)

    def test_backup_of_the_new_kinds(self):
        # 日文自訂詞彙 with the 自訂詞彙, the symbol keyboard and 自訂外觀 each restored only when checked (#77)
        a, b = os.path.join(self.dir, "a"), os.path.join(self.dir, "b")
        self.op("saveJaWords", {"rows": [["東京", "とうきょう"]]}, folder=a)
        pages = self.op("symbols", folder=a)["pages"]
        self.op("saveSymbols", {"pages": [dict(pages[0], hidden=True)] + pages[1:]}, folder=a)
        self.op("setConfig", {"key": "appearance", "value": {"on": True}}, folder=a)
        with open(os.path.join(a, "punct.json"), "w", encoding="utf-8") as f:
            json.dump({"picks": {"，": {"、": 3}}}, f)
        backup = self.file("backup.json")
        self.op("exportBackup", {"path": backup}, folder=a)
        with open(backup, encoding="utf-8") as f:
            data = json.load(f)
        self.assertEqual(data["dictionary"]["ja_words"], [["東京", "とうきょう"]])
        self.assertEqual(data["memory"]["punct"], {"picks": {"，": {"、": 3}}})
        opened = self.op("openBackup", {"path": backup}, folder=b)
        self.assertEqual((opened["jaWords"], opened["symbols"], opened["appearance"]), (1, True, True))
        self.op("restoreBackup", {"path": backup, "words": True, "config": True}, folder=b)
        self.assertEqual(self.op("jaWords", folder=b), [["東京", "とうきょう"]])
        self.assertFalse(os.path.exists(os.path.join(b, "symbols.json")))  # (not checked)
        self.assertEqual(self.op("state", folder=b)["config"]["appearance"], {})
        self.op("openBackup", {"path": backup}, folder=b)
        self.op("restoreBackup", {"path": backup, "symbols": True, "appearance": True}, folder=b)
        self.assertTrue(self.op("symbols", folder=b)["pages"][0]["hidden"])
        self.assertEqual(self.op("state", folder=b)["config"]["appearance"], {"on": True})

    def test_backups_not_of_this_version(self):
        for app, fmt, says in (("智慧輸入", 1, "舊版"), ("兩儀輸入法", 2, "較新版本"), ("x", 1, "不是兩儀輸入法")):
            path = self.file("b.json")
            with open(path, "w", encoding="utf-8") as f:
                json.dump({"app": app, "format": fmt}, f)
            self.assertIn(says, self.op("openBackup", {"path": path})["error"])

    def test_the_page_on_macos(self):
        # upstream's page with mac.js: every page draws itself from this app's state; Windows' only rows, topics
        # and questions are left out, and no Windows wording is left
        p = subprocess.run([SETTINGS, "--data", self.dir, "--check"], capture_output=True, text=True, timeout=120)
        shown = json.loads(p.stdout)
        self.assertNotIn("error", shown)
        for page in ("general", "typing", "complete", "dict", "look", "about"):
            self.assertTrue(shown[page]["rows"], page)
        rows = [r for v in shown.values() if isinstance(v, dict) for r in v["rows"]]
        for gone in ("設為預設輸入法", "遊戲中 Shift 交給遊戲", "解除安裝兩儀輸入法"):
            self.assertNotIn(gone, rows)
        self.assertNotIn("遊戲中 Shift 交給遊戲", shown["topics"])
        self.assertFalse([q for q in shown["questions"] if "遊戲" in q])
        self.assertFalse([w for v in shown.values() if isinstance(v, dict) for w in v["windows"]])
        self.assertFalse(shown["help_windows"])

    def test_the_page_in_a_wide_window(self):
        # full screen: the page grows with the window (upstream's stays 880 wide at the left), in the middle of the room
        p = subprocess.run([SETTINGS, "--data", self.dir, "--check", "--size", "1800x1000"], capture_output=True,
                           text=True, timeout=120)
        left, right, width = json.loads(p.stdout)["general"]["page"]
        self.assertGreater(width, 1000)
        self.assertLessEqual(width, 1200)
        self.assertLess(abs((left - 16) - (right - 32)), 4)  # (the room's own padding: 16 left, 32 right)


@unittest.skipUnless(os.path.exists(LOOKUP), "the lookup app is not built (make)")
class LookupTest(Folder):
    def run_lookup(self, *args):
        return subprocess.run([LOOKUP, "--data", self.dir, *args], capture_output=True, text=True,
                              timeout=60).stdout.strip()

    def test_zhuyin(self):
        # the longest dictionary words first: 重 of 重要 and of 重新 read as their own
        self.assertEqual(self.run_lookup("--print", "重要的重新開始"), "ㄓㄨㄥˋ ㄧㄠˋ ㄉㄜ˙ ㄔㄨㄥˊ ㄒㄧㄣ ㄎㄞ ㄕˇ")
        self.assertEqual(self.run_lookup("--print", "abc"), "")

    def test_the_window_draws(self):
        # (the text, its zhuyin and buttons; nothing selected; drawn into a picture: the screen may be locked)
        for args in (["--text", "華碩"], []):
            png = self.file("w.png")
            subprocess.run([LOOKUP, "--data", self.dir, *args, "--snapshot", png], timeout=60)
            self.assertGreater(os.path.getsize(png), 1000, args)
            os.remove(png)

    def test_adding(self):
        self.assertEqual(self.run_lookup("--add-word", "華碩"), "已加入自訂詞彙")
        self.assertIn("已經在自訂詞彙裡", self.run_lookup("--add-word", "華碩"))
        self.assertEqual(self.run_lookup("--add-word", "PQC  功能"), "已加入自訂詞彙")  # (one space kept)
        self.assertIn("不能加入", self.run_lookup("--add-word", "這是一個很長的句子不能當詞"))
        self.assertEqual(self.run_lookup("--add-shortcut", "addr", "台北市"), "已加入映射詞彙")
        self.assertIn("已經用過", self.run_lookup("--add-shortcut", "ADDR", "別的"))
        with open(self.file("dictionary.json"), encoding="utf-8") as f:
            d = json.load(f)
        self.assertEqual(d["words"], [["華碩", "ㄏㄨㄚˊ ㄕㄨㄛˋ"], ["PQC 功能", "ㄍㄨㄥ ㄋㄥˊ"]])
        self.assertEqual(d["shortcuts"], [["addr", "台北市"]])

    def japanese(self, text):
        return json.loads(self.run_lookup("--ja", text))

    def test_japanese(self):
        # 日文 (#36 plan 7): upstream's tools/lookup_test.cs cases, through lookup.mm's port of Lookup.cs
        kyou = self.japanese("今日")
        self.assertIn("きょう", kyou["readings"])
        self.assertLessEqual(len(kyou["readings"]), 3)
        self.assertTrue(kyou["chinese_row"])           # (kanji alone: its 注音 too, and not taken for Japanese)
        self.assertFalse(kyou["japanese"])
        self.assertEqual(self.japanese("ありがとう")["readings"], ["ありがとう"])
        self.assertFalse(self.japanese("ありがとう")["chinese_row"])
        self.assertEqual(self.japanese("カタカナ")["readings"], ["かたかな"])
        sentence = self.japanese("日本語を話します")
        self.assertEqual((sentence["readings"], sentence["chinese_row"]), (["にほんごをはなします"], False))
        thanks = self.japanese("ありがとう。")
        self.assertEqual((thanks["readings"], thanks["romaji"]), (["ありがとう。"], "arigatou."))
        self.assertEqual((thanks["word"], thanks["kana"]), ("ありがとう", "ありがとう"))  # (the stop out of both)
        self.assertEqual(self.japanese("「ラーメン」")["word"], "ラーメン")
        self.assertEqual(self.japanese("\U00020B9Fる")["word"], "\U00020B9Fる")  # (a kanji of two UTF-16 halves stays)
        self.assertEqual(self.japanese("〇〇さん")["word"], "〇〇さん")
        self.assertEqual(self.japanese("\U0002000Bです")["readings"], [])  # (a kanji no word holds: none)
        self.assertEqual(self.japanese("ありがとう\U0001F60A")["readings"], ["ありがとう"])  # (an emoji left out)
        self.assertEqual(self.japanese("ラーメン\u200b")["word"], "ラーメン")
        self.assertEqual(self.japanese("大丈夫？")["readings"][0], "だいじょうぶ？")
        for text, reading in (("会議は何時からですか", "かいぎはなんじからですか"), ("日本に行ったことがある", "にほんにいったことがある"),
                              ("今日は雨です", "きょうはあめです")):
            self.assertEqual(self.japanese(text)["readings"], [reading], text)
        for text in ("3時に会いましょう", "５月に行きます"):  # (digits: no pieced reading, Japanese all the same)
            self.assertEqual(self.japanese(text)["readings"], [], text)
        self.assertTrue(self.japanese("3時に会いましょう")["japanese"])
        for text in ("好吃の店", "我の電腦"):  # (a lone の: Chinese, its row kept)
            self.assertEqual((self.japanese(text)["japanese"], self.japanese(text)["chinese_row"]), (False, True), text)
        self.assertEqual(self.japanese("\u3400です")["readings"], [])
        self.assertEqual(self.japanese("我們")["readings"], [])
        for kana, keys in (("きょう", "kyou"), ("がっこう", "gakkou"), ("らーめん", "ra-menn")):
            self.assertEqual(self.run_lookup("--romaji", kana), keys)

    def test_adding_japanese(self):
        self.assertIn("今日", self.run_lookup("--add-ja-word", "今日", "きょう"))
        self.assertTrue(self.run_lookup("--add-ja-word", "京", "きょう").startswith("已加入"))
        self.assertIn("已經", self.run_lookup("--add-ja-word", "京", "きょう"))
        self.assertIn("平假名", self.run_lookup("--add-ja-word", "今日", "kyou"))
        with open(self.file("ja_dictionary.json"), encoding="utf-8") as f:
            self.assertEqual(json.load(f), {"format": 1, "words": [["今日", "きょう"], ["京", "きょう"]]})

    def test_the_japanese_window_draws(self):
        with open(self.file("config.json"), "w", encoding="utf-8") as f:
            json.dump({"ja_enabled": True}, f)
        for text in ("今日", "ありがとう"):
            png = self.file("w.png")
            subprocess.run([LOOKUP, "--data", self.dir, "--text", text, "--snapshot", png], timeout=60)
            self.assertGreater(os.path.getsize(png), 1000, text)
            os.remove(png)


if __name__ == "__main__":
    unittest.main()
