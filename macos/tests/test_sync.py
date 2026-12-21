"""The conversions of macos/sync/sync_upstream.py on small samples, and its rules on the files this repository
has: what upstream's Windows code becomes, and that the check catches what is left.

    python3 -m unittest discover -s macos/tests -p 'test_*.py'      (make test runs it)
"""
import importlib.util
import json
import os
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
spec = importlib.util.spec_from_file_location("sync_upstream", os.path.join(ROOT, "macos", "sync", "sync_upstream.py"))
sync = importlib.util.module_from_spec(spec)
spec.loader.exec_module(sync)


def cpp(path, text):
    return sync.convert(path, text.encode("utf-8")).decode("utf-8")


class CppTest(unittest.TestCase):
    def test_windows_branches_go_and_the_portable_ones_stay(self):
        out = cpp("cpp/engine/x.cpp", "#ifdef _WIN32\n#include <windows.h>\n#endif\nint a;\n"
                  "#if defined(_M_X64) || defined(_M_IX86)\nint avx;\n#else\nint plain;\n#endif\n")
        self.assertNotIn("windows.h", out)
        self.assertNotIn("avx", out)
        self.assertIn("int plain;", out)
        self.assertIn("int a;", out)

    def test_msvc_runtime_names(self):
        out = cpp("cpp/engine/x.cpp", 'FILE* f = _wfopen(p.c_str(), L"rb"); _fseeki64(f, 0, SEEK_END); '
                  "int64_t n = _ftelli64(f); _wremove(p.c_str()); my_wfopen(x);")
        self.assertIn("sz_fopen(p.c_str()", out)
        self.assertIn("fseeko(f", out)
        self.assertIn("ftello(f)", out)
        self.assertIn("sz_wremove(", out)
        self.assertIn("my_wfopen(x)", out)  # (only the whole name)

    def test_backslash_paths_in_wide_strings(self):
        out = cpp("cpp/engine/x.cpp", 'a = dir + L"\\\\lexicon.txt"; b = p.find_last_of(L"\\\\/"); '
                  'c = L\'\\\\\'; d = L"opencc\\\\"; e = "\\\\n"; f = U"\\\\";')
        self.assertIn('L"/lexicon.txt"', out)
        self.assertIn('L"/"', out)
        self.assertIn("L'/'", out)
        self.assertIn('L"opencc/"', out)
        self.assertIn('"\\\\n"', out)  # (narrow and UTF-32 strings are not paths: left alone)
        self.assertIn('U"\\\\"', out)

    def test_json_file_functions_are_left_to_the_macos_layer(self):
        text = ('Json x;\n\nbool read_file(const std::wstring& path, std::string& out) {\n    if (a) { b("}"); }\n'
                '    return true;\n}\n\nbool write_file_atomic(const std::wstring& path, const std::string& data) {\n'
                '    return false;\n}\n\nbool file_mtime(const std::wstring& path, long long& out) {\n    return false;\n}\n'
                '\n}  // namespace sz\n')
        out = cpp("cpp/engine/json.cpp", text)
        self.assertNotIn("read_file", out)
        self.assertNotIn("file_mtime", out)
        self.assertIn("Json x;", out)
        self.assertIn("}  // namespace sz", out)

    def test_json_without_those_functions_stops(self):
        with self.assertRaises(sync.ConvertError):
            cpp("cpp/engine/json.cpp", "int x;\n")

    def test_ja_bigram_reads_through_the_c_runtime(self):
        # (日文 #36: its own reader of ja_bigram.bin, CreateFileW and ReadFile, as the C runtime's)
        text = ('#include "ja_bigram.h"\n\n#include <windows.h>\n\n#include <algorithm>\n\nnamespace sz {\n\nnamespace {\n\n'
                "bool read_file(const std::wstring& path, std::vector<uint8_t>& out) {\n"
                "    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);\n"
                "    DWORD got = 0;\n    return f != INVALID_HANDLE_VALUE;\n}\n\n}  // namespace\n\n"
                'std::unique_ptr<JaBigram> JaBigram::load(const std::wstring& dir) { return load_file(dir + L"\\\\ja_bigram.bin"); }\n')
        out = cpp("cpp/engine/ja_bigram.cpp", text)
        self.assertEqual(sync.windows_left("cpp/engine/ja_bigram.cpp", out.encode()), [])
        self.assertIn('sz_fopen(path.c_str(), L"rb")', out)
        self.assertIn("#include <cstdio>", out)
        self.assertIn('L"/ja_bigram.bin"', out)
        with self.assertRaises(sync.ConvertError):
            cpp("cpp/engine/ja_bigram.cpp", "#include <windows.h>\nint x;\n")

    def test_a_tools_wmain_is_called_from_main(self):
        # (sz_ja, sz_jasession: wmain's wide command line from main's UTF-8 one, as the engine's paths are)
        text = ('#include <windows.h>\n\n#include <cstdio>\n#include <string>\n\n#include "config.h"\n#include "ja_session.h"\n\n'
                "int wmain(int argc, wchar_t** argv) {\n    return argc > 1 && std::wstring(argv[1]) == L\"--time\";\n}\n")
        out = cpp("cpp/tools/ja_session_test.cpp", text)
        self.assertEqual(sync.windows_left("cpp/tools/ja_session_test.cpp", out.encode()), [])
        self.assertIn("static int wmain(int argc, wchar_t** argv) {", out)
        self.assertIn("int main(int argc, char** argv) {", out)
        self.assertIn('#include "util.h"', out)  # (from_utf8)
        self.assertIn("#include <vector>", out)
        with self.assertRaises(sync.ConvertError):
            cpp("cpp/tools/ja_tool.cpp", "int main() {}\n")

    def test_trace_anim_without_wic_and_bcrypt(self):
        # (sz_trace --anim, #56: its sha1 by CommonCrypto, the file's name from main's UTF-8 argv)
        text = ("#include <vector>\n#include <windows.h>\n#include <bcrypt.h>\n#include <objbase.h>\n#include <psapi.h>\n"
                "#include <shellapi.h>\n\nstatic std::wstring widen(const char* s) { return L\"\"; }\n\n"
                "static void print_memory(const char* when) {\n    PROCESS_MEMORY_COUNTERS_EX m{};\n}\n\n"
                "static std::string rgba_sha1(const std::vector<uint8_t>& bgra) {\n"
                "    BCryptHash(BCRYPT_SHA1_ALG_HANDLE, nullptr, 0, nullptr, 0, nullptr, 20);\n    return \"\";\n}\n\n"
                "static int anim(int argc, char** argv) {\n    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);\n"
                "    // (the file's name from the wide command line: argv is in the ANSI code page)\n    int wargc = 0;\n"
                "    LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);\n"
                "    std::wstring path = wargv && wargc > 2 ? std::wstring(wargv[2]) : widen(argv[2]);\n"
                "    if (wargv) LocalFree(wargv);\n    return 0;\n}\n")
        out = cpp("cpp/tools/trace.cpp", text)
        self.assertEqual(sync.windows_left("cpp/tools/trace.cpp", out.encode()), [])
        self.assertIn("CC_SHA1(", out)
        self.assertIn("#include <CommonCrypto/CommonDigest.h>", out)
        self.assertIn("    std::wstring path = widen(argv[2]);\n    return 0;", out)


