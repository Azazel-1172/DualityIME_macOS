"""Pre-train a prototype of the next student (#41) as a character language model, before distillation.

    py -3 tools/lm/next/pretrain.py <tf|ga> <light|plus|max> [--minutes N] [--seed S] [--quick]
                                    [--init <ckpt.pt> --name <out name> --peak LR --runs SHARE] [--data NAME]
                                    [--mix NAME:SHARE]

Reads common.WORK/next/train.u16, dev.u16, vocab.txt (prepare_next.py; --data: common.WORK/<NAME>/, prepare_next.py --out,
and the checkpoint goes to its models/). Each sample is <s> + SEQ units from anywhere
in the text (what the engines read: <s>, then a context that starts mid-text, then the run); a <s> inside it is a
paragraph's start. Predicting <s> costs nothing (ignored). bf16, AdamW, warm-up then cosine over the time budget,
gpu.tidy() every step. Keeps the checkpoint with the best development loss:
common.WORK/next/models/<arch>_<tier>_s<S>.pt (+ .json: the model's sizes, loss, characters seen).
Run it through tools/lm/gpu_run.py (CLAUDE.md: long GPU jobs).

--init: go on from a checkpoint (warm-up 200 steps, --peak, default 3e-4), saved as models/<--name>.pt (required, never the checkpoint it starts from).
--runs SHARE: that share of the steps trains on single runs of Chinese instead: <s> + one run (the Chinese between
punctuation, English and the like) and nothing before it, from the first model's text (common.WORK/train.u16 of
tools/lm/prepare.py, its ids moved up one past <en>) - what the engines read with no context. The text above never has
it (punctuation is dropped without cutting, samples start anywhere), and the students trained on it alone lost the
sentences typed with nothing before them (#41, 2026-11-17: wiki_6-20 -2.1, web_6-20 -1.7). Dev loss: the two kinds'
mean, each reported.
--mix NAME:SHARE (#48, may be given more than once - one per talk source): that share of the steps trains on
common.WORK/<NAME>/train.u16 instead (prepare_next.py --text: the talk text; the same vocabulary, else it stops),
sampled as the text above; its dev.u16 is a development set of its own, printed as "dev NAME". With --init the starting
model's development losses are printed first (nothing saved).
The checkpoint kept as the best is chosen by the mean of the text and runs development losses alone (consult #48 round
two, 2026-12-03: with talk sources in the mean, a talk loss falling could buy a text loss rising); the last one is
saved too, as <name>.last.pt (+ .json with every development loss) - the one a short trial evaluates.
#48 version B (consult 2026-12-03, review section 6): a --data whose vocabulary ends in engine/lm_units.py's
PAUSE_TOKEN and END_TOKEN, two more entries than the --init checkpoint, starts from that checkpoint grown by
checkpoint_vocab.extend (old weights as they were, the new rows the mean + noise, bias -5); the marks are ordinary targets.
The development losses add "text han" (the text's Chinese-character targets alone) and, with the marks, "text marks"
(their targets alone). Neither compares across A and B: B's dev.u16 is longer, so the same random windows cover other
text, and B's loss is over its whole vocabulary (findings #450) - docs/superpowers/items/48/gate3_paired.py compares
them on the same paragraphs. The last checkpoint is always saved (findings #449: A' needs one to compare with B's).
"""
import json
import math
import os
import sys
import time

import numpy as np
import torch
import torch.nn as nn

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.dirname(HERE))
sys.stdout.reconfigure(encoding="utf-8")

from common import WORK  # noqa: E402
from gpu import tidy  # noqa: E402
import models  # noqa: E402

SEQ = 128
BATCH = 128
BOS = 1
EN = 2   # (<en>: the ids above it, below the marks, are the text's Chinese characters)
WARMUP = 1000


def batch(data, rng, device):
    idx = rng.integers(0, len(data) - SEQ - 1, BATCH)
    x = np.stack([np.concatenate(([BOS], data[i:i + SEQ])) for i in idx]).astype(np.int64)
    x = torch.from_numpy(x).to(device, non_blocking=True)
    return x[:, :-1], x[:, 1:]


