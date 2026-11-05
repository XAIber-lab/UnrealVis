"""Where the biggest pores ARE, in coordinates a camera can be aimed at.

WHY THIS EXISTS. The defect figure (B2) was designed around the band and the design did not survive
the measurement: the low band `0.00-0.30` holds 85.7 % of the surface (ct_pore_band), so turning it on
paints essentially the whole cut face and selects nothing. The run of 5 Aug 14:23 shows exactly that --
a cut face uniformly red -- and the honest conclusion is that a defect figure cannot be made by
COLOURING. It has to be made by LOOKING at a defect, which means the camera has to be aimed at one,
which means something has to know where they are. The volume knows.

WHAT IT ANSWERS FIRST, before any figure is planned: how big is the biggest pore, as a fraction of the
specimen? That number decides whether a "defect figure" is a photograph of an object or a crater at
50x with no context, and it is not currently written down anywhere.

COORDINATES. Output is the centroid of each pore as a FRACTION of the isosurface's own bounding box,
per axis, in the mesh's (x, y, z) order. Fractions rather than world units on purpose: the exported
mesh is centred on its vertex mean and scaled so its longest axis spans 300 uu (ct_export_mesh), and
the actor then carries a level scale on top of that. A fraction of the bounding box survives all three
transforms untouched, so the engine side can resolve it against the bounds it measures itself and
neither side has to know what the other did.

The material bounding box stands in for the isosurface's: the surface IS the material's boundary, so
the two agree to within a voxel, and this avoids running marching cubes on 630 M voxels to learn a
number that six boolean reductions already give.

⚠️ HANDEDNESS IS NOT ASSUMED. glTF is right-handed and UE is left-handed, and the import may mirror an
axis. This script does not guess: it emits the fractions in mesh order and the engine command shoots
the axis-flip variants once, so the convention is settled by an image and then recorded.

Usage:  python scripts/ct_pore_targets.py [XCT_H] [--slices 192] [--top 20] [--min-pore 2000]
"""

from __future__ import annotations

import argparse
import json
import sys
import time
from datetime import datetime
from pathlib import Path

