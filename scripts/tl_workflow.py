"""Reusable Divi-Dead parallel block translation workflow for Antigravity run_workflow."""

import asyncio
import json
import subprocess
import sys
from pathlib import Path

BLOCKS_IN = Path("work/tl/blocks_in")
BLOCKS_OUT = Path("work/tl/blocks_out")
MANIFEST_PATH = Path("work/tl/manifest.json")

BLOCKS_OUT.mkdir(parents=True, exist_ok=True)

target_blocks = args.get("blocks", ["B001", "B002", "B003", "B004", "B005"])
model_tier = args.get("model", "inherit")
concurrency = int(args.get("concurrency", 4))
force = bool(args.get("force", False))

manifest = json.loads(MANIFEST_PATH.read_text(encoding="utf-8"))
by_id = {b["block_id"]: b for b in manifest["blocks"]}

# Group requested blocks into dependency chains (blocks linked via prev_block run sequentially;
# independent chains run in parallel up to `concurrency`).
target_set = set(target_blocks)
chains = []
visited = set()
for bid in target_blocks:
    if bid in visited:
        continue
    # Walk back to start of chain within target_set
    head = bid
    while by_id[head].get("prev_block") in target_set and by_id[head]["prev_block"] not in visited:
        head = by_id[head]["prev_block"]
    chain = []
    cur = head
    while cur and cur in target_set and cur not in visited:
        chain.append(cur)
        visited.add(cur)
        cur = by_id[cur].get("next_block")
    if chain:
        chains.append(chain)

log(f"Launching translation workflow: {len(target_blocks)} blocks in {len(chains)} chain(s), model={model_tier}, concurrency={concurrency}")
for ch in chains:
    log(f"  Chain: {' -> '.join(ch)}")


def run_engine(cmd_args):
    return subprocess.run(
        [sys.executable, "scripts/tl_engine.py"] + cmd_args,
        capture_output=True,
        text=True,
    )


def strip_fences(text: str) -> str:
    s = text.strip()
    if s.startswith("```"):
        lines = s.splitlines()
        if lines and lines[0].startswith("```"):
            lines = lines[1:]
        if lines and lines[-1].strip().startswith("```"):
            lines = lines[:-1]
        s = "\n".join(lines).strip()
    return s + "\n"


sem = asyncio.Semaphore(concurrency)


async def translate_one_block(bid: str):
    out_path = BLOCKS_OUT / f"{bid}.tsv"
    if out_path.exists() and not force:
        chk = run_engine(["validate", bid])
        if chk.returncode == 0:
            log(f"[SKIP] {bid} already translated & valid")
            return {"block_id": bid, "status": "skipped"}

    pr = run_engine(["render-prompt", bid])
    if pr.returncode != 0:
        raise RuntimeError(f"render-prompt {bid} failed: {pr.stderr}")
    prompt_body = pr.stdout

    full_prompt = (
        "You are an expert Japanese-to-English visual novel translator working on Divi-Dead (1998, C's Ware).\n"
        "IMPORTANT: Do NOT call any file, search, or terminal tools. Everything you need is included below.\n"
        "Translate every numbered line faithfully in literal 00s-anime-fansub style, then immediately call `finish` "
        "with the complete raw TSV output string (no markdown code fences, no commentary).\n\n"
        + prompt_body
    )

    meta = json.loads((BLOCKS_IN / f"{bid}.meta.json").read_text(encoding="utf-8"))
    scripts_desc = ", ".join(meta["scripts"][:3])

    async with sem:
        log(f"[START] {bid} ({meta['line_count']} lines: {scripts_desc})")
        worker = agent(
            role=f"Translate {bid} ({scripts_desc})",
            model=model_tier,
        )
        raw_out = await worker(full_prompt, {"type": "string"})
        out_path.write_text(strip_fences(raw_out), encoding="utf-8")

        chk = run_engine(["validate", bid])
        attempts = 1
        while chk.returncode != 0 and attempts < 3:
            attempts += 1
            log(f"[REPAIR {bid} attempt {attempts}] {chk.stdout.strip()}")
            repair_prompt = (
                f"Your TSV output for {bid} failed automated validation with these errors:\n\n"
                f"{chk.stdout}\n\n"
                "Please fix ONLY the issues above and return the complete corrected TSV for ALL "
                f"{meta['line_count']} IDs (plus any valid NOTE lines) via `finish`. "
                "Remember: ASCII only, exact glossary speaker tags in [Brackets], no markdown fences."
            )
            raw_out = await worker(repair_prompt, {"type": "string"})
            out_path.write_text(strip_fences(raw_out), encoding="utf-8")
            chk = run_engine(["validate", bid])

        del worker

        if chk.returncode != 0:
            log(f"[FAIL] {bid} failed validation after {attempts} attempts:\n{chk.stdout.strip()}")
            return {"block_id": bid, "status": "failed", "attempts": attempts, "error": chk.stdout.strip()}

        summary_line = chk.stdout.strip().splitlines()[0] if chk.stdout.strip() else "PASS"
        log(f"[DONE] {summary_line}")
        return {"block_id": bid, "status": "done", "attempts": attempts, "summary": summary_line}


async def run_chain(chain):
    results = []
    for bid in chain:
        res = await translate_one_block(bid)
        results.append(res)
        if res.get("status") == "failed":
            break
    return results


phase(args.get("phase_name", "Translate Script Blocks"))
chain_results = await parallel(chains, run_chain)

flat = [r for sub in chain_results for r in sub]
failed = [r for r in flat if r.get("status") == "failed"]
if failed:
    log(f"Completed with {len(failed)} failed block(s): {[r['block_id'] for r in failed]}")
else:
    log(f"All {len(flat)} block(s) completed cleanly!")
flat
