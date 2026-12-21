#!/usr/bin/env python3
"""Turns the upstream DualityIME (a Windows input method) into this macOS repository.

    git -C ../DualityIME pull          (bring the upstream clone up to date)
    make sync                          (= python3 macos/sync/sync_upstream.py)

    python3 macos/sync/sync_upstream.py [--upstream DIR] [--ref REF] [--dry-run] [--force] [--commit]

The upstream repository is read from its clone next to this one (../DualityIME; --upstream or
$DUALITYIME_UPSTREAM for another place) at one commit: --ref, by default what that clone has checked out.
Only committed files are read, never its working tree.

Every upstream file is sorted by RULES (the first rule whose pattern matches decides):
  take      copied as it is (and checked: no Windows code in it)
  convert   copied through the macOS conversions below, then checked the same way
  drop      Windows only (the TSF input method, its engine server, the installer, the WebView2 settings app,
            PowerShell and .cmd scripts...): not brought in
  mac       this repository has its own file there (README.md, .gitignore, .claude...): left alone
A file no rule sorts stops the sync: add a rule for it.

The conversions (no file is edited by hand afterwards: the next sync would overwrite it):
  C++     #if/#ifdef branches for Windows / MSVC / x86 removed (unifdef), the MSVC wide-character C runtime
          functions renamed to the macOS layer's (macos/engine/platform.h), backslash paths in wide strings
          turned into slashes, json.cpp's three file functions left to macos/engine/files.cpp, and sz_trace's
          Windows console and memory calls replaced
  Python  `if os.name == "nt"` branches resolved for macOS, the Windows tool paths and %APPDATA% turned into
          the macOS ones, and the tests that read a dropped Windows file removed (listed in the report)
  key scripts (cpp/tools/*.txt)  their options' paths with slashes, -Mode:--tsf (the Windows test window
          talking TSF itself) gone - a macOS text field always talks to the input method itself - and their
          PowerShell run line turned into the make e2e one
After converting, every file brought in is checked for Windows code (CHECKS): any left stops the sync with
the file and line, before anything is written. So does code naming a file not brought in, and a key script
only Windows can run (-Game, or one with no cases that nothing reads: a probe for Windows' sz_tsftest).

What the sync wrote is recorded in macos/sync/upstream.lock.json (the upstream commit, and each file's git
blob hash): a file brought in that was changed by hand since stops the next sync (--force overwrites it), and
a file upstream deleted is deleted here too.

The report lists the upstream commits brought in and, among the files not brought in, the ones the macOS
version mirrors by hand (PORTED: the TSF input method -> macos/ime/...): those changes are to be ported.

--dry-run   show what would change, write nothing
--force     overwrite files changed by hand; sync to a commit older than the last one
--commit    git commit the result ("sync: upstream <commit>")
"""
import argparse
import ast
import datetime
import hashlib
import io
import json
import os
import re
import shutil
import subprocess
import sys
import tokenize

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
LOCK = os.path.join(HERE, "upstream.lock.json")
LOCK_REL = "macos/sync/upstream.lock.json"

TAKE, CONVERT, DROP, MAC = "take", "convert", "drop", "mac"

# ---- the rules: (pattern, action, why). `*` within a folder, `**` across folders; the first match decides ----------

