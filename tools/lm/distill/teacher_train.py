"""Teacher scores (log10 P(text)) for every candidate of the students' training data.

    py teacher_train.py <hf model dir> <name> [--limit N] [--prefix]

Reads  <WORK>\\teacher_rerank\\distill\\train_nbest.jsonl (gen_train.py)
Writes <WORK>\\teacher_rerank\\distill\\teacher_<name>.json  {text: log10 P}
Same scoring as teacher_rerank.teacher (<|endoftext|> before the text), but batches of texts with the
same token length (no padding) up to TOKENS tokens, for speed.
--prefix (#39): a context's <|endoftext|> + context once for all its candidates (about ten a row): its key/value cache
copied to each candidate, which goes on from there; and the vocabulary's ~150k logits only where a text token is
scored, not at the context's positions. The same sums in another order: bf16 rounding apart, the same scores.
"""
import json
import math
import os
import sys
import time
from collections import defaultdict

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))  # tools/lm
from common import WORK  # noqa: E402  (DUALITYIME_LM_WORK moves it)
from gpu import note, tidy  # noqa: E402
DIR = os.environ.get("TT_DIR", os.path.join(WORK, "teacher_rerank", "distill"))
TOKENS = 6144


def key(ctx, text):
    """The key of a text's score: ctx + tab + text after a context, else the text (teacher_rerank.tkey)."""
    return ctx + "	" + text if ctx else text


def prefix_scores(model, tok, bos, texts, scores, start):
    """--prefix (#39): the texts grouped by context; contexts of the same token length batched, each run once
    (model.model: hidden states and the key/value cache, no logits); the cache copied to every candidate of its
    context (batch_select_indices), the candidates right-padded (a causal model: padding after a text changes nothing
    before it) and run from there; log P of each text token from lm_head on its position only - the first from the
    context's last position."""
    import torch
    groups = defaultdict(list)  # context -> [(key, text token ids)]
    for i, (c, t) in enumerate(texts):
        if i % 1000000 == 0:
            print(f"  tokenized {i}/{len(texts)}", flush=True)
        groups[c].append((key(c, t), tok(t, add_special_tokens=False)["input_ids"]))
    # (candidate rows x (head + text) tokens per batch: 12288, #39 measured on 20k rows - 135 s against the plain way's
    # ~232 s, 7.4 GiB reserved; 24576 128 s but 18.7 GiB reserved, too near the 24 GB card on longer data)
    budget = int(os.environ.get("TT_TOKENS", 2 * TOKENS))
    by_head = defaultdict(list)  # head length -> [(head ids, candidates)], a context's candidates cut to fit the budget
    for c, cands in groups.items():
        head = [bos] + (tok(c, add_special_tokens=False)["input_ids"] if c else [])
        part, w = [], 0
        for k, ids in sorted(cands, key=lambda x: len(x[1])):  # (alike lengths together: less padding)
            if not ids:
                scores[k] = 0.0  # (no token to score: 0, as the plain way sums nothing)
                continue
            if part and (len(part) + 1) * (len(head) + max(w, len(ids))) > budget:
                by_head[len(head)].append((head, part))
                part, w = [], 0
            part.append((k, ids))
            w = max(w, len(ids))
        if part:
            by_head[len(head)].append((head, part))
    print(f"  tokenized {len(texts)} in {time.time() - start:.0f}s", flush=True)  # (apart from the scoring's time)
    body, lm_head = model.model, model.lm_head
    done, shown = 0, time.time()

    def logp_of(hidden, targets, keep):
        """log10 P of targets [N, T] from hidden [N, T, H] where keep [N, T] is 1 (padding: 0, never through lm_head),
        in slices of positions (the logits of ~150k words are large)."""
        at = keep.bool()
        h, t = hidden[at], targets[at]
        out = torch.zeros_like(keep)
        vals = []
        for j in range(0, h.shape[0], 256):
            logits = lm_head(h[j:j + 256]).float()
            vals.append(logits.gather(1, t[j:j + 256, None])[:, 0] - torch.logsumexp(logits, -1))
            del logits
        out[at] = torch.cat(vals)
        return out / math.log(10)

    for h, items in sorted(by_head.items()):
        items.sort(key=lambda it: max(len(ids) for _, ids in it[1]))  # (contexts of alike text lengths batched together)
        i = 0
        while i < len(items):
            batch, rows = [], 0
            while i < len(items):  # (contexts while their candidates fit the budget; at least one)
                n, w = len(items[i][1]), max((len(ids) for _, ids in items[i][1]), default=0)
                if batch and (rows + n) * (h + max(w, max(len(ids) for _, c in batch for _, ids in c))) > budget:
                    break
                batch.append(items[i])
                rows += n
                i += 1
            batch = [b for b in batch if b[1]]
            if not batch:
                continue
            with torch.no_grad():
                heads = torch.tensor([hd for hd, _ in batch], dtype=torch.long).cuda()
                out = body(input_ids=heads, use_cache=True)
                cache, last = out.past_key_values, out.last_hidden_state[:, -1:]  # (last: predicts each text's first)
                which = torch.tensor([g for g, (_, c) in enumerate(batch) for _ in c], dtype=torch.long).cuda()
                cands = [x for _, c in batch for x in c]
                width = max(len(ids) for _, ids in cands)
                x = torch.zeros((len(cands), width), dtype=torch.long)
                keep = torch.zeros((len(cands), width))
                for j, (_, ids) in enumerate(cands):
                    x[j, :len(ids)] = torch.tensor(ids)
                    keep[j, :len(ids)] = 1.0
                x, keep = x.cuda(), keep.cuda()
                cache.batch_select_indices(which)
                attn = torch.cat([torch.ones((len(cands), h), dtype=torch.long).cuda(), keep.long()], 1)
                pos = torch.arange(h, h + width).cuda()[None].expand(len(cands), -1)
                hid = body(input_ids=x, past_key_values=cache, attention_mask=attn, position_ids=pos,
                           use_cache=True).last_hidden_state
                # (position p of the text predicts token p + 1; the context's last position predicts token 0)
                hidden = torch.cat([last[which], hid[:, :-1]], 1)
                logp = logp_of(hidden, x, keep).sum(1)
                del out, cache, hid, hidden
            for (k, _), v in zip(cands, logp.tolist()):
                scores[k] = v
            done += len(cands)
            tidy()  # (tools/lm/gpu.py: without it the GPU spills into system memory and the job crawls)
            if time.time() - shown > 60:  # (a head length can take an hour - no contexts: all head 1 - and gpu_run
                # watches the log grow: findings #274)
                print(f"  head {h}: {done}/{len(texts)}  {time.time() - start:.0f}s{note()}", flush=True)
                shown = time.time()
        print(f"  head {h}: {done}/{len(texts)}  {time.time() - start:.0f}s{note()}", flush=True)


