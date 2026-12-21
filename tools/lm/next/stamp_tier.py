"""Gives a version 2 model file (b"DLM2", engine/lm_next.py) the tier it is made for, as version 3, without converting it
again: the header's version becomes 3 and the tier follows it; everything after is the same bytes. engine/lm.py load_file
and the C++ LanguageModel::get refuse a file whose recorded tier is not the one it runs as, and a version 2 file records
none (2026-12-04, the user: a measurement never runs under another tier's parameters).

    py -3 tools/lm/next/stamp_tier.py <lm.bin> plus|max [--out <file>]   (default: the file itself, replaced at the end)

Checks after writing: the new file reads with that tier, and its bytes after the tier are the old file's after the header.
A version 3 file of that tier is left as it is; of another tier, refused."""
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.dirname(HERE))))  # (the repository: engine/)
from engine import lm_next  # noqa: E402


def stamp(data, tier):
    """The version 3 bytes of a version 2 file's bytes, or the same bytes for a version 3 file of that tier."""
    codes = {name: code for code, name in lm_next.TIERS.items()}
    if tier not in codes:
        raise ValueError(f"tier {tier!r}: one of {', '.join(codes)}")
    head = 4 + 4 * len(lm_next.HEADER)
    if data[:4] != lm_next.MAGIC or len(data) < head:
        raise ValueError("not a version 2 or 3 model file (b\"DLM2\")")
    fields = list(struct.unpack_from("<%dI" % len(lm_next.HEADER), data, 4))
    version = fields[lm_next.HEADER.index("version")]
    if version == 3:
        code, = struct.unpack_from("<I", data, head)
        if code != codes[tier]:
            raise ValueError(f"already made for {lm_next.TIERS.get(code, code)}, not {tier}")
        return data
    if version != 2:
        raise ValueError(f"version {version}")
    fields[lm_next.HEADER.index("version")] = 3
    return lm_next.MAGIC + struct.pack("<%dI" % len(fields), *fields) + struct.pack("<I", codes[tier]) + data[head:]


def main(argv):
    if len(argv) < 2:
        sys.exit(__doc__)
    path, tier = argv[0], argv[1]
    out = argv[argv.index("--out") + 1] if "--out" in argv else path
    with open(path, "rb") as f:
        old = f.read()
    new = stamp(old, tier)
    if new is old and out == path:
        print(f"{path}: already version 3, {tier}")
        return 0
    tmp = out + ".stamping"
    head = 4 + 4 * len(lm_next.HEADER)
    try:
        with open(tmp, "wb") as f:
            f.write(new)
        model = lm_next.NextLM(tmp)  # (a file cut short raises here: the temporary file goes too - findings #493)
        if model.file_tier != tier or (new is not old and new[head + 4:] != old[head:]):
            sys.exit(f"{path}: the stamped file did not check (tier {model.file_tier})")
        os.replace(tmp, out)
    finally:
        if os.path.exists(tmp):
            os.remove(tmp)
    print(f"{path} -> {out}: version 3, {tier}; {len(new) - head - 4} bytes after the tier, the same as before")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