RULES = [
    # this repository's own files where upstream has its own
    ("README.md", MAC, "macOS README (upstream's describes the Windows setup; see PORTED)"),
    ("CLAUDE.md", MAC, "macOS working rules"),
    (".gitignore", MAC, "macOS build outputs"),
    (".gitattributes", MAC, "no CRLF scripts here"),
    (".claude/**", MAC, "upstream's Claude Code hooks call py -3 and PowerShell"),
    ("Makefile", MAC, "macOS build"),
    ("macos/**", MAC, "the macOS input method"),
    # the engine, its data and its tests: the same on every system
    ("VERSION", TAKE, "the version the macOS build carries too"),
    ("LICENSE*", TAKE, "upstream's licence, should it add one"),
    ("data/**", TAKE, "dictionary, models, OpenCC tables"),
    ("engine/**", CONVERT, "the Python engine: the reference the C++ one is compared with"),
    ("cpp/engine/**", CONVERT, "the C++ engine the input method runs"),
    ("cpp/tip/photo_frame.h", TAKE, "自訂外觀's photo frame sums (no Windows in it), read by sz_trace"),
    ("cpp/common/anim_image.h", TAKE, "自訂外觀's animated photos: the frames and the frame at a time (macOS's reader: "
                                      "macos/common/anim_image.mm, through ImageIO; upstream's .cpp reads with WIC)"),
    ("cpp/tools/trace.cpp", CONVERT, "sz_trace: tools/compare.py types into it"),
    ("cpp/tools/ja_tool.cpp", CONVERT, "sz_ja: 日文 conversion by the C++ engine (tools/ja_compare.py, tests/test_ja_bigram.py)"),
    ("cpp/tools/ja_session_test.cpp", CONVERT, "sz_jasession: the engine's 日文 requests without the pipe "
                                               "(tests/test_ja_session.py)"),
    ("cpp/tools/key_record_test.cpp", DROP, "Windows' shared key record (keys whose key-up went missing): none on macOS"),
    ("cpp/tools/ui_shot.cpp", DROP, "draws the TSF windows into pictures (macOS: macos/tests/preview.mm)"),
    ("cpp/tools/game_cases.txt", DROP, "遊戲中 Shift 交給遊戲 (-Game): Windows' game detection, none on macOS"),
    ("cpp/tools/compare_probe.txt", DROP, "probes typed into other Windows input methods (sz_tsftest --tip)"),
    ("cpp/tools/*.txt", CONVERT, "end-to-end key scripts: macos/tests/e2e.cpp runs them"),
    ("cpp/tools/*.json", TAKE, "...the settings, memory and dictionaries they start from"),
    ("cpp/tools/tsf_test.cpp", DROP, "types the key scripts into a Windows window (PORTED: macos/tests/e2e.cpp)"),
    ("cpp/tools/*.ps1", DROP, "PowerShell"),
    ("cpp/tip/**", DROP, "the TSF input method DLL (PORTED: macos/ime)"),
    ("cpp/server/**", DROP, "the Windows engine process and its named pipe (PORTED: macos/engine/host.cpp)"),
    ("cpp/common/**", DROP, "the named pipe"),
    ("cpp/**", DROP, "Visual Studio / CMake build scripts (the macOS build is the Makefile)"),
    ("installer/**", DROP, "setup.exe, the WinForms settings app, the updater, PowerShell install scripts"),
    ("third_party/webview2/**", DROP, "Microsoft's WebView2 DLLs"),
    ("settings/ui/**", TAKE, "the settings page: macos/apps/settings.mm shows it, macos/apps/mac.js fits it to macOS"),
    ("settings/**", DROP, "anything else beside the page (none today)"),
    ("docs/**", DROP, "the Windows development guide (macOS: macos/README.md)"),
    ("icons/中英混打.svg", TAKE, "the menu bar icon is drawn from it (macos/tools/make_icon.mm)"),
    ("icons/**", DROP, "the Windows language bar's other mode icons (macOS: one icon; the mode shows by the caret)"),
    # tests: the engine's; the ones for tools not brought in go with them
    ("tests/test_longrun.py", DROP, "tests tools/longrun.py"),
    ("tests/test_key_record.py", DROP, "tests Windows' shared key record (cpp/tip/key_record.cpp, not brought in)"),
    ("tests/test_backup_covers.py", DROP, "reads the Windows settings app's backup code (installer/src/Settings.cs; "
                                          "macOS: macos/apps/settings.mm)"),
    ("tests/test_installer_lists.py", DROP, "compares the Windows installer's file lists (installer/*.ps1; macOS: the "
                                            "Makefile copies all of data/)"),
    ("tests/test_settings_preview.py", DROP, "compares settings/ui/bridge.js with the Windows settings app's requests "
                                             "(macOS: macos/tests/test_helpers.py checks settings.mm's)"),
    ("tests/test_config_defaults.py", DROP, "reads the Windows settings app's defaults (macOS: macos/tests/"
                                            "test_helpers.py checks macos/apps/userdata.h's)"),
    ("tests/test_findings.py", DROP, "tests tools/findings.py"),
    ("tests/test_guard_auto_ask.py", DROP, "tests upstream's own Claude Code hook (.claude/hooks/guard_bash.py: this "
                                           "repository has its own .claude)"),
    ("tests/*.py", CONVERT, "engine tests"),
    ("tests/**", TAKE, "test data"),
    # tools: the cross-platform Python ones
    ("tools/*.ps1", DROP, "PowerShell"),
    ("tools/*.cs", DROP, "C# tests of the Windows setup and settings app"),
    ("tools/asus_diff.py", DROP, "types into the ASUS input method through TSF"),
    ("tools/key_latency_ab.py", DROP, "builds older revisions with cpp\\build.cmd"),
    ("tools/longrun.py", DROP, "upstream's Windows process watch for long runs"),
    ("tools/findings.py", DROP, "upstream's review bookkeeping (its hooks are not brought in)"),
    ("tools/make_icons.py", DROP, "makes the Windows .ico files"),
    ("tools/lm/bench/**", DROP, "an MSVC / AVX2 benchmark"),
    ("tools/**/*.py", CONVERT, "data, evaluation and model tools"),
    ("tools/**", TAKE, "tool data"),
]

# Files not brought in that the macOS version mirrors by hand: a change upstream is to be ported there.
PORTED = [
    ("cpp/tip/text_service.cpp", "macos/ime/frontend.cpp", "keys, the composition, what is shown"),
    ("cpp/tip/text_service.h", "macos/ime/frontend.h", ""),
    ("cpp/tip/ui.cpp", "macos/ime/panels.mm", "the candidate list, hints, symbol keyboard, quick fill"),
    ("cpp/tip/ui.h", "macos/ime/panels.h", ""),
    ("cpp/tip/appearance.*", "macos/ime/panels.mm", "自訂外觀"),
    ("cpp/tip/langbar.cpp", "macos/ime/controller.mm", "the 中／英 menu"),
    ("cpp/server/engine_main.cpp", "macos/engine/host.cpp", "the engine's requests and replies"),
    ("cpp/tools/tsf_test.cpp", "macos/tests/e2e.cpp", "the key script tokens"),
    ("cpp/tools/e2e.ps1", "macos/tests/e2e.cpp", "the case files' options"),
    ("tools/e2e_all.ps1", "macos/tests/e2e.cpp", ""),
    ("installer/src/Settings.cs", "macos/apps/settings.mm", "the settings page's requests (Backend)"),
    ("installer/src/Lookup.cs", "macos/apps/lookup.mm", "框選查詢"),
    ("settings/ui/**", "macos/apps/mac.js", "brought in as it is: check what macOS leaves out or words otherwise"),
    ("README.md", "README.md", "the user guide"),
    ("docs/development.md", "macos/README.md", "the development guide"),
    ("cpp/CMakeLists.txt", "Makefile", "the engine's source files"),
]

# ---- conversions ------------------------------------------------------------------------------------------------

# Windows / MSVC / x86-intrinsics macros: their #if branches go (SZ_LM_X86: lm_detail.h's AVX2 path, defined only
# under _M_X64 / _M_IX86). The engine's portable code is what is left: the scalar dot products on Apple silicon.
UNIFDEF_UNDEFINED = ["_WIN32", "_WIN64", "_MSC_VER", "_M_X64", "_M_AMD64", "_M_IX86", "_M_ARM64", "SZ_LM_X86"]

# MSVC's C runtime -> POSIX, or macos/engine/platform.h (force-included into every engine file)
CRT_RENAMES = {
    "_wfopen": "sz_fopen",
    "_wremove": "sz_wremove",
    "_wrename": "sz_wrename",
    "_wcsicmp": "sz_wcsicmp",
    "_fseeki64": "fseeko",
    "_ftelli64": "ftello",
}