def main():
    import torch
    from transformers import AutoModelForCausalLM, AutoTokenizer
    model_id, name = sys.argv[1], sys.argv[2]
    limit = int(sys.argv[sys.argv.index("--limit") + 1]) if "--limit" in sys.argv else None
    data = sys.argv[sys.argv.index("--data") + 1] if "--data" in sys.argv else "train_nbest.jsonl"
    reuse = sys.argv[sys.argv.index("--reuse") + 1] if "--reuse" in sys.argv else None
    old = json.load(open(os.path.join(DIR, reuse), encoding="utf-8")) if reuse else {}
    texts = set()  # (context, text): a row with "ctx" (gen_train.py --context, #37) is scored after its context
    with open(os.path.join(DIR, data), encoding="utf-8") as f:
        for line in f:
            r = json.loads(line)
            c = r.get("ctx", "")
            for h in r["hyps"]:
                if key(c, h[0]) not in old:
                    texts.add((c, h[0]))
    texts = sorted(texts)[:limit] if limit else sorted(texts)
    print("reused", len(old), flush=True)
    tok = AutoTokenizer.from_pretrained(model_id)
    # (TT_DTYPE=float32: #39's check that --prefix gives the plain way's scores, bf16 rounding apart)
    model = AutoModelForCausalLM.from_pretrained(model_id, dtype=getattr(torch, os.environ.get("TT_DTYPE", "bfloat16")))
    model = model.cuda().eval()
    bos = tok.bos_token_id if tok.bos_token_id is not None else tok.convert_tokens_to_ids("<|endoftext|>")
    by_len = defaultdict(list)
    for i, (c, t) in enumerate([] if "--prefix" in sys.argv else texts):
        if i % 1000000 == 0:  # (gpu_run.py watches the log grow: tokenizing millions takes minutes)
            print(f"  tokenized {i}/{len(texts)}", flush=True)
        head = [bos] + (tok(c, add_special_tokens=False)["input_ids"] if c else [])
        ids = head + tok(t, add_special_tokens=False)["input_ids"]
        by_len[len(ids)].append((key(c, t), ids, len(head)))
    print(model_id, len(texts), "texts", flush=True)
    scores = dict(old)
    done, start = 0, time.time()
    if "--prefix" in sys.argv:
        by_len = {}  # (scored below by context instead)
        prefix_scores(model, tok, bos, texts, scores, start)
    for n, items in sorted(by_len.items()):
        rows = max(1, int(os.environ.get("TT_TOKENS", TOKENS)) // n)  # (TT_TOKENS: #39's A/B of the batch size)
        for i in range(0, len(items), rows):
            chunk = items[i:i + rows]
            x = torch.tensor([ids for _, ids, _ in chunk], dtype=torch.long).cuda()
            # (the text's tokens only: position j predicts token j + 1, the text starts at its head's length)
            keep = torch.tensor([[1.0 if j + 1 >= h else 0.0 for j in range(n - 1)] for _, _, h in chunk]).cuda()
            with torch.no_grad():
                logits = model(input_ids=x).logits[:, :-1]
                picked = logits.gather(2, x[:, 1:, None])[..., 0].float()
                norm = torch.cat([torch.logsumexp(logits[j:j + 16].float(), -1) for j in range(0, len(chunk), 16)])
                del logits
            logp = ((picked - norm) * keep).sum(1) / math.log(10)
            for (k, _, _), v in zip(chunk, logp.tolist()):
                scores[k] = v
            done += len(chunk)
            tidy()  # (tools/lm/gpu.py: without it the GPU spills into system memory and the job crawls)
        print(f"  len {n}: {done}/{len(texts)}  {time.time() - start:.0f}s{note()}", flush=True)
    path = os.path.join(DIR, f"teacher_{name}.json")
    with open(path, "w", encoding="utf-8") as f:
        json.dump(scores, f, ensure_ascii=False)
    print("saved", path, f"{time.time() - start:.0f}s", flush=True)


if __name__ == "__main__":
    main()