class PythonTest(unittest.TestCase):
    def test_windows_branch_resolved(self):
        text = ("def kill(p):\n    if p:\n        if os.name == \"nt\":\n            taskkill(p)\n        else:\n"
                "            p.kill()\n            p.wait()\n    return 1\n")
        out = sync.py_platform_branches("tools/x.py", text)
        self.assertEqual(out, "def kill(p):\n    if p:\n        p.kill()\n        p.wait()\n    return 1\n")

    def test_not_windows_branch_kept(self):
        text = "if os.name != \"nt\":\n    a()\nelse:\n    b()\nc()\n"
        self.assertEqual(sync.py_platform_branches("tools/x.py", text), "a()\nc()\n")

    def test_windows_only_branch_without_else_goes(self):
        text = "x = 1\nif os.name == \"nt\":\n    import msvcrt\n\ny = 2\n"
        self.assertEqual(sync.py_platform_branches("tools/x.py", text), "x = 1\n\ny = 2\n")

    def test_tool_paths(self):
        out = sync.py_replace("tools/x.py", 'EXE = os.path.join(ROOT, "cpp", "build", "x64-Release", "sz_trace.exe")\n'
                                            'base = os.environ.get("APPDATA") or os.path.expanduser("~")\n')
        self.assertIn('os.path.join(ROOT, "macos", "build", "sz_trace")', out)
        self.assertIn('os.path.expanduser("~/Library/Application Support")', out)
        # (every tool built: sz_ja, sz_jasession - their names in messages too, and how they are built)
        out = sync.py_replace("tests/x.py", 'EXE = os.path.join(ROOT, "cpp", "build", "x64-Release", "sz_jasession.exe")\n'
                                            '@unittest.skipUnless(ok, "sz_jasession.exe not built (cpp\\\\build.cmd)")\n')
        self.assertIn('os.path.join(ROOT, "macos", "build", "sz_jasession")', out)
        self.assertIn('"sz_jasession not built (make trace)"', out)
        self.assertEqual(sync.windows_left("tests/x.py", out.encode()), [])

    def test_tests_reading_a_windows_file_are_removed(self):
        sync.DROPPED_TESTS.clear()
        text = ("import unittest\n\n\nclass T(unittest.TestCase):\n    def test_a(self):\n"
                "        # (the installer/ folder is only mentioned here)\n        self.assertTrue(1)\n\n"
                "    # the payload carries it\n    @unittest.skip(\"slow\")\n    def test_b(self):\n"
                "        open(\"installer/build.ps1\").read()\n\n    def test_c(self):\n        pass\n\n\n"
                "class U(unittest.TestCase):\n    def test_d(self):\n        pass\n\n"
                "    def test_e(self):\n        open(os.path.join(ROOT, \"installer\", \"src\", \"Setup.cs\"))\n")
        out = sync.py_drop_dropped_tests("tests/test_x.py", text)
        self.assertEqual(out, "import unittest\n\n\nclass T(unittest.TestCase):\n    def test_a(self):\n"
                              "        # (the installer/ folder is only mentioned here)\n        self.assertTrue(1)\n\n"
                              "    def test_c(self):\n        pass\n\n\n"
                              "class U(unittest.TestCase):\n    def test_d(self):\n        pass\n")
        self.assertEqual(sync.DROPPED_TESTS, ["tests/test_x.py: test_b", "tests/test_x.py: test_e"])
        sync.DROPPED_TESTS.clear()

    def test_a_class_left_empty_stops(self):
        text = "import unittest\n\n\nclass T(unittest.TestCase):\n    def test_b(self):\n        open(\"x.ps1\")\n"
        with self.assertRaises(sync.ConvertError):
            sync.py_drop_dropped_tests("tests/test_x.py", text)
        sync.DROPPED_TESTS.clear()

    def test_settings_page_text_is_read(self):
        # (the settings page is brought in: tools reading its text keep doing so)
        text = ('    files = [os.path.join(ROOT, "README.md")]\n'
                '    files += glob.glob(os.path.join(ROOT, "settings", "ui", "*.js"))\n    best = {}\n')
        self.assertEqual(sync.py_replace("tools/x.py", text), text)
        self.assertFalse(sync.windows_left("tools/x.py", text.encode("utf-8")))


