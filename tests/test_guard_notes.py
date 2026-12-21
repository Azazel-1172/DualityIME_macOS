"""guard_bash's release-notes exception (gh release edit --notes-file, #93): the notes pass tools/notes_audit.py - the
privacy audit's rules for what goes public - not the commit message's one short line an item (findings #431: notes the
user said yes to, with brackets and long lines, were refused)."""
import os
import sys
import tempfile
import unittest

HOOKS = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), ".claude", "hooks")


@unittest.skipUnless(os.path.isfile(os.path.join(HOOKS, "guard_bash.py")), "the guards live in the private repo")
class NotesCleanTest(unittest.TestCase):
    def setUp(self):
        sys.path.insert(0, HOOKS)
        import guard_bash
        self.guard = guard_bash
        self.dir = tempfile.mkdtemp()

    def tearDown(self):
        sys.path.remove(HOOKS)

    def notes(self, text, encoding="utf-8"):
        path = os.path.join(self.dir, "notes.md")
        with open(path, "w", encoding=encoding, newline="\n") as f:
            f.write(text)
        return path

    def test_notes_for_users_with_brackets_and_long_lines_pass(self):
        text = ("## 改進\n- 標點跟著前面的字：中文後面全形、英文後面半形，兩邊都可以自己選（設定頁「打字」，預設關閉；"
                "夾在英文數字中間的一律半形，日文後面照日文的設定）\n- 選過的注音文直接打出來（好ㄉ 不用每次按 ↓ 換）\n")
        self.assertTrue(self.guard.notes_clean(self.notes(text)))

    def test_an_e_mail_is_refused(self):
        address = "someone" + "@" + "gmail.com"  # (built here: no address in a tracked file)
        self.assertFalse(self.guard.notes_clean(self.notes(f"- 問題回報請寄 {address}\n")))

    def test_a_utf16_file_is_refused(self):
        self.assertFalse(self.guard.notes_clean(self.notes("- 改進\n", encoding="utf-16")))

    def test_a_missing_file_is_refused(self):
        self.assertFalse(self.guard.notes_clean(os.path.join(self.dir, "none.md")))


if __name__ == "__main__":
    unittest.main()
