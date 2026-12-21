"""#48 version B (consult 2026-12-03, review section 6): a student checkpoint carried over to a vocabulary with more
entries at its end (engine/lm_units.py's PAUSE_TOKEN, END_TOKEN) - every old weight as it was, the new embedding rows the
mean of the old ones plus N(0, 0.02) noise (seed 0), their bias a constant (from -5). The input and output share the
embedding (models.py), so the new rows' output weight comes with them: a check measures how much probability the new
entries get at the start, on contexts with no boundaries.

    py -3 tools/lm/next/checkpoint_vocab.py <model.pt> [--new 2] [--bias -5] [--rows 128] [--vocab <vocab.txt>]
                                            [--ctx <file.jsonl|file.txt>]...
        prints the new entries' share of the probability (mean, 95th percentile, largest) over every position of the first
        rows of each --ctx file's contexts (BOS + their last 64 units; default <WORK>/teacher_rerank/distill/
        train_next_500k.jsonl and the held-out <WORK>/teacher_rerank/zaictx.jsonl), after checking the vocabulary has as
        many entries as the checkpoint has rows and that the old weights are unchanged. Writes nothing (CPU).
"""
import json
import math
import os
import sys

import torch

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.dirname(HERE))
import models  # noqa: E402

GROWN = ("emb.weight", "bias")   # (the tensors with a row per vocabulary entry)


def extend(state, new, seed=0, bias=-5.0, std=0.02):
    """A copy of state with new more vocabulary entries: old rows as they were, new embedding rows mean + noise (worked
    out in float32 whatever the checkpoint's type, so a half-precision one gets the same rows)."""
    emb, b = state["emb.weight"], state["bias"]
    if new <= 0 or emb.size(0) != b.size(0):
        raise ValueError(f"extend: new {new}, embedding rows {emb.size(0)}, bias {b.size(0)}")
    out = {k: v.clone() for k, v in state.items()}
    g = torch.Generator().manual_seed(seed)
    rows = emb.float().mean(0, keepdim=True) + std * torch.randn(new, emb.size(1), generator=g)
    out["emb.weight"] = torch.cat([emb, rows.to(emb.dtype)])
    out["bias"] = torch.cat([b, torch.full((new,), bias, dtype=b.dtype)])
    if not unchanged(state, out):   # (fails, never only printed: consult 2026-12-03, Codex's review of gate 1)
        raise ValueError("extend: an old weight changed")
    return out


def unchanged(old, new):
    """The same tensors, every old weight equal value for value (the grown tensors in their old rows), the new rows
    finite."""
    if set(old) != set(new):
        return False
    for k, v in old.items():
        w = new[k]
        if k in GROWN:
            if not torch.isfinite(w[v.size(0):]).all():
                return False
            w = w[:v.size(0)]
        if w.shape != v.shape or not torch.equal(w, v):
            return False
    return True


def contexts(path, n_rows):
    """The first n_rows contexts of a file: a .jsonl's "ctx" fields, or a text file's lines of 6+ characters."""
    out = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            if path.endswith(".jsonl"):
                ctx = json.loads(line).get("ctx", "")
            else:
                ctx = line.strip() if len(line.strip()) >= 6 else ""
            if ctx:
                out.append(ctx)
            if len(out) >= n_rows:
                break
    return out


def main(argv):
    from common import WORK
    from text import EN, to_units
    path = argv[0]
    new = int(argv[argv.index("--new") + 1]) if "--new" in argv else 2
    bias = float(argv[argv.index("--bias") + 1]) if "--bias" in argv else -5.0
    n_rows = int(argv[argv.index("--rows") + 1]) if "--rows" in argv else 128
    vocab_path = argv[argv.index("--vocab") + 1] if "--vocab" in argv else os.path.join(WORK, "next", "vocab.txt")
    ctx_files = [argv[i + 1] for i, a in enumerate(argv) if a == "--ctx"] or [
        p for p in (os.path.join(WORK, "teacher_rerank", "distill", "train_next_500k.jsonl"),
                    os.path.join(WORK, "teacher_rerank", "zaictx.jsonl")) if os.path.exists(p)]
    cfg = json.load(open(os.path.splitext(path)[0] + ".json", encoding="utf-8"))
    state = torch.load(path, map_location="cpu")
    V = state["emb.weight"].size(0)
    vocab = open(vocab_path, encoding="utf-8").read().rstrip("\n").split("\n")
    if len(vocab) != V:   # (an already grown checkpoint, or the wrong vocabulary)
        sys.exit(f"{path}: {V} embedding rows, {vocab_path}: {len(vocab)} entries")
    grown = extend(state, new, bias=bias)
    print(f"{os.path.basename(path)}: vocabulary {V} -> {V + new}; old weights unchanged (checked by extend)")
    model = models.build(cfg.get("arch", "tf"), cfg["tier"], V + new)
    model.load_state_dict(grown)
    model.eval()
    ids = {u: i for i, u in enumerate(vocab)}
    for ctx_path in ctx_files:
        seqs = [[1] + [2 if u == EN else ids.get(u, 0) for u in to_units(c)[-64:]] for c in contexts(ctx_path, n_rows)]
        shares = []
        with torch.inference_mode():
            for s in seqs:
                logits = model(torch.tensor([s]))[0].float()          # [T, V + new]
                lse_all = torch.logsumexp(logits, -1)
                lse_new = torch.logsumexp(logits[:, V:], -1)
                shares.extend(torch.exp(lse_new - lse_all).tolist())
        shares.sort()
        mean = sum(shares) / len(shares)
        p95 = shares[min(len(shares) - 1, math.ceil(0.95 * len(shares)) - 1)]
        print(f"{os.path.basename(ctx_path)}: {len(seqs)} contexts, {len(shares)} positions, bias {bias}: the new "
              f"entries' share mean {mean:.3e}, 95th percentile {p95:.3e}, largest {shares[-1]:.3e}")


if __name__ == "__main__":
    main(sys.argv[1:])
