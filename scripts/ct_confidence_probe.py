"""Is there a per-voxel 'data confidence' scalar in the micro-CT volume?

The molecular analogue of data quality is the B-factor. For a segmented CT volume the natural
analogue is CLASSIFICATION CONFIDENCE: how far a voxel's intensity sits from the isovalue that
separates material from void. Voxels near the threshold are ambiguous -- partial-volume effects,
noise, thin walls -- and they are exactly where a defect boundary lives.

This measures whether that ambiguous band is a real, rich signal or a negligible sliver.

Run: python scripts/ct_confidence_probe.py [XCT_H]
"""

import json
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ct_iso_bench import extract, load_volume  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "data" / "numbers"

name = sys.argv[1] if len(sys.argv) > 1 else "XCT_H"
OTSU = {"XCT_H": 17791.7, "XCT_M": 17023.7, "XCT_L": 19839.7}[name]

vol, n_slices, transposed, _ = load_volume(extract(name))
v = vol.astype(np.float32)

# Confidence = |intensity - isovalue|, normalised by the intensity spread of the two phases.
# A voxel far from the threshold is confidently material or confidently void.
spread = float(np.percentile(v, 99) - np.percentile(v, 1))
conf = np.abs(v - OTSU) / spread

print(f"=== {name} ===")
print(f"  isovalue (Otsu)     : {OTSU:,.1f}")
print(f"  intensity p1..p99   : {np.percentile(v,1):,.0f} .. {np.percentile(v,99):,.0f}  (spread {spread:,.0f})")
print(f"  voxels              : {v.size:,}")
print()
print("  Ambiguous band = voxels whose intensity is within X% of the spread from the isovalue.")
print("  These are the voxels whose material/void classification is NOT trustworthy.")
print()
print(f"  {'band':>8} {'voxels':>15} {'% of volume':>12}")
bands = {}
for pct in (0.02, 0.05, 0.10, 0.20):
    n = int((conf < pct).sum())
    bands[f"within_{int(pct*100)}pct"] = {"voxels": n, "fraction": round(n / v.size, 5)}
    print(f"  {pct*100:6.0f}% {n:>15,} {n/v.size*100:>11.2f}%")

# Is the scalar rich, or does everything sit at one extreme?
print()
q = np.percentile(conf, [10, 25, 50, 75, 90])
print(f"  confidence percentiles (0 = on the threshold, 1 = maximally confident):")
print(f"    p10={q[0]:.3f}  p25={q[1]:.3f}  med={q[2]:.3f}  p75={q[3]:.3f}  p90={q[4]:.3f}")

verdict = bands["within_10pct"]["fraction"]
print()
if 0.01 < verdict < 0.5:
    print(f"  VERDICT: usable. The ambiguous band is {verdict*100:.1f}% of the volume -- large enough")
    print(f"           to be worth isolating, small enough that culling the rest actually pays.")
else:
    print(f"  VERDICT: NOT usable as a whisker scalar ({verdict*100:.1f}% ambiguous).")

OUT.mkdir(parents=True, exist_ok=True)
path = OUT / "ct_confidence.json"
data = json.loads(path.read_text()) if path.exists() else {}
data[name] = {
    "isovalue": OTSU,
    "intensity_spread_p1_p99": spread,
    "voxels": int(v.size),
    "ambiguous_bands": bands,
    "confidence_percentiles": {"p10": float(q[0]), "p25": float(q[1]), "median": float(q[2]),
                               "p75": float(q[3]), "p90": float(q[4])},
}
path.write_text(json.dumps(data, indent=2), encoding="utf-8")
print(f"\nwrote {path}")