# json.cpp's file functions: written for Windows (CreateDirectoryW, MoveFileExW, GetFileAttributesExW); the
# macOS ones are macos/engine/files.cpp
JSON_FILE_FUNCTIONS = ["read_file", "write_file_atomic", "file_mtime"]

# sz_trace (cpp/tools/trace.cpp): its Windows console and memory calls
TRACE_INCLUDES = ["crtdbg.h", "io.h", "fcntl.h", "windows.h", "psapi.h", "bcrypt.h", "objbase.h", "shellapi.h"]
TRACE_LINES = [
    r"_setmode\(.*\);.*",                        # (stdout is binary on macOS anyway)
    r"_CrtSetReport\w*\(.*\);.*",                # (MSVC debug-build reports)
    r"// \(debug builds: a failed check is printed instead of opening a window\)",
    r"CoInitializeEx\(.*\);.*",                   # (--anim: WIC's COM; macOS reads with ImageIO)
]
# --anim's file name: from the wide command line on Windows (argv is in the ANSI code page there); UTF-8 argv here
TRACE_WIDE_ARGV = (r"[ \t]*// \(the file's name from the wide command line[^\n]*\n[ \t]*int wargc = 0;\n"
                   r"[ \t]*LPWSTR\* wargv = CommandLineToArgvW\([^\n]*\n([ \t]*)std::wstring path = [^\n]*\n"
                   r"[ \t]*if \(wargv\) LocalFree\(wargv\);\n")
TRACE_RGBA_SHA1 = """static std::string rgba_sha1(const std::vector<uint8_t>& bgra) {
    std::vector<uint8_t> rgba(bgra.size());
    for (size_t i = 0; i + 3 < bgra.size(); i += 4) {
        int a = bgra[i + 3];
        auto un = [&](int c) { return static_cast<uint8_t>(a ? std::min(255, (c * 255 + a / 2) / a) : 0); };
        rgba[i] = un(bgra[i + 2]);
        rgba[i + 1] = un(bgra[i + 1]);
        rgba[i + 2] = un(bgra[i]);
        rgba[i + 3] = static_cast<uint8_t>(a);
    }
    unsigned char digest[CC_SHA1_DIGEST_LENGTH] = {};
    CC_SHA1(rgba.data(), static_cast<CC_LONG>(rgba.size()), digest);  // (CommonCrypto: Windows' BCryptHash)
    std::string hex;
    char b[3];
    for (unsigned char c : digest) {
        std::snprintf(b, sizeof b, "%02x", c);
        hex += b;
    }
    return hex;
}"""
TRACE_PRINT_MEMORY = """static void print_memory(const char* when) {
    sz_print_memory(when);  // (macos/engine/files.cpp: the resident size, from the Mach task info)
}"""

# Python: the Windows paths and folders the tools know, as they are on macOS
PY_REPLACE = [
    (r'"cpp", "build", "x64-Release", "(sz_\w+)\.exe"', r'"macos", "build", "\1"'),
    (r'\b(sz_\w+)\.exe\b', r'\1'),               # (in messages: "sz_ja.exe not built")
    (r'\(cpp\\\\build\.cmd\)', '(make trace)'),  # (how to build it, in messages)
    (r'os\.environ\.get\("APPDATA"\) or os\.path\.expanduser\("~"\)',
     'os.path.expanduser("~/Library/Application Support")'),
    (r'os\.path\.join\(os\.environ\.get\("APPDATA", ""\), "DualityIME"\)',
     'os.path.expanduser("~/Library/Application Support/DualityIME")'),
    # a process of its own that outlives its parent: Windows' new process group is a new session here
    (r'(?m)^[ \t]*flags = getattr\(subprocess, "CREATE_NEW_PROCESS_GROUP", 0\)\n', ''),
    (r'\bcreationflags=flags\b', 'start_new_session=True'),
]

# Files not brought in: a test reading one of them is removed here; other code naming one stops the sync
DROPPED_PATH_MARKS = ["installer/", "cpp/tip/text_service", "cpp/tip/ui.",
                      "cpp/server/", "third_party/webview2", ".ps1", ".cmd\"", "\"installer\""]


def cpp_unifdef(path, text):
    args = ["unifdef", "-B"] + ["-U" + m for m in UNIFDEF_UNDEFINED]
    p = subprocess.run(args, input=text.encode("utf-8"), capture_output=True)
    if p.returncode not in (0, 1):  # (0: unchanged, 1: changed)
        raise ConvertError(path, "unifdef: " + p.stderr.decode("utf-8", "replace").strip())
    return p.stdout.decode("utf-8")


def cpp_crt_names(path, text):
    for old, new in CRT_RENAMES.items():
        text = re.sub(r"\b%s(?=\s*\()" % re.escape(old), new, text)
    return text


WIDE_LITERAL = re.compile(r'L"(?:[^"\\\n]|\\.)*"|L\'(?:[^\'\\\n]|\\.)\'')


def cpp_wide_paths(path, text):
    # L"\\lexicon.txt" -> L"/lexicon.txt", L"\\/" -> L"/", L'\\' -> L'/' (the engine's wide strings are paths)
    def fix(m):
        s = m.group(0)
        if "\\\\" not in s:
            return s
        quote, body = s[1], s[2:-1].replace("\\\\", "/")
        while "//" in body:
            body = body.replace("//", "/")
        return "L" + quote + body + quote
    return WIDE_LITERAL.sub(fix, text)


def find_function(text, name):
    """(start, end) of the definition of function `name` (its signature on one line, at the line's start), the
    blank line after it included; None if there is none."""
    m = re.search(r"^[A-Za-z_][^\n;{}()]*\b%s\([^\n;{}]*\)\s*(?:const\s*)?\{[ \t]*\n" % re.escape(name), text, re.M)
    if not m:
        return None
    i, depth = m.end(), 1
    while depth and i < len(text):
        c = text[i]
        if c in "\"'":  # (a string or character: braces in it do not count)
            j = i + 1
            while j < len(text) and text[j] != c:
                j += 2 if text[j] == "\\" else 1
            i = j + 1
            continue
        if text.startswith("//", i):
            i = text.find("\n", i)
            continue
        if text.startswith("/*", i):
            i = text.find("*/", i) + 2
            continue
        depth += (c == "{") - (c == "}")
        i += 1
    if depth:
        return None
    if text[i:i + 1] == "\n":
        i += 1
    if text[i:i + 1] == "\n":
        i += 1
    return m.start(), i


