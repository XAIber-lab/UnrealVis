"""Turn a CSV profiler capture into the per-pass GPU table the paper quotes.

WHAT IT IS FOR. The claim that the molecular regime is lighting-bound rests on one decomposition of
the GPU frame: lighting and Lumen take the bulk of it while the base pass, which contains the whole
rasterisation and shading cost of every atom, takes a fraction of a millisecond. That number exists
once in this project, taken in play-in-editor on a scene that rendered 55,604 atoms, while everything
else in the evaluation is standalone on 140,046. This script parses the capture that removes the
mismatch (unrealvis.GpuPasses) and prints the same decomposition for the current scene.

WHAT THE CSV CONTAINS. One row per frame. GPU pass timings arrive as `GPU/<pass>` columns in
milliseconds, with `GPU/[TOTAL]` as the sum the engine reports. Frame time arrives as `FrameTime`.
Columns that are all zero are passes that did not run in this scene and are listed separately rather
than dropped, because "the pass costs nothing" and "the pass never executed" are different facts and
only one of them is a result.

STATISTICS. Medians over the capture window, not means: a single hitch moves a mean and this window
is short by design. The window is trimmed at the head by `--warmup` frames, because the first frames
after a capture starts include the profiler's own allocation.

Run:  python scripts/gpu_pass_report.py <capture.csv> [--label molecular-140k] [--warmup 20]
Out:  data/numbers/gpu_passes_<label>_<stamp>.md  (+ .json)
"""

import argparse
import csv
import json
import statistics
from datetime import datetime
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "data" / "numbers"

# Passes worth naming in the report even when small, because the argument turns on them.
KEY_PASSES = ("basepass", "lumen", "lights", "shadow", "translucen", "prepass", "nanite",
              "postprocessing", "reflection", "shadowdepths", "hzb", "velocity")


def load(path):
    with open(path, newline="", encoding="utf-8", errors="replace") as f:
        rows = list(csv.DictReader(f))
    if not rows:
        raise SystemExit(f"{path}: no rows -- the capture wrote a header and nothing else")
    return rows


