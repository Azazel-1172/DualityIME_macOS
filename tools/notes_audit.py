"""Release notes through the privacy audit's rules for what goes public (.claude/hooks/privacy_audit.py, the private repo's):
attribution lines, personal data (e-mail, account paths, session links, the private patterns) and a place or a machine -
not the commit message's rules of one short line per item: notes written for users have brackets and longer lines (the
3.3.1 notes the user said yes to failed `privacy_audit.py msg`, /code-review high findings #305). tools/release.ps1 publish
runs it on docs/superpowers/release-notes/X.Y.Z.md before the Release is made.
    py -3 tools/notes_audit.py <notes.md>     exit 0: nothing found; 1: findings (listed), or the audit could not run"""
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / ".claude" / "hooks"))


def notes_findings(text, audit, private):
    """What audit (the privacy_audit module) would refuse in notes for users, given its private patterns."""
    found = [f"attribution line ({m.group(0).strip()})" for m in audit.ATTRIBUTION.finditer(text)]
    for line in (s.strip() for s in text.splitlines() if s.strip()):
        if audit.PLACE.search(audit.QUOTED.sub("", line)):
            found.append(f"a place or a machine (where the work was done is nobody's business): {line[:40]}")
    return found + audit.text_findings(text, private)


def main():
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    sys.stderr.reconfigure(encoding="utf-8", errors="replace")
    if len(sys.argv) != 2:
        print("usage: notes_audit.py <notes.md>", file=sys.stderr)
        return 2
    try:
        import privacy_audit as audit
        # (strict UTF-8, a BOM allowed: UTF-16 - PowerShell 5.1's Out-File and > - read with errors="replace" put a NUL
        # between the characters and matched no rule, so it passed: refused instead, findings #314)
        found = notes_findings(Path(sys.argv[1]).read_text("utf-8-sig"), audit, audit.private_patterns())
        if "\x00" in Path(sys.argv[1]).read_bytes().decode("utf-8-sig"):
            found.append("a NUL in the notes: not UTF-8 text (save them as UTF-8)")
    except Exception as error:  # noqa: BLE001 - fail closed, whatever it was.
        print(f"privacy audit of the notes failed, so nothing was let through: {error}", file=sys.stderr)
        return 1
    if found:
        print("Blocked: the release notes would publish something personal:", file=sys.stderr)
        for item in found:
            print(f"  - {item}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