def cpp_json_files(path, text):
    for name in JSON_FILE_FUNCTIONS:
        span = find_function(text, name)
        if not span:
            raise ConvertError(path, f"no definition of {name}() to leave to macos/engine/files.cpp")
        text = text[:span[0]] + text[span[1]:]
    return text


def cpp_trace(path, text):
    text = re.sub(r"^#ifndef NOMINMAX\n#define NOMINMAX\n#endif\n", "", text, flags=re.M)
    for inc in TRACE_INCLUDES:
        text = re.sub(r"^#include <%s>[^\n]*\n" % re.escape(inc), "", text, flags=re.M)
    for line in TRACE_LINES:
        text = re.sub(r"^[ \t]*%s\n" % line, "", text, flags=re.M)
    span = find_function(text, "print_memory")
    if not span:
        raise ConvertError(path, "no print_memory() to replace")
    text = text[:span[0]] + TRACE_PRINT_MEMORY + "\n\n" + text[span[1]:]
    if "rgba_sha1" in text:  # (--anim, #56)
        span = find_function(text, "rgba_sha1")
        if not span:
            raise ConvertError(path, "no rgba_sha1() to replace")
        text = text[:span[0]] + TRACE_RGBA_SHA1 + "\n\n" + text[span[1]:]
        text, n = re.subn(TRACE_WIDE_ARGV, r"\1std::wstring path = widen(argv[2]);\n", text)
        if n != 1:
            raise ConvertError(path, "--anim: the file name from the wide command line was not found")
        text = re.sub(r"^(#include <vector>\n)", r"\1\n#include <CommonCrypto/CommonDigest.h>\n", text, count=1,
                      flags=re.M)
    return re.sub(r"(#include [^\n]*\n)\n{2,}(?=#include)", r"\1\n", text)  # (the gap the headers left)


def py_platform_branches(path, text):
    """`if os.name == "nt": A else: B` -> B; `if os.name != "nt": A else: B` -> A (by indentation)."""
    lines = text.split("\n")
    out, i = [], 0
    cond = re.compile(r'^(\s*)if (os\.name ([!=])= "nt"|sys\.platform ([!=])= "win32"):\s*(#.*)?$')
    while i < len(lines):
        m = cond.match(lines[i])
        if not m:
            out.append(lines[i])
            i += 1
            continue
        indent, windows = m.group(1), (m.group(3) or m.group(4)) == "="

        def block(k):  # lines of the block starting at k (indented deeper than `indent`)
            j = k
            while j < len(lines) and (not lines[j].strip() or
                                      (len(lines[j]) - len(lines[j].lstrip())) > len(indent)):
                j += 1
            while j > k and not lines[j - 1].strip():  # (blank lines after it belong to what follows)
                j -= 1
            return j
        body_end = block(i + 1)
        if_body = lines[i + 1:body_end]
        else_body, end = [], body_end
        if end < len(lines) and re.match(r"^%selse:\s*(#.*)?$" % re.escape(indent), lines[end]):
            else_end = block(end + 1)
            else_body, end = lines[end + 1:else_end], else_end
        elif end < len(lines) and lines[end].startswith(indent + "elif "):
            raise ConvertError(path, f"line {i + 1}: an elif after the Windows test (resolve it by hand)")
        kept = else_body if windows else if_body
        if any(ln.strip() for ln in kept):
            first = next(ln for ln in kept if ln.strip())
            step = len(first) - len(first.lstrip()) - len(indent)  # (the block's own indentation, taken off)
            out.extend(ln[step:] if ln.strip() else ln for ln in kept)
        i = end
    return "\n".join(out)


def py_replace(path, text):
    for pattern, repl in PY_REPLACE:
        text = re.sub(pattern, repl, text)
    return text


def py_drop_dropped_tests(path, text):
    """A test method reading a file not brought in (the Windows installer's scripts, the settings app) is removed,
    with its decorators, the comment lines right above it and the blank line after it: its subject is not part of
    this repository. Listed in the report."""
    if not os.path.basename(path).startswith("test_"):
        return text
    tree = ast.parse(text)
    lines = text.split("\n")
    code = code_of_py(text).split("\n")  # (what the test reads, not what its comments mention)
    spans = []
    for node in ast.walk(tree):
        if isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef)) and node.name.startswith("test"):
            if any(m in "\n".join(code[node.lineno - 1:node.end_lineno]) for m in DROPPED_PATH_MARKS):
                start = min([d.lineno for d in node.decorator_list] + [node.lineno]) - 1
                while start and lines[start - 1].startswith(" " * node.col_offset + "#"):
                    start -= 1
                spans.append((start, node.end_lineno, node.name))
    kept = []
    for span in sorted(spans):  # (a test inside one removed already goes with it)
        if not kept or span[0] >= kept[-1][1]:
            kept.append(span)
    for start, end, name in reversed(kept):
        if end < len(lines) and not lines[end].strip():
            end += 1
        del lines[start:end]
    out = "\n".join(lines)
    try:
        ast.parse(out)
    except SyntaxError as e:
        raise ConvertError(path, f"without the tests that read a Windows file ({', '.join(s[2] for s in kept)}) line "
                                 f"{e.lineno} breaks (a class with nothing else in it?): sort it out here")
    DROPPED_TESTS.extend(f"{path}: {name}" for _, _, name in kept)
    return out


DROPPED_TESTS = []