class KeyScriptTest(unittest.TestCase):
    def test_options_as_on_macos(self):
        out = cpp("cpp/tools/x_cases.txt", "# e2e-args: -Config cpp\\tools\\x.json -User cpp\\tools\\u.json\n"
                                            "#if this were C++\nsu3 => 你\n")
        self.assertEqual(out, "# e2e-args: -Config cpp/tools/x.json -User cpp/tools/u.json\n"
                              "#if this were C++\nsu3 => 你\n")  # (and no unifdef: not C++)

    def test_run_line_as_on_macos(self):
        out = cpp("cpp/tools/x_cases.txt", "# about\n#   powershell -ExecutionPolicy Bypass -File cpp\\tools\\e2e.ps1 "
                                            "cpp\\tools\\x_cases.txt -Config cpp\\tools\\x.json\nsu3 => 你\n")
        self.assertEqual(out, "# about\n#   make e2e E2E=cpp/tools/x_cases.txt\nsu3 => 你\n")

    def test_the_tsf_window_option_goes(self):
        out = cpp("cpp/tools/x_cases.txt", "# about it\n# e2e-args: -Mode:--tsf\nsu3 => 你\n")
        self.assertEqual(out, "# about it\nsu3 => 你\n")

    def test_windows_only_scripts_stop_the_sync(self):
        found = lambda text: sync.windows_left("cpp/tools/x_cases.txt", text.encode("utf-8"))
        self.assertTrue(found("# e2e-args: -Game\nsu3 => 你\n"))
        self.assertFalse(found("# e2e-args: -Config cpp/tools/x.json\n# (-Game: not here)\nsu3 => 你\n"))

    def test_probes_nothing_reads_stop_the_sync(self):
        files = {"cpp/tools/probe.txt": b"su3cl3{ESC}\n", "cpp/tools/keys.txt": b"pythong4{ENTER}\n",
                 "cpp/tools/x_cases.txt": "su3 => 你\n".encode("utf-8"),
                 "tools/eval.py": b'open(os.path.join(ROOT, "cpp", "tools", "keys.txt"))\n'}
        self.assertEqual([p.split(":")[0] for p in sync.unread_probes(files)], ["cpp/tools/probe.txt"])


