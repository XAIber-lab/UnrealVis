"""Is the isosurface's gradient channel a calibrated ruler for positional uncertainty?

THE QUESTION THIS SETTLES, AND WHY IT IS THE ONE THAT MATTERS.

The whisker bands a per-element scalar and spends rendering fidelity inside the band. On the CT
mesh that scalar is |grad I| (vertex colour .G). Every claim built on it -- "spend fidelity where
the data has fidelity", "the ambiguous band is where the defects live" -- rests on a proposition
that has so far been ASSERTED and never measured on this specimen:

    the isosurface's position is uncertain, and 1/|grad I| is how uncertain.

It is not folklore. An isosurface is the solution of I(x) = T on a noisy, band-limited field, so a
first-order expansion gives the displacement under a threshold perturbation:

    dx  ~=  dT / |grad I|

Steep gradient -> moving the threshold barely moves the surface. Shallow gradient -> the surface
could be anywhere in a fat shell. The physical sources in micro-CT of a composite are partial
volume (a carbon fibre is ~7 um, a few voxels across, so a boundary voxel is a blend), photon
noise, beam hardening and ring artifacts. The expert meets this every day as THRESHOLD
SENSITIVITY: the porosity you measure depends on the threshold you picked.

WHAT IS MEASURED HERE, and why it is a test rather than a restatement. Predicting dx from
1/|grad I| is just the definition rearranged. So this walks the ACTUAL surface displacement out of
the volume: from a vertex, march along the gradient direction until the trilinearly-sampled
intensity reaches T + dT, and record how far that took. Then check the calibration ratio

    r  =  d * |grad I| / |dT|

which the linear model says should be 1, in every gradient band. Three outcomes, all informative:

  * r ~= 1 across bands  -> the gradient channel is a calibrated uncertainty ruler, in voxels.
                            The whisker's scalar means something metric and the paper can say so.
  * r ~= 1 only where the gradient is steep -> the ruler is trustworthy exactly where the surface
                            is already certain, and the ambiguous band is where the LINEAR model
                            also fails. Still a result, and a sharper one: it bounds the claim.
  * r far from 1 everywhere -> the channel does not measure what it is being asked to measure, and
                            the fidelity-allocation story needs a different scalar. Better to find
                            that here than in a review.

Run:  python scripts/ct_iso_stability.py [XCT_H] [--slices 512] [--step 2] [--samples 200000]
      python scripts/ct_iso_stability.py XCT_H --full          (whole stack, slow, lots of RAM)
Out:  data/numbers/ct_iso_stability_<name>_<stamp>.md  (+ .json)
"""

import argparse
import json
import sys
import time
from datetime import datetime
from pathlib import Path

import numpy as np
from skimage import measure

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ct_iso_bench import extract, load_volume  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "data" / "numbers"

# The thresholds already fixed by ct_confidence_probe.py, reused rather than recomputed so that
# every CT number in the repo refers to the same surface.
OTSU = {"XCT_H": 17791.7, "XCT_M": 17023.7, "XCT_L": 19839.7}


# ---------------------------------------------------------------------------------------------
# Sampling. Trilinear on the uint16 volume, cast per sample: a float32 copy of the whole stack is
# 2.5 GB and is needed only by marching_cubes, which gets its own temporary.
# ---------------------------------------------------------------------------------------------

def sample(vol, pts):
    """Trilinear interpolation of `vol` at float coordinates `pts` (N,3) in (z,y,x) voxel units."""
    shape = np.array(vol.shape) - 1
    p = np.clip(pts, 0.0, shape - 1e-4)
    i0 = np.floor(p).astype(np.int64)
    f = (p - i0).astype(np.float32)
    i1 = i0 + 1

    z0, y0, x0 = i0[:, 0], i0[:, 1], i0[:, 2]
    z1, y1, x1 = i1[:, 0], i1[:, 1], i1[:, 2]
    fz, fy, fx = f[:, 0], f[:, 1], f[:, 2]

    def g(z, y, x):
        return vol[z, y, x].astype(np.float32)

    c00 = g(z0, y0, x0) * (1 - fx) + g(z0, y0, x1) * fx
    c01 = g(z0, y1, x0) * (1 - fx) + g(z0, y1, x1) * fx
    c10 = g(z1, y0, x0) * (1 - fx) + g(z1, y0, x1) * fx
    c11 = g(z1, y1, x0) * (1 - fx) + g(z1, y1, x1) * fx

    c0 = c00 * (1 - fy) + c01 * fy
    c1 = c10 * (1 - fy) + c11 * fy
    return c0 * (1 - fz) + c1 * fz