def txt_e2e_args(path, text):
    """A key script's options (`# e2e-args: -Config cpp\\tools\\x.json`, read by macos/tests/e2e.cpp): the paths
    with slashes, and -Mode:--tsf (the Windows test window talking TSF itself, not through the IMM32 layer) gone,
    a macOS text field always does that; a line left with no option goes too."""
    out = []
    for line in text.split("\n"):
        m = re.match(r"(#\s*e2e-args:)(.*)$", line)
        if m:
            args = [a.replace("\\", "/") for a in m.group(2).split() if a != "-Mode:--tsf"]
            if not args:
                continue
            line = m.group(1) + " " + " ".join(args)
        out.append(line)
    return "\n".join(out)


def txt_run_line(path, text):
    """A key script's own run line, `#   powershell ... -File cpp\\tools\\e2e.ps1 cpp\\tools\\x.txt -Config ...`, as
    it runs here: `#   make e2e E2E=cpp/tools/x.txt` (macos/tests/e2e.cpp takes the options from e2e-args)."""
    return re.sub(r"(?m)^#([ \t]+)powershell[ \t][^\n]*?\be2e\.ps1[ \t]+(\S+)[^\n]*$",
                  lambda m: "#" + m.group(1) + "make e2e E2E=" + m.group(2).replace("\\", "/"), text)


# cpp/engine/ja_bigram.cpp's file reader (CreateFileW, ReadFile), the C runtime's way
JA_BIGRAM_READ_FILE = """bool read_file(const std::wstring& path, std::vector<uint8_t>& out) {
    std::FILE* f = sz_fopen(path.c_str(), L"rb");  // (macos/engine/platform.h)
    if (!f) return false;
    bool ok = std::fseek(f, 0, SEEK_END) == 0;
    long long size = ok ? static_cast<long long>(ftello(f)) : -1;
    ok = ok && size >= 0 && size < (1ll << 31) && std::fseek(f, 0, SEEK_SET) == 0;
    if (ok) {
        out.resize(static_cast<size_t>(size));
        ok = out.empty() || std::fread(out.data(), 1, out.size(), f) == out.size();
    }
    std::fclose(f);
    return ok;
}"""


def cpp_ja_bigram(path, text):
    text = re.sub(r"^#include <windows\.h>\n\n?", "#include <cstdio>\n\n", text, count=1, flags=re.M)
    span = find_function(text, "read_file")
    if not span:
        raise ConvertError(path, "no read_file() to replace")
    return text[:span[0]] + JA_BIGRAM_READ_FILE + "\n\n" + text[span[1]:]


# a tool's wmain (the command line in UTF-16): main here, its arguments widened as sz_trace's widen() does (the
# engine's paths are UTF-16 units in wchar_t)
WMAIN = "int wmain(int argc, wchar_t** argv) {"
WMAIN_SHIM = """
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
"""


def cpp_wmain(path, text):
    if WMAIN not in text:
        raise ConvertError(path, "no wmain to call from main")
    text = re.sub(r"^#include <windows\.h>\n\n?", "", text, count=1, flags=re.M)
    if '#include "util.h"' not in text:
        text = re.sub(r'^(#include "[^"]+"\n)(?![\s\S]*^#include ")', r'\1#include "util.h"\n', text, count=1,
                      flags=re.M)
    if "#include <vector>" not in text:
        text = text.replace("#include <string>\n", "#include <string>\n#include <vector>\n", 1)
    return text.replace(WMAIN, "static " + WMAIN, 1).rstrip("\n") + "\n" + WMAIN_SHIM


# the conversions of each converted file, by pattern (all that match, in order)
CPP_STEPS = [cpp_unifdef, cpp_crt_names, cpp_wide_paths]
TRANSFORMS = [
    *[(f"cpp/**/*.{ext}", CPP_STEPS) for ext in ("cpp", "cc", "h", "hpp", "inl")],
    ("cpp/engine/json.cpp", [cpp_json_files]),
    ("cpp/engine/ja_bigram.cpp", [cpp_ja_bigram]),
    ("cpp/tools/trace.cpp", [cpp_trace]),
    ("cpp/tools/ja_tool.cpp", [cpp_wmain]),
    ("cpp/tools/ja_session_test.cpp", [cpp_wmain]),
    ("cpp/tools/*.txt", [txt_e2e_args, txt_run_line]),
    ("**/*.py", [py_platform_branches, py_replace, py_drop_dropped_tests]),
]

# ---- the check: no Windows code in what is brought in ---------------------------------------------------------------

CPP_CHECKS = [
    (r"#\s*include\s*<(windows|winbase|winuser|winnt|shlobj|shellapi|shlwapi|msctf|imm|intrin|immintrin|psapi|"
     r"crtdbg|io|sddl|dwmapi|wincodec|windowsx|InputScope|objbase|comdef|atlbase)\.h>", "a Windows / MSVC header"),
    (r"#\s*include\s*<wrl/", "a Windows Runtime header"),
    (r"\b(_WIN32|_WIN64|_MSC_VER|_M_X64|_M_AMD64|_M_IX86|_M_ARM64|WINAPI|CALLBACK|STDMETHODIMP|HRESULT|HANDLE|HWND|"
     r"HMODULE|HINSTANCE|HKEY|DWORD|LPWSTR|LPCWSTR|LPARAM|WPARAM|COLORREF|BSTR|VARIANT)\b", "a Windows type or macro"),
    (r"\b_w[a-z]+\s*\(", "an MSVC wide-character C runtime function"),
    (r"\b_[a-z]+i64\s*\(", "an MSVC 64-bit C runtime function"),
    (r"\b_(setmode|fileno|O_BINARY|Crt\w+|stricmp|strnicmp|access|getcwd|mkdir|unlink)\b", "an MSVC C runtime name"),
    (r"\b(MultiByteToWideChar|WideCharToMultiByte|GetModuleFileNameW?|SHGetKnownFolderPath|CreateFileW|"
     r"CreateDirectoryW|MoveFileExW|GetFileAttributes\w*|Reg(Open|Get|Set|Query|Enum)\w*|CoCreateInstance|"
     r"GetTickCount\w*|QueryPerformance\w+|Sleep|__cpuid\w*|_xgetbv|_mm\d*_\w+)\b", "a Windows / MSVC function"),
    (r'L"[^"\n]*\\\\', "a backslash path"),
]
PY_CHECKS = [
    (r"\b(winreg|_winreg|msvcrt|windll|WinDLL|oledll)\b", "a Windows-only module"),
    (r'os\.name\s*[!=]=\s*["\']nt["\']', "a Windows branch (os.name)"),
    (r'sys\.platform\s*[!=]=\s*["\']win32["\']|sys\.platform\.startswith\(["\']win', "a Windows branch (sys.platform)"),
    (r"\bos\.startfile\b|\bCREATE_NO_WINDOW\b|\bcreationflags\b|\bSTARTUPINFO\b", "a Windows process call"),
    (r'["\'](powershell|pwsh|taskkill|regsvr32|wmic)(\.exe)?["\']|["\']cmd(\.exe)?["\']\s*,\s*["\']/[ck]["\']',
     "a Windows program"),
    (r"\b(APPDATA|LOCALAPPDATA|PROGRAMFILES|USERPROFILE)\b", "a Windows folder variable"),
    (r"x64-Release|x86-Release|\b(sz_trace|sz_tsftest|DualityIMEEngine|settings|lookup)\.exe\b|"
     r"DualityIME(32|64)\.dll", "a Windows build output"),
    ("|".join(re.escape(m) for m in DROPPED_PATH_MARKS), "a Windows file not brought in"),
]
# the key scripts (cpp/tools/*.txt) are checked for these too, and for having cases (" => ") at all
KEY_SCRIPT_CHECKS = [
    (r"^#\s*e2e-args:.*(?<!\S)-Game\b", "a Windows-only key script (-Game: Windows' game detection)"),
]