import numpy as np
from scipy import ndimage

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ct_iso_bench import extract, load_volume  # noqa: E402
from ct_pore_band import OTSU, label_void  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "data" / "numbers"


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("name", nargs="?", default="XCT_H")
    ap.add_argument("--slices", type=int, default=192,
                    help="central slices to use, matching ct_pore_band so both describe the same pores")
    ap.add_argument("--top", type=int, default=20)
    ap.add_argument("--min-pore", type=int, default=2000,
                    help="voxel floor. 2000 is the size control of ct_pore_band, where the enrichment "
                         "was still 2.36x -- i.e. the smallest size at which a component is a pore "
                         "rather than possibly threshold noise")
    args = ap.parse_args()

    t0 = time.perf_counter()
    vol_full, *_ = load_volume(extract(args.name))
    zt = vol_full.shape[0]

    if args.slices and args.slices < zt:
        z0 = (zt - args.slices) // 2
        z1 = z0 + args.slices
    else:
        z0, z1 = 0, zt
    vol = vol_full[z0:z1]
    del vol_full

    iso = OTSU[args.name]
    print(f"[{args.name}] {zt} slices, crop {z0}..{z1} -> {vol.shape}, iso {iso}")

    # The material bounding box, in CROP coordinates, then lifted back to full-volume z.
    material = vol >= iso
    ax_z = np.flatnonzero(material.any(axis=(1, 2)))
    ax_y = np.flatnonzero(material.any(axis=(0, 2)))
    ax_x = np.flatnonzero(material.any(axis=(0, 1)))
    if not (len(ax_z) and len(ax_y) and len(ax_x)):
        raise SystemExit("no material above the threshold -- nothing to aim at")

    # (z, y, x) mins and maxs, z in FULL-volume indices so the fractions describe the exported mesh
    # and not the crop. The crop is a window on the same object; the mesh was built from all of it.
    bmin = np.array([ax_z[0] + z0, ax_y[0], ax_x[0]], dtype=np.float64)
    bmax = np.array([ax_z[-1] + z0, ax_y[-1], ax_x[-1]], dtype=np.float64)
    span = np.maximum(bmax - bmin, 1.0)
    del material

    print(f"  material bbox (z,y,x): {bmin.astype(int).tolist()} .. {bmax.astype(int).tolist()}"
          f"  span {span.astype(int).tolist()} voxels")
    # Console stays ASCII: this repo's terminal is cp1252 and a warning that crashes the run it is
    # warning about is worse than no warning. The markdown report carries the full text.
    print("  NOTE: z span is measured on the crop, so it is a LOWER bound on the specimen's height.")

    labels, sizes, n, lateral, zclipped = label_void(vol, iso)
    del vol

    # Enclosed = neither reaching a lateral face (that is the air around the specimen) nor clipped
    # by the crop in z. Clipped ones are kept by ct_pore_band for statistics but are useless as
    # targets: their centroid is an artefact of where the crop fell, not of where the pore is.
    excluded = set(lateral) | set(zclipped) | {0}
    candidates = [(int(s), int(lab)) for lab, s in enumerate(sizes)
                  if lab not in excluded and s >= args.min_pore]
    candidates.sort(reverse=True)
    print(f"  {n:,} void components; {len(candidates):,} enclosed and >= {args.min_pore:,} voxels")

    if not candidates:
        raise SystemExit("no pore survives the floor -- lower --min-pore")

    top = candidates[:args.top]
    # Unweighted centroid: every voxel of a component counts the same, so the input is just a mask.
    centroids = ndimage.center_of_mass(labels.astype(bool), labels, [lab for _, lab in top])

    # Equivalent diameter of a sphere of the same volume: the honest single number for "how big",
    # and the one that says whether this is photographable.
    rows = []
    for (size, lab), c in zip(top, centroids):
        cz, cy, cx = float(c[0]) + z0, float(c[1]), float(c[2])
        frac = (np.array([cz, cy, cx]) - bmin) / span          # (fz, fy, fx) in [0,1]
        d_vox = (6.0 * size / np.pi) ** (1.0 / 3.0)
        rows.append({
            "label": lab,
            "voxels": size,
            "equivalent_diameter_voxels": d_vox,
            "centroid_voxel_zyx": [cz, cy, cx],
            # Mesh order is (x, y, z): ct_export_mesh permutes verts[:, [2, 1, 0]].
            "fraction_xyz": [float(frac[2]), float(frac[1]), float(frac[0])],
            "diameter_frac_of_x_span": float(d_vox / span[2]),
        })

    print(f"\n  {'#':>3}  {'voxels':>9}  {'eq.diam':>8}  {'% of x span':>11}   fraction (x, y, z)")
    for i, r in enumerate(rows):
        fx, fy, fz = r["fraction_xyz"]
        print(f"  {i:>3}  {r['voxels']:>9,}  {r['equivalent_diameter_voxels']:>8.1f}"
              f"  {100 * r['diameter_frac_of_x_span']:>10.3f} %   ({fx:.4f}, {fy:.4f}, {fz:.4f})")

    biggest = rows[0]
    payload = {
        "name": args.name,
        "generated": datetime.now().isoformat(timespec="seconds"),
        "iso": iso,
        "slices_total": int(zt),
        "crop": [int(z0), int(z1)],
        "min_pore": args.min_pore,
        "material_bbox_min_zyx": bmin.tolist(),
        "material_bbox_max_zyx": bmax.tolist(),
        "material_bbox_span_zyx": span.tolist(),
        "candidates": len(candidates),
        "targets": rows,
    }
    stamp = datetime.now().strftime("%Y%m%d_%H%M%S")
    (OUT / f"ct_pore_targets_{args.name}_{stamp}.json").write_text(
        json.dumps(payload, indent=2), encoding="utf-8")

    L = []
    L.append(f"# CT pore targets: {args.name} -- {datetime.now():%Y-%m-%d %H:%M}\n")
    L.append("**The question this answers before the figure is designed.** A defect figure has to be "
             "aimed at a defect, and nothing in the repo said where they are or how big they get. The "
             "band cannot do the aiming: it holds 85.7 % of the surface (ct_pore_band), which the run "
             "of 5 Aug 14:23 shows as a cut face painted uniformly red.\n")
    L.append(f"**Volume.** {zt} slices, crop {z0}..{z1}. Otsu iso = {iso}. Material bounding box spans "
             f"{int(span[2])} x {int(span[1])} x {int(span[0])} voxels (x, y, z); the z span is measured "
             f"on the crop and is a lower bound.\n")
    L.append(f"**{len(candidates):,} enclosed components of at least {args.min_pore:,} voxels.** That "
             f"floor is the size control of `ct_pore_band`, where the enrichment still read 2.36x: below "
             f"it a component is as plausibly threshold noise as a pore.\n")
    L.append(f"## The biggest pore is {100 * biggest['diameter_frac_of_x_span']:.3f} % of the specimen's width\n")
    L.append(f"{biggest['voxels']:,} voxels, equivalent sphere diameter "
             f"{biggest['equivalent_diameter_voxels']:.1f} voxels against a specimen "
             f"{int(span[2])} voxels across. **This is the number that decides what a defect figure can "
             f"be**: a feature at that scale is not visible in a frame that contains the whole specimen, "
             f"so the figure is necessarily a magnified view, and the magnification is "
             f"~{1.0 / max(biggest['diameter_frac_of_x_span'], 1e-9):.0f}x if the pore is to fill it.\n")
    L.append("| # | voxels | eq. diameter (vox) | % of x span | fraction (x, y, z) |")
    L.append("| --- | --- | --- | --- | --- |")
    for i, r in enumerate(rows):
        fx, fy, fz = r["fraction_xyz"]
        L.append(f"| {i} | {r['voxels']:,} | {r['equivalent_diameter_voxels']:.1f} | "
                 f"{100 * r['diameter_frac_of_x_span']:.3f} % | ({fx:.4f}, {fy:.4f}, {fz:.4f}) |")
    L.append("")
    L.append("**Coordinates are fractions of the isosurface's bounding box, in mesh (x, y, z) order.** "
             "Not world units: the mesh is centred on its vertex mean and scaled to a 300 uu longest "
             "axis, and the actor carries a level scale on top. A bounding-box fraction survives all "
             "three, so the engine resolves it against bounds it measures itself.\n")
    L.append("⚠️ **Handedness is not assumed here.** glTF is right-handed, UE is left-handed, and the "
             "import may mirror an axis. The engine command shoots the axis-flip variants once and the "
             "convention is settled by an image rather than by an assumption.\n")
    (OUT / f"ct_pore_targets_{args.name}_{stamp}.md").write_text("\n".join(L), encoding="utf-8")

    print(f"\n  wrote data/numbers/ct_pore_targets_{args.name}_{stamp}.md (+ .json)"
          f"   [{time.perf_counter() - t0:.0f}s]")


if __name__ == "__main__":
    main()