class CheckTest(unittest.TestCase):
    def found(self, path, text):
        return sync.windows_left(path, text.encode("utf-8"))

    def test_cpp_windows_code_is_found(self):
        self.assertTrue(self.found("cpp/engine/x.cpp", "#include <windows.h>\n"))
        self.assertTrue(self.found("cpp/engine/x.cpp", "HANDLE h = CreateFileW(p);\n"))
        self.assertTrue(self.found("cpp/engine/x.cpp", "auto f = _wfopen(p, m);\n"))
        self.assertTrue(self.found("cpp/engine/x.cpp", 'auto p = dir + L"\\\\x";\n'))

    def test_cpp_comments_do_not_count(self):
        self.assertFalse(self.found("cpp/engine/x.cpp", "// on Windows: HANDLE, _wfopen, <windows.h>\nint a;\n"))
        self.assertFalse(self.found("cpp/engine/x.cpp", "/* DWORD\n   HWND */ int a;\n"))

    def test_python_windows_code_is_found(self):
        self.assertTrue(self.found("tools/x.py", "import winreg\n"))
        self.assertTrue(self.found("tools/x.py", 'if os.name == "nt":\n    pass\n'))
        self.assertTrue(self.found("tools/x.py", 'subprocess.run(["powershell", "-File", x])\n'))
        self.assertTrue(self.found("tools/x.py", 'd = os.environ["APPDATA"]\n'))
        self.assertTrue(self.found("tools/x.py", 'open(os.path.join(ROOT, "installer", "src", "Setup.cs"))\n'))
        self.assertTrue(self.found("tools/x.py", 'open("installer/build.ps1")\n'))

    def test_python_text_and_docs_do_not_count(self):
        self.assertFalse(self.found("tools/x.py", '"""Run on Windows: py -3 x.py (APPDATA)."""\n'
                                                  '# os.name == "nt" was here\nkeys = "56vu/6setup.exea87?"\n'
                                                  'ap.add_subparsers(dest="cmd")\n'))

    def test_windows_file_types(self):
        self.assertTrue(self.found("tools/x.ps1", ""))
        self.assertFalse(self.found("data/lexicon.txt", "HANDLE"))


class RulesTest(unittest.TestCase):
    def test_every_file_brought_in_has_a_rule_and_none_is_windows_only(self):
        with open(sync.LOCK, encoding="utf-8") as f:
            lock = json.load(f)
        for path in lock["files"]:
            self.assertIn(sync.rule_of(path)[0], (sync.TAKE, sync.CONVERT), path)

    def test_windows_parts_are_left_out(self):
        for path in ("cpp/tip/text_service.cpp", "cpp/server/engine_main.cpp", "installer/src/Settings.cs",
                     "cpp/build.cmd", "tools/release.ps1", "third_party/webview2/WebView2Loader.dll",
                     "cpp/tools/tsf_test.cpp", "cpp/tools/game_cases.txt",
                     "cpp/tools/compare_probe.txt", "icons/全英輸入.svg", "cpp/common/anim_image.cpp",
                     "cpp/tip/key_record.cpp", "cpp/tools/key_record_test.cpp", "tests/test_key_record.py",
                     "tests/test_backup_covers.py", "tests/test_installer_lists.py", "tests/test_settings_preview.py",
                     "tests/test_config_defaults.py", "icons/中日混打.svg", "tests/test_guard_auto_ask.py"):
            self.assertEqual(sync.rule_of(path)[0], sync.DROP, path)
        self.assertEqual(sync.rule_of("icons/中英混打.svg")[0], sync.TAKE)
        # the settings page is brought in as it is (macos/apps/settings.mm shows it), its test with it
        self.assertEqual(sync.rule_of("settings/ui/app.js")[0], sync.TAKE)
        self.assertEqual(sync.rule_of("tests/test_photo_frame.py")[0], sync.CONVERT)
        self.assertEqual(sync.ported_of("settings/ui/app.js")[0], "macos/apps/mac.js")
        self.assertEqual(sync.rule_of("cpp/tools/tsf_test.txt")[0], sync.CONVERT)
        # 日文's tools and the animated photos' header (#36, #56): built here (sz_ja, sz_jasession; macos/common)
        for path in ("cpp/tools/ja_tool.cpp", "cpp/tools/ja_session_test.cpp"):
            self.assertEqual(sync.rule_of(path)[0], sync.CONVERT, path)
        self.assertEqual(sync.rule_of("cpp/common/anim_image.h")[0], sync.TAKE)

    def test_macos_files_are_never_touched(self):
        for path in ("Makefile", "README.md", "CLAUDE.md", ".gitignore", "macos/ime/frontend.cpp", ".claude/x.json"):
            self.assertEqual(sync.rule_of(path)[0], sync.MAC, path)

    def test_files_brought_in_are_as_the_last_sync_wrote_them(self):
        # (a change by hand is lost at the next sync: changes go into the conversions or macos/ instead)
        with open(sync.LOCK, encoding="utf-8") as f:
            lock = json.load(f)
        edited = [p for p, sha in lock["files"].items() if sync.local_sha(p) != sha]
        self.assertEqual(edited, [])


if __name__ == "__main__":
    unittest.main()