def code_of_cpp(text):
    """The text with comments blanked out (strings kept), lines kept in place."""
    out, i, n = [], 0, len(text)
    while i < n:
        c = text[i]
        if c in "\"'":
            j = i + 1
            while j < n and text[j] != c and text[j] != "\n":
                j += 2 if text[j] == "\\" else 1
            out.append(text[i:j + 1])
            i = j + 1
        elif text.startswith("//", i):
            j = text.find("\n", i)
            j = n if j < 0 else j
            i = j
        elif text.startswith("/*", i):
            j = text.find("*/", i + 2)
            j = n if j < 0 else j + 2
            out.append("\n" * text.count("\n", i, j))
            i = j
        else:
            out.append(c)
            i += 1
    return "".join(out)


def code_of_py(text):
    """The text with comments and docstrings blanked out, lines kept in place."""
    lines = text.split("\n")
    try:
        toks = list(tokenize.generate_tokens(io.StringIO(text).readline))
    except (tokenize.TokenError, SyntaxError):
        return text
    blank = []
    prev = tokenize.NEWLINE  # (the last token that counts: comments and line breaks inside brackets do not)
    for t in toks:
        if t.type == tokenize.COMMENT:
            blank.append((t.start, t.end))
            continue
        if t.type == tokenize.NL:
            continue
        if t.type == tokenize.STRING and prev in (tokenize.NEWLINE, tokenize.INDENT, tokenize.DEDENT):
            blank.append((t.start, t.end))  # (a string standing alone as a statement: a docstring)
        prev = t.type
    for (r0, c0), (r1, c1) in reversed(blank):
        if r0 == r1:
            ln = lines[r0 - 1]
            lines[r0 - 1] = ln[:c0] + " " * (c1 - c0) + ln[c1:]
        else:
            lines[r0 - 1] = lines[r0 - 1][:c0]
            for r in range(r0, r1 - 1):
                lines[r] = ""
            lines[r1 - 1] = " " * c1 + lines[r1 - 1][c1:]
    return "\n".join(lines)


def windows_left(path, data):
    """[(line, what, text)] of Windows code left in a file brought in."""
    if matches("cpp/tools/*.txt", path):
        return [(n, what, line.strip()) for n, line in enumerate(data.decode("utf-8").split("\n"), 1)
                for pattern, what in KEY_SCRIPT_CHECKS if re.search(pattern, line)]
    if path.endswith((".cpp", ".h", ".hpp", ".cc", ".mm", ".c")):
        checks, code = CPP_CHECKS, code_of_cpp(data.decode("utf-8"))
    elif path.endswith(".py"):
        checks, code = PY_CHECKS, code_of_py(data.decode("utf-8"))
    elif path.endswith((".ps1", ".cmd", ".bat", ".cs", ".dll", ".exe", ".rc", ".def", ".ico", ".manifest")):
        return [(0, "a Windows file type", path)]
    else:
        return []
    found = []
    for n, line in enumerate(code.split("\n"), 1):
        for pattern, what in checks:
            if re.search(pattern, line):
                found.append((n, what, line.strip()))
    return found


def unread_probes(files):
    """Of {path: data} brought in, the key scripts with no cases (" => ") that no code reads: probes typed into
    other Windows input methods through sz_tsftest, nothing for macos/tests/e2e.cpp to check. (One a tool reads
    stays: tools/autocorrect_eval.py takes cpp/tools/mixed_cases.txt's keys.)"""
    code = [data for path, data in files.items() if path.endswith((".py", ".cpp", ".h"))]
    return [f"{path}: a key script with no cases that nothing here reads (a probe for Windows' sz_tsftest?)"
            for path, data in sorted(files.items()) if matches("cpp/tools/*.txt", path) and b" => " not in data
            and not any(os.path.basename(path).encode() in c for c in code)]


# ---- reading upstream -------------------------------------------------------------------------------------------

class ConvertError(Exception):
    def __init__(self, path, why):
        super().__init__(f"{path}: {why}")


def git(repo, *args, check=True):
    p = subprocess.run(["git", "-C", repo, *args], capture_output=True)
    if check and p.returncode != 0:
        sys.exit(f"git {' '.join(args)} ({repo}): {p.stderr.decode('utf-8', 'replace').strip()}")
    return p.stdout.decode("utf-8", "replace").strip() if p.returncode == 0 else None