RUN_SEQ = 48      # (a run longer than this is cut; most are far shorter)
RUN_BATCH = 384


class Runs:
    """Single runs of Chinese from the first model's text: <s> + run, padded with <s> (whose prediction costs nothing)."""

    def __init__(self, path):
        self.data = np.memmap(path, dtype=np.uint16, mode="r")
        starts = []
        step = 1 << 27
        for a in range(0, len(self.data), step):
            starts.append(np.flatnonzero(self.data[a:a + step] == BOS).astype(np.int64) + a)
        self.starts = np.concatenate(starts)

    def batch(self, rng, device):
        pick = rng.integers(0, len(self.starts) - 1, RUN_BATCH)
        x = np.full((RUN_BATCH, RUN_SEQ + 1), BOS, dtype=np.int64)
        for r, k in enumerate(pick):
            a, b = self.starts[k] + 1, min(self.starts[k + 1], self.starts[k] + 1 + RUN_SEQ)
            ids = self.data[a:b].astype(np.int64)
            x[r, 1:1 + len(ids)] = np.where(ids >= 2, ids + 1, ids)   # (the first model's ids: <en> came in at 2)
        x = torch.from_numpy(x).to(device, non_blocking=True)
        return x[:, :-1], x[:, 1:]


def pick_batch(r, runs_share, mixes=()):
    """What a step trains on, from one uniform draw r in [0, 1): "runs" below runs_share, then each (name, share) of
    mixes in turn takes its share (its name), else "text"."""
    if r < runs_share:
        return "runs"
    edge = runs_share
    for mix_name, share in mixes:
        edge += share
        if r < edge:
            return mix_name
    return "text"


PROTECTED = ("text", "runs")  # (the development losses the best checkpoint is chosen by)


def loss_of(logits, y):
    return nn.functional.cross_entropy(logits.reshape(-1, logits.size(-1)), y.reshape(-1), ignore_index=BOS)


def masked_loss(logits, y, keep):
    """(summed loss, count) over the targets where keep is true."""
    per = nn.functional.cross_entropy(logits.reshape(-1, logits.size(-1)), y.reshape(-1), reduction="none")
    k = keep.reshape(-1)
    return per[k].sum().item(), int(k.sum().item())


def boundary_tokens():
    """engine/lm_units.py's (PAUSE_TOKEN, END_TOKEN)."""
    root = os.path.dirname(os.path.dirname(os.path.dirname(HERE)))
    if root not in sys.path:
        sys.path.insert(0, root)
    from engine.lm_units import END_TOKEN, PAUSE_TOKEN
    return PAUSE_TOKEN, END_TOKEN


