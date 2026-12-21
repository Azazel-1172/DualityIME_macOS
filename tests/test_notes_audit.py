"""tools/notes_audit.py: release notes for users pass with brackets and long lines (the commit message's rules are not
theirs, /code-review high findings #305), and are still refused for what the privacy audit refuses everywhere. Uses the
audit's own rules (.claude/hooks/privacy_audit.py, in the private repo): skipped without it, and saying so."""
import importlib
import os
import sys
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path[:0] = [os.path.join(ROOT, "tools"), os.path.join(ROOT, ".claude", "hooks")]
try:
    audit = importlib.import_module("privacy_audit")
except ImportError:
    audit = None
import notes_audit  # noqa: E402

NOTES = """## 3.9.0 重點

### 新功能
- 打了左括號後按 Tab 補上右括號（組字區裡有沒配對的左括號時，補字提示顯示對應的右括號，和其他補字提示同時出現時照原本的順序）

### 問題修正
- 單打「齁」會變成英文 c.
"""


@unittest.skipIf(audit is None, "no .claude/hooks/privacy_audit.py (the private repo): the notes' rules are its rules")
class NotesAuditTest(unittest.TestCase):
    def found(self, text):
        return notes_audit.notes_findings(text, audit, [])

    def test_notes_with_brackets_and_long_lines_pass(self):
        self.assertTrue(any(len(line) > audit.MAX_ITEM for line in NOTES.splitlines()))
        self.assertEqual(self.found(NOTES), [])

    def test_an_email_is_refused(self):
        # (example.org is allowed: samples; written in two parts, as the account path below, so the commit's own audit
        # does not refuse this test of it)
        self.assertTrue(self.found(NOTES + "- 寫信給 someone@" + "mail.invalid\n"))

    def test_an_attribution_line_is_refused(self):
        self.assertTrue(self.found(NOTES + "\nCo-Authored-By: someone\n"))

    def test_a_place_is_refused_but_not_when_quoted_as_typed(self):
        self.assertTrue(self.found(NOTES + "- 在公" + "司的電腦上修好\n"))  # (two parts: the commit's audit, as above)
        self.assertEqual(self.found(NOTES + "- 「公司」打成「攻勢」的問題\n"), [])

    def test_an_account_path_is_refused(self):
        self.assertTrue(self.found(NOTES + "- 檔案在 C:\\Users\\" + "someone\\AppData\n"))

    def test_notes_not_in_utf8_are_refused(self):
        """(UTF-16 - PowerShell 5.1's Out-File - passed every rule as NULs between the characters: findings #314)"""
        import subprocess
        import tempfile
        text = NOTES + "- 檔案在 C:\\Users\\" + "someone\\AppData\n"
        script = os.path.join(ROOT, "tools", "notes_audit.py")
        for encoding, refused in (("utf-8", True), ("utf-8-sig", True), ("utf-16", True), ("cp950", True)):
            with tempfile.NamedTemporaryFile("wb", suffix=".md", delete=False) as f:
                f.write(text.encode(encoding))
            try:
                code = subprocess.run([sys.executable, script, f.name], capture_output=True).returncode
            finally:
                os.unlink(f.name)
            self.assertEqual(code != 0, refused, encoding)
        # (UTF-16 without a BOM, ASCII only: valid UTF-8 with a NUL between the characters - only the NUL check refuses
        # it: findings #316)
        with tempfile.NamedTemporaryFile("wb", suffix=".md", delete=False) as f:
            f.write(("Notes: see C:\\Users\\" + "someone\\AppData\n").encode("utf-16-le"))
        try:
            self.assertNotEqual(subprocess.run([sys.executable, script, f.name], capture_output=True).returncode, 0)
        finally:
            os.unlink(f.name)
        with tempfile.NamedTemporaryFile("wb", suffix=".md", delete=False) as f:
            f.write(NOTES.encode("utf-8-sig"))
        try:
            self.assertEqual(subprocess.run([sys.executable, script, f.name], capture_output=True).returncode, 0)
        finally:
            os.unlink(f.name)

    def test_a_private_pattern_is_refused(self):
        import re
        self.assertTrue(notes_audit.notes_findings(NOTES + "- secretword\n", audit, [re.compile("secretword")]))


if __name__ == "__main__":
    unittest.main()