class Blobs:
    """git cat-file --batch: the contents of many objects through one process."""

    def __init__(self, repo):
        self.p = subprocess.Popen(["git", "-C", repo, "cat-file", "--batch"], stdin=subprocess.PIPE,
                                  stdout=subprocess.PIPE)

    def read(self, sha):
        self.p.stdin.write(sha.encode() + b"\n")
        self.p.stdin.flush()
        header = self.p.stdout.readline().split()
        if len(header) != 3 or header[1] != b"blob":
            raise SystemExit(f"git cat-file: {sha}: {header}")
        data = self.p.stdout.read(int(header[2]))
        self.p.stdout.read(1)
        return data

    def close(self):
        self.p.stdin.close()
        self.p.wait()


def upstream_tree(repo, commit):
    """{path: (mode, blob sha)} of the commit."""
    out = subprocess.run(["git", "-C", repo, "ls-tree", "-r", "-z", "--full-tree", commit], capture_output=True,
                         check=True).stdout.decode("utf-8")
    tree = {}
    for entry in filter(None, out.split("\0")):
        meta, path = entry.split("\t", 1)
        mode, kind, sha = meta.split()
        if kind != "blob" or mode == "120000":
            sys.exit(f"upstream {path}: a {'link' if mode == '120000' else kind}: add handling for it")
        tree[path] = (mode, sha)
    return tree


def blob_sha(data):
    return hashlib.sha1(b"blob %d\0" % len(data) + data).hexdigest()


GLOBS = {}


def matches(pattern, path):
    rx = GLOBS.get(pattern)
    if rx is None:
        out, i = "", 0
        while i < len(pattern):
            if pattern.startswith("**/", i):
                out, i = out + "(?:.*/)?", i + 3
            elif pattern.startswith("**", i):
                out, i = out + ".*", i + 2
            elif pattern[i] == "*":
                out, i = out + "[^/]*", i + 1
            elif pattern[i] == "?":
                out, i = out + "[^/]", i + 1
            else:
                out, i = out + re.escape(pattern[i]), i + 1
        rx = GLOBS[pattern] = re.compile(out + r"\Z")
    return rx.match(path) is not None


def rule_of(path):
    for pattern, action, why in RULES:
        if matches(pattern, path):
            return action, why
    return None, None


def ported_of(path):
    for pattern, mac, what in PORTED:
        if matches(pattern, path):
            return mac, what
    return None


def convert(path, data):
    text = data.decode("utf-8")
    for pattern, steps in TRANSFORMS:
        if matches(pattern, path):
            for step in steps:
                text = step(path, text)
    return text.encode("utf-8")


# ---- the sync ---------------------------------------------------------------------------------------------------

def load_lock():
    if not os.path.exists(LOCK):
        return None
    with open(LOCK, encoding="utf-8") as f:
        return json.load(f)