def numeric(rows, column):
    out = []
    for r in rows:
        v = r.get(column, "")
        try:
            out.append(float(v))
        except (TypeError, ValueError):
            pass
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("csv_path")
    ap.add_argument("--label", default="run")
    ap.add_argument("--warmup", type=int, default=20,
                    help="frames dropped from the head of the capture")
    ap.add_argument("--min-ms", type=float, default=0.01,
                    help="passes below this median are folded into the remainder line")
    args = ap.parse_args()

    path = Path(args.csv_path)
    rows = load(path)
    if args.warmup and len(rows) > args.warmup * 2:
        rows = rows[args.warmup:]

    gpu_cols = [c for c in rows[0].keys() if c and c.startswith("GPU/")]
    if not gpu_cols:
        raise SystemExit(
            f"{path}: no GPU/* columns. The capture ran with r.GPUCsvStatsEnabled off, so it holds "
            f"frame times and nothing else. Rerun unrealvis.GpuPasses and check its arming line.")

    total_col = next((c for c in gpu_cols if c.lower().endswith("total]") or c.lower().endswith("total")), None)

    stats = {}
    for c in gpu_cols:
        vals = numeric(rows, c)
        if not vals:
            continue
        stats[c] = {
            "median": statistics.median(vals),
            "min": min(vals),
            "max": max(vals),
            "frames": len(vals),
        }

    frame_vals = numeric(rows, "FrameTime")
    frame_median = statistics.median(frame_vals) if frame_vals else None

    total_median = stats[total_col]["median"] if total_col and total_col in stats else None
    if total_median is None:
        # Sum of the parts, and SAID to be that: the engine's own total includes overlap accounting
        # that a naive sum does not reproduce, so the two are not interchangeable.
        total_median = sum(v["median"] for k, v in stats.items() if k != total_col)
        total_source = "sum of passes (engine total column absent)"
    else:
        total_source = total_col

    # Passes that never fired: reported, not dropped.
    silent = sorted(k for k, v in stats.items() if v["max"] <= 0.0)
    active = {k: v for k, v in stats.items() if v["max"] > 0.0 and k != total_col}

    ranked = sorted(active.items(), key=lambda kv: kv[1]["median"], reverse=True)
    shown = [(k, v) for k, v in ranked if v["median"] >= args.min_ms]
    folded = [(k, v) for k, v in ranked if v["median"] < args.min_ms]
    folded_sum = sum(v["median"] for _, v in folded)

    print(f"=== GPU passes: {args.label} ===")
    print(f"  capture           : {path.name}, {len(rows)} frames after {args.warmup} warm-up")
    if frame_median is not None:
        print(f"  frame time        : {frame_median:.2f} ms median")
    print(f"  GPU total         : {total_median:.2f} ms ({total_source})")
    print(f"  passes            : {len(active)} active, {len(silent)} never fired")
    for k, v in shown[:20]:
        share = 100.0 * v["median"] / total_median if total_median else 0.0
        print(f"    {k[4:]:<34} {v['median']:8.3f} ms  {share:5.1f} %")
    if folded:
        print(f"    {'(' + str(len(folded)) + ' passes below threshold)':<34} {folded_sum:8.3f} ms")

    # ------------------------------------------------------------------------------------------
    stamp = datetime.now().strftime("%Y%m%d_%H%M%S")
    OUT.mkdir(parents=True, exist_ok=True)

    L = []
    L.append(f"# GPU frame by pass: {args.label} -- {datetime.now().strftime('%Y-%m-%d %H:%M')}\n")
    L.append(f"**Capture.** `{path.name}`, {len(rows)} frames after dropping {args.warmup} warm-up "
             f"frames, medians over the window. Frame cap removed and the scene settled before the "
             f"capture opened (`unrealvis.GpuPasses`).\n")
    if frame_median is not None:
        L.append(f"**Frame time** {frame_median:.2f} ms median. "
                 f"**GPU total** {total_median:.2f} ms, from `{total_source}`.\n")

    L.append("| pass | median ms | share of GPU | min | max |")
    L.append("| --- | --- | --- | --- | --- |")
    for k, v in shown:
        share = 100.0 * v["median"] / total_median if total_median else 0.0
        name = k[4:]
        bold = any(t in name.lower() for t in KEY_PASSES)
        cell = f"**{name}**" if bold else name
        L.append(f"| {cell} | **{v['median']:.3f}** | {share:.1f} % | {v['min']:.3f} | {v['max']:.3f} |")
    if folded:
        L.append(f"| *{len(folded)} passes below {args.min_ms} ms* | {folded_sum:.3f} | "
                 f"{100.0*folded_sum/total_median if total_median else 0:.1f} % | -- | -- |")
    L.append("")

    if silent:
        L.append(f"**Passes that never fired** ({len(silent)}): "
                 + ", ".join(f"`{s[4:]}`" for s in silent[:30])
                 + (" ..." if len(silent) > 30 else "")
                 + ". Listed rather than dropped: a pass that costs nothing and a pass that never "
                   "executed are different facts, and only one of them is a result.\n")

    md = OUT / f"gpu_passes_{args.label}_{stamp}.md"
    md.write_text("\n".join(L), encoding="utf-8")

    payload = {
        "label": args.label, "capture": str(path), "frames": len(rows), "warmup": args.warmup,
        "frame_median_ms": frame_median, "gpu_total_ms": total_median, "total_source": total_source,
        "passes": {k[4:]: v for k, v in stats.items()},
        "silent": [s[4:] for s in silent],
    }
    (OUT / f"gpu_passes_{args.label}_{stamp}.json").write_text(json.dumps(payload, indent=2),
                                                               encoding="utf-8")
    print(f"\n  report -> {md}")


if __name__ == "__main__":
    main()