def main(argv):
    arch, tier = argv[0], argv[1]
    minutes = float(argv[argv.index("--minutes") + 1]) if "--minutes" in argv else 360.0
    seed = int(argv[argv.index("--seed") + 1]) if "--seed" in argv else 1
    quick = "--quick" in argv
    init = argv[argv.index("--init") + 1] if "--init" in argv else None
    name = argv[argv.index("--name") + 1] if "--name" in argv else None
    runs_share = float(argv[argv.index("--runs") + 1]) if "--runs" in argv else 0.0
    if init and not name:  # (else it would be saved as the model it starts from, which has no copy)
        sys.exit("--init needs --name")
    work = os.path.join(WORK, argv[argv.index("--data") + 1] if "--data" in argv else "next")
    vocab = open(os.path.join(work, "vocab.txt"), encoding="utf-8").read().rstrip("\n").split("\n")
    train = np.memmap(os.path.join(work, "train.u16"), dtype=np.uint16, mode="r")
    dev = np.memmap(os.path.join(work, "dev.u16"), dtype=np.uint16, mode="r")
    rng = np.random.default_rng(seed)
    dev_batches = [batch(dev, np.random.default_rng(100 + k), "cuda") for k in range(20)]
    runs = dev_runs = None
    if runs_share:
        runs = Runs(os.path.join(WORK, "train.u16"))
        dev_set = Runs(os.path.join(WORK, "dev.u16"))
        dev_runs = [dev_set.batch(np.random.default_rng(200 + k), "cuda") for k in range(20)]
        print(f"runs: {len(runs.starts)} in the first model's text, {runs_share:.0%} of the steps", flush=True)
    mixes, mix_train, dev_mix = [], {}, {}
    for i, a in enumerate(argv):
        if a != "--mix":
            continue
        mix_name, share = argv[i + 1].rsplit(":", 1)
        if mix_name in mix_train or mix_name in PROTECTED:
            sys.exit(f"--mix {mix_name}: given twice, or the name of a development set of its own")
        mix_dir = os.path.join(WORK, mix_name)
        if open(os.path.join(mix_dir, "vocab.txt"), encoding="utf-8").read().rstrip("\n").split("\n") != vocab:
            sys.exit(f"--mix {mix_name}: its vocab.txt is not {work}'s")
        mixes.append((mix_name, float(share)))
        mix_train[mix_name] = np.memmap(os.path.join(mix_dir, "train.u16"), dtype=np.uint16, mode="r")
        mix_dev = np.memmap(os.path.join(mix_dir, "dev.u16"), dtype=np.uint16, mode="r")
        # (the first source's development batches as before several --mix: the 11-30 trial's numbers still compare)
        dev_mix[mix_name] = [batch(mix_dev, np.random.default_rng(300 + 20 * (len(mixes) - 1) + k), "cuda")
                             for k in range(20)]
        print(f"mix: {mix_name}, {len(mix_train[mix_name])} ids, {float(share):.0%} of the steps", flush=True)
    if runs_share + sum(s for _, s in mixes) >= 1.0:
        sys.exit("--runs and --mix take the whole of the steps: nothing left for the text")
    torch.manual_seed(seed)
    marked = vocab[-2:] == list(boundary_tokens())
    n_text = len(vocab) - 2 if marked else len(vocab)   # (the ids of the text: below the marks)
    model = models.build(arch, tier, len(vocab)).cuda()
    if init:
        state = torch.load(init, map_location="cpu")
        if marked and state["emb.weight"].size(0) == len(vocab) - 2:
            import checkpoint_vocab
            state = checkpoint_vocab.extend(state, 2)
            print(f"--init {os.path.basename(init)}: vocabulary {len(vocab) - 2} -> {len(vocab)} (the boundary marks, "
                  "checkpoint_vocab.extend)", flush=True)
        model.load_state_dict(state)
    params = sum(p.numel() for p in model.parameters())
    print(f"{arch} {tier}: {model.cfg}, {params / 1e6:.2f}M parameters ({models.count_int8_weights(model) / 1e6:.2f}M "
          f"int8), {models.macs_per_step(model, 72) / 1e6:.2f}M MACs per character; train {len(train)} ids", flush=True)
    def dev_losses():
        """{kind: mean development loss}: text, and runs and each mix source when trained on."""
        model.eval()
        with torch.no_grad(), torch.autocast("cuda", dtype=torch.bfloat16):
            parts = {"text": sum(loss_of(model(dx).float(), dy).item() for dx, dy in dev_batches) / len(dev_batches)}
            han, marks = [0.0, 0], [0.0, 0]
            for dx, dy in dev_batches:
                logits = model(dx).float()
                s, c = masked_loss(logits, dy, (dy > EN) & (dy < n_text))
                han[0] += s
                han[1] += c
                if marked:
                    s, c = masked_loss(logits, dy, dy >= n_text)
                    marks[0] += s
                    marks[1] += c
            parts["text han"] = han[0] / max(1, han[1])
            if marked:
                parts["text marks"] = marks[0] / max(1, marks[1])
            for kind, batches in [("runs", dev_runs)] + list(dev_mix.items()):
                if batches:
                    parts[kind] = sum(loss_of(model(dx).float(), dy).item() for dx, dy in batches) / len(batches)
        model.train()
        return parts

    def show(parts):
        """Each kind on a line of its own when more than one (dev text, dev runs, dev <mix source>), and the mean of
        text and runs (PROTECTED: what the best checkpoint is chosen by)."""
        if len(parts) > 1:
            print("  " + ", ".join(f"dev {k} {v:.3f}" for k, v in parts.items()), flush=True)
        kept = [v for k, v in parts.items() if k in PROTECTED]
        return sum(kept) / len(kept)

    if init:
        dl = show(dev_losses())
        print(f"start: dev {dl:.3f} (perplexity {math.exp(dl):.1f})", flush=True)
    peak = float(argv[argv.index("--peak") + 1]) if "--peak" in argv else (3e-4 if init else 1e-3)
    warmup = 200 if init else WARMUP
    # (fused: 7.9% less time a step on plus, the same memory - #39, docs/superpowers/items/39/pretrain_ab.py, 2026-12-03)
    opt = torch.optim.AdamW(model.parameters(), lr=peak, weight_decay=0.01, betas=(0.9, 0.95), fused=True)
    budget = minutes * 60
    t0 = time.time()
    step, best, seen, skipped, last = 0, None, 0, 0, None
    os.makedirs(os.path.join(work, "models"), exist_ok=True)
    out = os.path.join(work, "models", (name or f"{arch}_{tier}_s{seed}") + (".quick" if quick else ""))
    # (both files this run writes: <name>.pt and <name>.last.pt - findings #452)
    if init and os.path.normcase(os.path.abspath(init)) in {os.path.normcase(os.path.abspath(out + ext))
                                                            for ext in (".pt", ".last.pt")}:
        sys.exit(f"{init} is the checkpoint --init starts from and this run would write over it: give another --name")
    while True:
        elapsed = time.time() - t0
        if elapsed > budget:
            break
        lr = peak * min(1.0, (step + 1) / warmup) * 0.5 * (1 + math.cos(math.pi * min(1.0, elapsed / budget)))
        for g in opt.param_groups:
            g["lr"] = lr
        # (one draw only when there is a choice, as before --mix: the same steps without it)
        kind = pick_batch(rng.random(), runs_share if runs else 0.0, mixes) if runs or mixes else "text"
        x, y = runs.batch(rng, "cuda") if kind == "runs" else batch(mix_train.get(kind, train), rng, "cuda")
        with torch.autocast("cuda", dtype=torch.bfloat16):
            loss = loss_of(model(x).float(), y)
        opt.zero_grad(set_to_none=True)
        if not torch.isfinite(loss):  # (a step gone wrong is skipped, not learned from)
            skipped += 1
            continue
        loss.backward()
        nn.utils.clip_grad_norm_(model.parameters(), 1.0)
        opt.step()
        tidy()  # (tools/lm/gpu.py: without it the GPU spills into system memory and the job crawls)
        step += 1
        seen += x.numel()
        if step % 500 == 0 or time.time() - t0 > budget:
            parts = dev_losses()
            dl = show(parts)
            print(f"step {step} {elapsed / 60:.1f} min: train {loss.item():.3f} dev {dl:.3f} "
                  f"(perplexity {math.exp(dl):.1f}), {seen / 1e9:.2f}G characters, {skipped} skipped", flush=True)
            last = dict(model.cfg, tier=tier, seed=seed, dev_loss=dl, dev_losses=parts, step=step, characters=seen)
            if best is None or dl < best:
                best = dl
                torch.save(model.state_dict(), out + ".pt")
                with open(out + ".json", "w", encoding="utf-8") as f:
                    json.dump(last, f)
    if last is not None:
        # (the last checkpoint too - the end of the cosine, what a 60-minute trial of talk shares evaluates, consult #48;
        # every run, so two arms of a trial always have one to compare - findings #449)
        torch.save(model.state_dict(), out + ".last.pt")
        with open(out + ".last.json", "w", encoding="utf-8") as f:
            json.dump(last, f)
        print(f"last: dev {last['dev_loss']:.3f} at step {last['step']} -> {out}.last.pt", flush=True)
    print(f"best dev loss {best:.3f} (perplexity {math.exp(best):.1f}) -> {out}.pt", flush=True)


if __name__ == "__main__":
    main(sys.argv[1:])