def local_sha(path):
    full = os.path.join(ROOT, path)
    if not os.path.isfile(full):
        return None
    with open(full, "rb") as f:
        return blob_sha(f.read())


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--upstream", default=os.environ.get("DUALITYIME_UPSTREAM") or os.path.join(ROOT, "..",
                                                                                                "DualityIME"))
    ap.add_argument("--ref", default="HEAD")
    ap.add_argument("--dry-run", action="store_true")
    ap.add_argument("--force", action="store_true")
    ap.add_argument("--commit", action="store_true")
    args = ap.parse_args(argv)
    up = os.path.abspath(args.upstream)
    if git(up, "rev-parse", "--git-dir", check=False) is None:
        sys.exit(f"no upstream clone at {up}: git clone https://github.com/kenny824319/DualityIME.git {up}")
    if shutil.which("unifdef") is None:
        sys.exit("unifdef not found (it comes with the Xcode command line tools: xcode-select --install)")
    commit = git(up, "rev-parse", "--verify", args.ref + "^{commit}")
    branch = git(up, "rev-parse", "--abbrev-ref", args.ref, check=False) or args.ref
    url = git(up, "remote", "get-url", "origin", check=False) or up
    if git(up, "status", "--porcelain", "--untracked-files=no"):
        print(f"note: {up} has uncommitted changes: they are not brought in (only commit {commit[:7]} is)")

    lock = load_lock()
    old_commit = lock["upstream"]["commit"] if lock else None
    if old_commit and old_commit != commit:
        if git(up, "cat-file", "-e", old_commit + "^{commit}", check=False) is None:
            print(f"note: the last synced commit {old_commit[:7]} is not in {up} (fetch it for the report)")
            old_commit = None
        elif subprocess.run(["git", "-C", up, "merge-base", "--is-ancestor", old_commit, commit]).returncode != 0 \
                and not args.force:
            sys.exit(f"{commit[:7]} does not contain the last synced {old_commit[:7]}: an older commit, or another "
                     "branch? (--force syncs to it anyway)")
    if old_commit is None:  # (the first sync: this repository was forked from upstream; the fork point is the base)
        old_commit = git(ROOT, "merge-base", "HEAD", commit, check=False) if git(
            ROOT, "cat-file", "-e", commit + "^{commit}", check=False) is not None else None

    tree = upstream_tree(up, commit)
    unsorted = [p for p in tree if rule_of(p)[0] is None]
    if unsorted:
        sys.exit("upstream files no rule sorts (add them to RULES in macos/sync/sync_upstream.py):\n  " +
                 "\n  ".join(sorted(unsorted)))

    # what each file brought in becomes
    blobs = Blobs(up)
    wanted, problems, counts = {}, [], {TAKE: 0, CONVERT: 0, DROP: 0, MAC: 0}
    try:
        for path in sorted(tree):
            action, _ = rule_of(path)
            counts[action] += 1
            if action in (DROP, MAC):
                continue
            data = blobs.read(tree[path][1])
            if action == CONVERT:
                try:
                    data = convert(path, data)
                except ConvertError as e:
                    problems.append(str(e))
                    continue
            for line, what, text in windows_left(path, data):
                problems.append(f"{path}:{line}: {what}: {text[:120]}")
            wanted[path] = (data, tree[path][0])
    finally:
        blobs.close()
    problems += unread_probes({path: data for path, (data, _) in wanted.items()})
    if problems:
        sys.exit("Windows code would be left in what is brought in; nothing was written. Teach the conversions "
                 "(TRANSFORMS in macos/sync/sync_upstream.py) or change the rules:\n  " + "\n  ".join(problems))

    # what changes here
    before = lock["files"] if lock else {}
    edited = [p for p, sha in before.items() if local_sha(p) not in (sha, None)]
    if edited and not args.force:
        sys.exit("files brought in by the last sync were changed here by hand (they are upstream's: change the "
                 "conversions or the macOS files instead; --force overwrites them):\n  " + "\n  ".join(edited))
    writes = []
    for path, (data, mode) in wanted.items():
        if local_sha(path) != blob_sha(data) or (os.path.exists(os.path.join(ROOT, path)) and
                                                 bool(os.stat(os.path.join(ROOT, path)).st_mode & 0o111) !=
                                                 (mode == "100755")):
            writes.append(path)
    gone = set(before) - set(wanted)
    if not lock:  # (the first sync: upstream's files here that are not brought in go too - the Windows code)
        tracked = set(filter(None, (git(ROOT, "ls-files", "-z") or "").split("\0")))
        old_tree = upstream_tree(up, old_commit) if old_commit else {}
        gone |= {p for p in tracked & (set(tree) | set(old_tree)) if p not in wanted}
    gone = sorted(p for p in gone if os.path.exists(os.path.join(ROOT, p)) and rule_of(p)[0] != MAC)

    # the report
    print(f"upstream: {url} {branch} {commit[:7]} (version {wanted.get('VERSION', (b'?',))[0].decode().strip()})")
    print(f"files: {counts[TAKE]} taken, {counts[CONVERT]} converted, {counts[DROP]} Windows-only left out, "
          f"{counts[MAC]} kept as macOS's own")
    if old_commit and old_commit != commit:
        log = git(up, "log", "--reverse", "--format=%h %s", f"{old_commit}..{commit}", check=False) or ""
        print(f"\nupstream commits since {old_commit[:7]}:")
        for line in log.splitlines():
            print("  " + line[:160])
        changed = (git(up, "diff", "--name-only", old_commit, commit, check=False) or "").splitlines()
        todo = []
        for path in changed:
            action, _ = rule_of(path)
            port = ported_of(path)
            if port:  # (not brought in and mirrored here, or brought in with something here to check)
                stat = git(up, "diff", "--numstat", old_commit, commit, "--", path, check=False) or ""
                plus_minus = "+%s -%s" % tuple(stat.split()[:2]) if stat else ""
                todo.append(f"  {path} ({plus_minus}) -> {port[0]}" + (f"  [{port[1]}]" if port[1] else ""))
        if todo:
            print("\nto port by hand (upstream changed what the macOS version mirrors):")
            print("\n".join(todo))
            shown = os.path.relpath(up, ROOT)
            shown = shown if shown.count("..") <= 1 else up  # (next to this repository: ../DualityIME)
            print(f"  see: git -C {shown} diff {old_commit[:7]} {commit[:7]} -- <file>")
    if DROPPED_TESTS:
        print("\ntests left out here (they read a Windows file):")
        for t in DROPPED_TESTS:
            print("  " + t)
    print(f"\n{len(writes)} files to write, {len(gone)} to delete" + (" (dry run: nothing changed)" if args.dry_run
                                                                       else ""))
    for path in writes[:40]:
        print(("  new     " if not os.path.exists(os.path.join(ROOT, path)) else "  update  ") + path)
    if len(writes) > 40:
        print(f"  ... and {len(writes) - 40} more")
    for path in gone[:40]:
        print("  delete  " + path)
    if len(gone) > 40:
        print(f"  ... and {len(gone) - 40} more")
    if args.dry_run:
        return 0

    for path in writes:
        data, mode = wanted[path]
        full = os.path.join(ROOT, path)
        os.makedirs(os.path.dirname(full), exist_ok=True)
        tmp = full + ".sync-tmp"
        with open(tmp, "wb") as f:
            f.write(data)
        os.chmod(tmp, 0o755 if mode == "100755" else 0o644)
        os.replace(tmp, full)
    for path in gone:
        os.remove(os.path.join(ROOT, path))
        d = os.path.dirname(os.path.join(ROOT, path))
        while d != ROOT and os.path.isdir(d) and not os.listdir(d):
            os.rmdir(d)
            d = os.path.dirname(d)
    new_lock = {
        "upstream": {"url": url, "ref": branch, "commit": commit,
                     "version": wanted["VERSION"][0].decode().strip() if "VERSION" in wanted else "",
                     "date": git(up, "show", "-s", "--format=%cI", commit)},
        "synced": datetime.date.today().isoformat(),
        "files": {path: blob_sha(data) for path, (data, _) in sorted(wanted.items())},
    }
    with open(LOCK + ".tmp", "w", encoding="utf-8", newline="\n") as f:
        json.dump(new_lock, f, ensure_ascii=False, indent=1)
        f.write("\n")
    os.replace(LOCK + ".tmp", LOCK)
    print(f"\nsynced to {commit[:7]}. Next: make check (build, engine tests, Python/C++ comparison, end-to-end cases)")

    if args.commit:
        subprocess.run(["git", "-C", ROOT, "add", "-A", "--", *wanted.keys(), *gone, LOCK_REL], check=True)
        if subprocess.run(["git", "-C", ROOT, "diff", "--cached", "--quiet"]).returncode == 0:
            print("nothing to commit")
            return 0
        log = git(up, "log", "--reverse", "--format=%h %s", f"{old_commit}..{commit}", check=False) \
            if old_commit and old_commit != commit else ""
        message = f"sync: upstream {commit[:7]} ({new_lock['upstream']['version']})\n\n" + (log or "") + "\n"
        subprocess.run(["git", "-C", ROOT, "commit", "-q", "-F", "-"], input=message.encode("utf-8"), check=True)
        print("committed: " + git(ROOT, "log", "-1", "--format=%h %s"))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
