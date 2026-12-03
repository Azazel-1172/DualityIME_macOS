#!/usr/bin/env python3
"""Claude Code hook (PreToolUse on Edit / Write / NotebookEdit): the files `make sync` brings in from upstream are
not edited here - the next sync would overwrite them, and it stops when it finds one changed by hand. Their
changes go into the conversions (macos/sync/sync_upstream.py) or the macOS files (macos/...). See CLAUDE.md."""
import json
import os
import sys


def main():
    try:
        call = json.load(sys.stdin)
    except ValueError:
        return 0
    args = call.get("tool_input") or {}
    path = args.get("file_path") or args.get("notebook_path") or ""
    # (this repository: from where the hook itself is, whatever folder Claude Code was started in)
    root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    if not path:
        return 0
    base = os.environ.get("CLAUDE_PROJECT_DIR") or os.getcwd()  # (a relative path is from where Claude works)
    rel = os.path.relpath(os.path.abspath(os.path.join(base, path)), root).replace(os.sep, "/")
    try:
        with open(os.path.join(root, "macos", "sync", "upstream.lock.json"), encoding="utf-8") as f:
            synced = json.load(f)["files"]
    except (OSError, ValueError, KeyError):
        return 0
    if rel in synced:
        print(f"{rel} comes from upstream through `make sync` and is not edited here (the next sync overwrites it). "
              "Change the conversions in macos/sync/sync_upstream.py, or the macOS files in macos/, instead - "
              "CLAUDE.md, rule 2.", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