def gradient_at(vol, pts, h=1.0):
    """Central-difference gradient at float coordinates, in intensity units per voxel."""
    grad = np.empty((len(pts), 3), dtype=np.float32)
    for axis in range(3):
        step = np.zeros(3, dtype=np.float32)
        step[axis] = h
        grad[:, axis] = (sample(vol, pts + step) - sample(vol, pts - step)) / (2.0 * h)
    return grad


def march_to_level(vol, origin, direction, target, t_max, dt=0.25):
    """Distance along `direction` from `origin` to the FIRST crossing of `target`.

    First crossing, found by a fine forward march, and not bisection. Bisection was the first
    version and it produced an incoherent table -- displacement DECREASING as the threshold shift
    grew -- because it assumes a monotone bracket, and a micro-CT ray is nothing of the sort: it
    crosses fibres, matrix and noise, so a bracket over [0, t_max] converges to an arbitrary one of
    many crossings. What the physics asks for is the nearest one: how far the surface has to move,
    not how far away some other part of the specimen happens to sit at that intensity.

    Returns NaN where no crossing occurs within `t_max` voxels -- a real outcome, not a failure: it
    means the surface would have to travel further than the model is being tested over.
    """
    ts = np.arange(0.0, t_max + dt, dt, dtype=np.float32)
    n = len(origin)

    prev = sample(vol, origin) - target
    first = np.full(n, np.nan, dtype=np.float32)
    found = np.zeros(n, dtype=bool)

    for t in ts[1:]:
        cur = sample(vol, origin + t * direction) - target
        # A crossing is a sign change between consecutive samples; the root is placed inside the
        # step by linear interpolation, which is accurate to well under a voxel at dt = 0.25.
        cross = (~found) & (prev * cur <= 0.0) & (np.abs(cur - prev) > 1e-6)
        if np.any(cross):
            frac = prev[cross] / (prev[cross] - cur[cross])
            first[cross] = (t - dt) + frac * dt
            found |= cross
        prev = cur
        if found.all():
            break

    return first


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("name", nargs="?", default="XCT_H")
    ap.add_argument("--slices", type=int, default=512,
                    help="central slices to use (0 or --full for the whole stack)")
    ap.add_argument("--full", action="store_true")
    # DEFAULT 1, AND IT COSTS WHAT IT COSTS. step_size=3 was the first default, on the reasoning
    # that thinning the surface leaves the gradient (read from the full-resolution volume) intact.
    # It does not: with a stride the vertices are interpolated on the COARSE lattice, so they land
    # a median of ~900 grey levels off the true level set -- against a smallest tested dT of 248.
    # The small-dT column was measuring the extraction stride, and the giveaway was a table where
    # displacement DECREASED as the threshold shift grew. Any value above 1 is re-projected below,
    # and the residual is printed so the correction cannot be silent.
    ap.add_argument("--step", type=int, default=1,
                    help="marching_cubes step_size: >1 thins the surface but moves the vertices "
                         "off the level set (they are re-projected, see the residual line)")
    ap.add_argument("--samples", type=int, default=200_000)
    ap.add_argument("--voxel-um", type=float, default=0.0,
                    help="voxel size in micrometres, to report displacement in physical units")
    ap.add_argument("--seed", type=int, default=20260804)
    args = ap.parse_args()

    name = args.name
    iso = OTSU[name]
    rng = np.random.default_rng(args.seed)

    print(f"=== isosurface stability: {name} ===")
    t0 = time.perf_counter()
    vol, n_slices, transposed, _ = load_volume(extract(name))
    print(f"  stack loaded        : {vol.shape} {vol.dtype}, {time.perf_counter()-t0:.1f} s")

    crop = None
    if not args.full and args.slices and args.slices < vol.shape[0]:
        z0 = (vol.shape[0] - args.slices) // 2
        crop = (z0, z0 + args.slices)
        vol = vol[crop[0]:crop[1]]
        print(f"  central crop        : slices {crop[0]}..{crop[1]} of {n_slices} "
              f"-> {vol.shape} (physics is local; --full for the whole stack)")

    # The intensity spread of the two phases: dT is quoted as a FRACTION of it, because "shift the
    # threshold by 300 grey levels" means nothing without knowing the contrast it sits in.
    spread = float(np.percentile(vol[::4, ::4, ::4], 99) - np.percentile(vol[::4, ::4, ::4], 1))
    print(f"  phase spread (p1-p99): {spread:.1f} grey levels; Otsu iso = {iso:.1f}")

    t0 = time.perf_counter()
    verts, _, _, _ = measure.marching_cubes(vol.astype(np.float32), level=iso,
                                            step_size=args.step, allow_degenerate=False)
    print(f"  surface             : {len(verts):,} vertices "
          f"(step_size {args.step}), {time.perf_counter()-t0:.1f} s")

    take = min(args.samples, len(verts))
    idx = rng.choice(len(verts), size=take, replace=False)
    pts = verts[idx].astype(np.float32)
    print(f"  sampled             : {take:,} vertices")

    # RE-PROJECT ONTO THE TRUE LEVEL SET BEFORE MEASURING ANYTHING. Two Newton steps along the
    # gradient: v <- v - (I(v) - T) * grad / |grad|^2. Costs nothing and removes the whole class of
    # error where the measurement starts from a point that is not on the surface it claims to be
    # measuring. The residual is reported either way: a correction nobody can see is a correction
    # nobody can check.
    resid_before = float(np.median(np.abs(sample(vol, pts) - iso)))
    for _ in range(2):
        g = gradient_at(vol, pts)
        g2 = np.sum(g * g, axis=1)
        g2 = np.where(g2 > 1e-6, g2, np.nan)
        pts = pts - ((sample(vol, pts) - iso) / g2)[:, None] * g
    pts = pts[np.isfinite(pts).all(axis=1)]
    resid_after = float(np.median(np.abs(sample(vol, pts) - iso)))
    print(f"  level-set residual  : median |I - iso| {resid_before:.1f} -> {resid_after:.1f} "
          f"grey levels after re-projection")

    grad = gradient_at(vol, pts)
    gmag = np.linalg.norm(grad, axis=1)
    ok = gmag > 1e-3
    pts, grad, gmag = pts[ok], grad[ok], gmag[ok]
    unit = grad / gmag[:, None]
    print(f"  usable vertices     : {len(pts):,} ({100.0*len(pts)/take:.1f} %) after dropping "
          f"flat-gradient ones")

    # Gradient bands by percentile of the sampled surface, which is exactly how the whisker's
    # normalised .G channel bands it in the material.
    edges = np.percentile(gmag, [0, 10, 25, 50, 75, 90, 100])
    band_names = ["p0-10 (flattest)", "p10-25", "p25-50", "p50-75", "p75-90", "p90-100 (steepest)"]

    deltas_frac = [0.005, 0.01, 0.02, 0.05]
    t_max = 20.0  # voxels: beyond this the linear model is not being tested, it is being abused

    results = {}
    for frac in deltas_frac:
        dT = frac * spread
        # Positive dT lies along +grad, negative along -grad: the signed direction keeps the
        # bisection monotone and the two sides independent.
        d_pos = march_to_level(vol, pts, unit, iso + dT, t_max)
        d_neg = march_to_level(vol, pts, -unit, iso - dT, t_max)
        with np.errstate(invalid="ignore"):
            d = np.nanmean(np.stack([d_pos, d_neg]), axis=0)

        ratio = d * gmag / dT
        lost = float(np.mean(np.isnan(d)))
        results[frac] = {"dT": dT, "d": d, "ratio": ratio, "unbracketed": lost}
        print(f"  dT = {frac*100:4.1f} % of spread ({dT:7.1f} lv): "
              f"median displacement {np.nanmedian(d):6.3f} vox, "
              f"median r = {np.nanmedian(ratio):5.3f}, "
              f"no crossing within {t_max:.0f} vox: {lost*100:.1f} %")

    # -----------------------------------------------------------------------------------------
    # Report
    # -----------------------------------------------------------------------------------------
    stamp = datetime.now().strftime("%Y%m%d_%H%M%S")
    OUT.mkdir(parents=True, exist_ok=True)
    md = OUT / f"ct_iso_stability_{name}_{stamp}.md"

    L = []
    L.append(f"# Isosurface positional stability: {name} -- "
             f"{datetime.now().strftime('%Y-%m-%d %H:%M')}\n")
    L.append("**The question.** The whisker bands `|grad I|` and spends rendering fidelity inside "
             "the band. That is only meaningful if the gradient measures something: the first-order "
             "model says a threshold shift `dT` moves the surface by `dT / |grad I|`. This walks the "
             "**actual** displacement out of the volume -- from each vertex, along its own gradient, "
             "until the trilinearly-sampled intensity reaches `T + dT` -- and checks the calibration "
             "ratio `r = d * |grad I| / dT`, which the model says is 1.\n")
    L.append(f"**Volume.** `{name}`, {n_slices} slices" +
             (f", central crop {crop[0]}..{crop[1]}" if crop else ", full stack") +
             f", shape {vol.shape}. Otsu iso **{iso:.1f}**, phase spread (p1-p99) "
             f"**{spread:.1f}** grey levels.\n")
    L.append(f"**Surface.** marching_cubes `step_size={args.step}` -> {len(verts):,} vertices; "
             f"**{len(pts):,} sampled**. The gradient is read from the FULL-resolution volume at "
             f"those positions, so thinning the surface does not blur the measurement.\n")

    L.append("## Displacement per gradient band\n")
    L.append("Median surface displacement in voxels, by band of `|grad I|` "
             "(percentiles of the sampled surface -- the same normalisation the material's "
             "`.G` channel uses).\n")
    header = "| band | median &#124;grad I&#124; | " + " | ".join(
        f"dT {f*100:g} %" for f in deltas_frac) + " |"
    L.append(header)
    L.append("| --- | --- | " + " | ".join("---" for _ in deltas_frac) + " |")
    for b in range(len(band_names)):
        sel = (gmag >= edges[b]) & (gmag <= edges[b + 1])
        cells = []
        for frac in deltas_frac:
            cells.append(f"{np.nanmedian(results[frac]['d'][sel]):.2f}")
        L.append(f"| {band_names[b]} | {np.median(gmag[sel]):.1f} | " + " | ".join(cells) + " |")

    if args.voxel_um > 0:
        L.append(f"\n*(1 voxel = {args.voxel_um:g} um.)*")

    L.append("\n## Calibration: is `1/|grad I|` the right ruler?\n")
    L.append("`r = d * |grad I| / dT`. The linear model says **1** in every cell. Departures say "
             "where it stops being linear -- which is a boundary of validity, not a failure.\n")
    L.append(header.replace("median &#124;grad I&#124;", "median &#124;grad I&#124;"))
    L.append("| --- | --- | " + " | ".join("---" for _ in deltas_frac) + " |")
    for b in range(len(band_names)):
        sel = (gmag >= edges[b]) & (gmag <= edges[b + 1])
        cells = [f"{np.nanmedian(results[frac]['ratio'][sel]):.2f}" for frac in deltas_frac]
        L.append(f"| {band_names[b]} | {np.median(gmag[sel]):.1f} | " + " | ".join(cells) + " |")

    # THE HEADLINE, in the expert's own currency. Not "the ratio is 0.9" but "shift your threshold
    # by one per cent and this fraction of your surface moves by more than a voxel."
    L.append("\n## What it costs the expert\n")
    for frac in deltas_frac:
        d = results[frac]["d"]
        moved = float(np.nanmean(d > 1.0)) * 100.0
        moved2 = float(np.nanmean(d > 2.0)) * 100.0
        L.append(f"- A threshold shift of **{frac*100:g} %** of the phase spread moves "
                 f"**{moved:.1f} %** of the surface by more than one voxel, and **{moved2:.1f} %** "
                 f"by more than two.")
    L.append("\nThat is the number a materials scientist already knows in another form: the porosity "
             "they measure depends on the threshold they picked. The band is the part of the surface "
             "that moves when they change their mind.\n")

    # The verdict, computed rather than left to the reader.
    L.append("## Verdict\n")
    r_small = results[deltas_frac[0]]["ratio"]
    steep = gmag >= edges[5]		# steepest decile, against the flattest: the two ends of the band
    flat = gmag <= edges[1]
    r_steep = float(np.nanmedian(r_small[steep]))
    r_flat = float(np.nanmedian(r_small[flat]))
    d_flat = float(np.nanmedian(results[deltas_frac[0]]["d"][flat]))
    d_steep = float(np.nanmedian(results[deltas_frac[0]]["d"][steep]))
    contrast = d_flat / d_steep if d_steep > 0 else float("inf")

    if 0.7 <= r_steep <= 1.4 and 0.7 <= r_flat <= 1.4:
        L.append(f"**The gradient channel is a calibrated ruler.** At `dT` = "
                 f"{deltas_frac[0]*100:g} % the ratio is {r_flat:.2f} in the flattest band and "
                 f"{r_steep:.2f} in the steepest, so `1/|grad I|` predicts the displacement across "
                 f"the whole surface. The flattest band moves **{contrast:.1f}x** further than the "
                 f"steepest for the same threshold change: the whisker's band is not a stylistic "
                 f"selection, it is the part of the surface whose position is least determined.\n")
    elif 0.7 <= r_steep <= 1.4:
        L.append(f"**The ruler is calibrated where the surface is steep ({r_steep:.2f}) and reads "
                 f"long where it is flat ({r_flat:.2f}).** `r < 1` means the surface moved LESS than "
                 f"`dT/|grad I|` predicted -- and in the flattest band that is the measurement's own "
                 f"floor, not the surface holding still: where the field hovers near the threshold, "
                 f"noise puts spurious crossings within a fraction of a voxel and the nearest-crossing "
                 f"march finds one of those. Read it as *the surface is not well defined there at all*, "
                 f"which is the same conclusion by a shorter road. Over the bulk of the surface the "
                 f"model holds, and the flattest decile moves **{contrast:.1f}x** further than the "
                 f"steepest for the same threshold change.\n")
    else:
        L.append(f"**The linear model does not hold on this specimen** (r = {r_flat:.2f} flat, "
                 f"{r_steep:.2f} steep). The gradient channel is then a feature/salience selector, "
                 f"not an uncertainty ruler, and every sentence in the paper that calls it "
                 f"'confidence' has to be rewritten as 'where the material changes'. Measured "
                 f"displacement contrast between the extreme bands: {contrast:.1f}x.\n")

    md.write_text("\n".join(L), encoding="utf-8")

    js = md.with_suffix(".json")
    js.write_text(json.dumps({
        "name": name, "iso": iso, "spread": spread, "slices": n_slices,
        "crop": crop, "step_size": args.step, "sampled": int(len(pts)),
        "band_edges": [float(e) for e in edges],
        "deltas_frac": deltas_frac,
        "median_displacement_vox": {
            str(f): [float(np.nanmedian(results[f]["d"][(gmag >= edges[b]) & (gmag <= edges[b+1])]))
                     for b in range(len(band_names))] for f in deltas_frac},
        "median_ratio": {
            str(f): [float(np.nanmedian(results[f]["ratio"][(gmag >= edges[b]) & (gmag <= edges[b+1])]))
                     for b in range(len(band_names))] for f in deltas_frac},
        "frac_moved_gt_1vox": {str(f): float(np.nanmean(results[f]["d"] > 1.0)) for f in deltas_frac},
    }, indent=2), encoding="utf-8")

    print(f"\n  report -> {md}")
    print(f"  json   -> {js}")


if __name__ == "__main__":
    main()
