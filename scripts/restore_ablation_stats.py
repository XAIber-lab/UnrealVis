"""Put the sampled windows back into data/numbers/ablation_latest.json.

WHY THIS EXISTS
---------------
AblationRunner wrote every stat (median/min/max/spread_pct plus frames_sampled) but read back only
the flat medians. A cell that survived a load -> save round trip therefore reached disk with its
window erased: min = max = spread = 0, frames_sampled = 0. The medians were never wrong; the
dispersion behind them was simply dropped, and nothing downstream could tell a 120-frame window
from a single frame.

The read path is fixed in C++ (AblationRunner.cpp, ReadSample), so no future run loses a window.
This script repairs the file that already lost one, from the run files where each cell was measured.

RULE: a window is restored only when the run file's medians match the current file EXACTLY (frame
baseline and optimized, 1e-4). Same numbers means same measurement, so the window belongs to it. A
mismatch is reported and nothing is written for that cell -- restoring a window onto a different
measurement would fabricate dispersion, which is the failure this script is repairing.

Usage:  python scripts/restore_ablation_stats.py [--write]
        Without --write it only reports.
"""

import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
NUMBERS = ROOT / "data" / "numbers"
TARGET = NUMBERS / "ablation_latest.json"


def read_json(path):
    """UE writes UTF-16 with a BOM; hand-curated files are UTF-8. Both have to load."""
    raw = path.read_bytes()
    if raw[:2] in (b"\xff\xfe", b"\xfe\xff"):
        return json.loads(raw.decode("utf-16")), "utf-16"
    return json.loads(raw.decode("utf-8-sig")), "utf-8"


def key(cell):
    """(regime, index, pose). Pose is the third key of a cell; None and '' are the same pose."""
    return (cell.get("regime"), cell.get("opt_index"), cell.get("pose") or "")


def sampled(cell):
    return cell.get("baseline", {}).get("frames_sampled", 0) > 0


def medians_match(a, b):
    for phase in ("baseline", "optimized"):
        if abs(a[phase]["frame_ms"] - b[phase]["frame_ms"]) > 1e-4:
            return False
    return True


def main():
    write = "--write" in sys.argv

    target, encoding = read_json(TARGET)

    # Newest run first: a later measurement of the same cell is the one that produced these medians.
    runs = sorted(NUMBERS.glob("ablation_run_*.json"), reverse=True)
    donors = {}
    for path in runs:
        try:
            data, _ = read_json(path)
        except Exception as exc:  # a truncated run file must not stop the repair
            print(f"  ! skipped {path.name}: {exc}")
            continue
        for cell in data.get("cells", []):
            if sampled(cell):
                donors.setdefault(key(cell), []).append((path.name, cell))

    restored, already, missing, conflict = [], [], [], []

    for cell in target.get("cells", []):
        k = key(cell)
        if sampled(cell):
            already.append(k)
            continue

        match = None
        for name, donor in donors.get(k, []):
            if medians_match(cell, donor):
                match = (name, donor)
                break

        if match is None:
            (conflict if donors.get(k) else missing).append(k)
            continue

        name, donor = match
        for phase in ("baseline", "optimized"):
            cell[phase]["frames_sampled"] = donor[phase]["frames_sampled"]
            cell[phase]["stats"] = donor[phase]["stats"]
        if "baseline_drift_pct" in donor:
            cell["baseline_drift_pct"] = donor["baseline_drift_pct"]
        restored.append((k, name, donor["baseline"]["frames_sampled"]))

    print(f"{TARGET.name}: {len(target.get('cells', []))} cells, encoding {encoding}\n")
    print(f"  already windowed : {len(already)}")
    print(f"  restored         : {len(restored)}")
    for k, name, n in restored:
        print(f"      {k[0]:<14} idx {k[1]:>3}  pose {k[2] or '(default)':<12} <- {name}  ({n} frames)")
    if conflict:
        print(f"  MEDIANS DISAGREE : {len(conflict)}  (a window exists but for different numbers)")
        for k in conflict:
            print(f"      {k}")
    if missing:
        print(f"  no donor found   : {len(missing)}")
        for k in missing:
            print(f"      {k}")

    if not write:
        print("\nreport only -- pass --write to save")
        return

    backup = TARGET.with_suffix(".json.bak")
    backup.write_bytes(TARGET.read_bytes())
    text = json.dumps(target, indent=4, ensure_ascii=False)
    TARGET.write_bytes(text.encode("utf-16" if encoding == "utf-16" else "utf-8"))
    print(f"\nwrote {TARGET.name} ({len(text)} chars), backup at {backup.name}")


if __name__ == "__main__":
    main()
