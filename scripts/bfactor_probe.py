"""Is there a real per-atom 'data quality' scalar in our molecular datasets?

The two-way whisker is supposed to steer fidelity by 'data quality'. In molecular data the
field-standard per-atom quality scalar already exists: the B-factor (temperature factor) --
positional uncertainty / disorder of each atom -- plus occupancy.

This probes whether those fields are actually POPULATED and INFORMATIVE in our entries, or
degenerate (all-equal, all-zero), which is common in fitted cryo-EM models. If degenerate,
the whisker needs a different scalar for that dataset and we must say so.

Run: python scripts/bfactor_probe.py
"""

import gzip
import json
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parent.parent
RAW = ROOT / "data" / "raw"
OUT = ROOT / "data" / "numbers"

ENTRIES = ["3J3Q", "3J3Y", "8B0X", "3SYJ", "1EQU"]


def read_cols(path):
    """Pull B_iso_or_equiv and occupancy out of the mmCIF atom_site loop."""
    col, b, occ = {}, [], []
    in_loop = False
    with gzip.open(path, "rt", encoding="utf-8", errors="replace") as fh:
        for line in fh:
            if line.startswith("_atom_site."):
                col[line.strip().split(".", 1)[1]] = len(col)
                in_loop = True
                continue
            if in_loop and line.startswith(("ATOM", "HETATM")):
                f = line.split()
                if "B_iso_or_equiv" in col:
                    try:
                        b.append(float(f[col["B_iso_or_equiv"]]))
                    except (ValueError, IndexError):
                        pass
                if "occupancy" in col:
                    try:
                        occ.append(float(f[col["occupancy"]]))
                    except (ValueError, IndexError):
                        pass
            elif in_loop and b and line.startswith("#"):
                break
    return np.array(b), np.array(occ)


def describe(name, v):
    if v.size == 0:
        return f"    {name:10}: ABSENT"
    uniq = np.unique(v)
    if uniq.size == 1:
        return f"    {name:10}: DEGENERATE - every atom = {uniq[0]:g}  (unusable as a scalar)"
    return (f"    {name:10}: min={v.min():8.2f}  p25={np.percentile(v,25):8.2f}  "
            f"med={np.median(v):8.2f}  p75={np.percentile(v,75):8.2f}  max={v.max():8.2f}  "
            f"| distinct={uniq.size:,}")


results = {}
for e in ENTRIES:
    gz = RAW / f"{e}.cif.gz"
    if not gz.exists():
        print(f"[skip] {e} not downloaded")
        continue

    b, occ = read_cols(gz)
    print(f"\n=== {e} ===")
    print(describe("B-factor", b))
    print(describe("occupancy", occ))

    rec = {"atoms": int(b.size)}
    if b.size and np.unique(b).size > 1:
        # How much of the structure would a whisker range actually select?
        lo, hi = np.percentile(b, [25, 75])
        rec.update({
            "bfactor_min": float(b.min()), "bfactor_max": float(b.max()),
            "bfactor_median": float(np.median(b)),
            "bfactor_distinct": int(np.unique(b).size),
            "bfactor_iqr": [float(lo), float(hi)],
            "usable_as_whisker_scalar": True,
        })
        # A whisker set to "well-determined atoms only" (below median) selects this fraction:
        print(f"    -> a whisker on the lowest-B quartile selects "
              f"{(b <= lo).mean()*100:.1f}% of atoms ({(b<=lo).sum():,})")
        print(f"    -> highest-B quartile (worst-determined) is "
              f"{(b >= hi).mean()*100:.1f}% ({(b>=hi).sum():,})")
    else:
        rec["usable_as_whisker_scalar"] = False
    results[e] = rec

OUT.mkdir(parents=True, exist_ok=True)
(OUT / "bfactor.json").write_text(json.dumps(results, indent=2), encoding="utf-8")
print(f"\nwrote {OUT / 'bfactor.json'}")
