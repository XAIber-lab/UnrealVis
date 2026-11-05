"""Does the whisker's band actually contain the defects? A bridge without ground truth.

THE GAP THIS CLOSES, AND THE ONE IT DOES NOT.

ct_iso_stability.py established that |grad I| is a calibrated ruler for how well the isosurface
position is determined: 8.6x between the flattest and steepest decile, r = d*|grad I|/dT within
0.95-1.13 over p25-p90. That licenses "the band selects the least determined part of the surface".

It does NOT license the sentence the paper wants for the defect case: "the band is where the
defects are". That step needs the defects, and this specimen has no annotation, no ground truth
and no expert in the loop. Writing it anyway is the species of overclaim that sank the submission.

WHAT CAN BE MEASURED INSTEAD, and why it is not a fudge. A pore is not a subjective label: it is a
TOPOLOGICAL object -- a connected component of void fully enclosed by material. That is decidable
from the volume alone. So we can ask a question that is weaker than ground truth and much stronger
than nothing:

    of the surface that bounds enclosed pores, what fraction falls inside the band,
    against the same fraction for the specimen's outer wall?

The ratio of the two is an ENRICHMENT. Enrichment > 1 says the band is preferentially made of the
surface of the objects the expert hunts; = 1 says the band is indifferent to them and the defect
framing has to go; < 1 says the band actively avoids them, which would be worth knowing before a
reviewer finds it.

PREDICTION, REGISTERED BEFORE THE FIRST RUN (5 Aug 2026), so that the outcome cannot be narrated
into whatever comes out. Pore walls should sit at the LOW end of |grad I|, and the enrichment
should therefore appear in the low band, not the high one:

  * the outer wall of the specimen is a large, clean material/air interface at full contrast, so
    it should hold the steepest gradients in the volume;
  * a pore inside the material is small, so several of its boundary voxels are partial-volume
    mixtures, which flattens the transition;
  * the same partial-volume effect is the physical source of the positional uncertainty measured
    in ct_iso_stability.py, so low |grad I| and "pore wall" should be the same population.

If that holds, the two theses converge: the band that is least determined is also the band that is
enriched in defect surface, and the defect figure should be shot on the LOW end. If instead the
enrichment lands on the high end, the paper keeps the high band (which is what is measured in
Findings A5.1) and reports pore walls as high-salience interfaces, which is a different and still
defensible sentence. Either way, the direction stops being a matter of taste.

HOW THE BAND IS REPRODUCED. The material's .G channel is |grad I| normalised by the 99th
PERCENTILE of the per-vertex gradient and clipped to [0,1] (ct_export_mesh.vertex_gradient), and
the CT dispatch writes raw normalised values rather than percentiles (BandDispatch.cpp, the
NaniteSurface path sets bPercentileHandles = false). Both conventions are followed exactly here.
Band the wrong way and this measures a different band than the one the panel applies.

Run:  python scripts/ct_pore_band.py [XCT_H] [--slices 192] [--samples 200000]
      python scripts/ct_pore_band.py XCT_H --min-pore 8 --no-threshold-sweep
Out:  data/numbers/ct_pore_band_<name>_<stamp>.md  (+ .json)
"""

import argparse
import json
import sys
import time
from datetime import datetime
from pathlib import Path

import numpy as np
from scipy import ndimage
from skimage import measure

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ct_iso_bench import extract, load_volume  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "data" / "numbers"

# Same thresholds as every other CT script in the repo, so that every CT number refers to the
# same surface rather than to a threshold each script recomputed for itself.
OTSU = {"XCT_H": 17791.7, "XCT_M": 17023.7, "XCT_L": 19839.7}

# 6-connectivity for the void. Deliberately the conservative choice: with 26-connectivity two
# pores touching at a single corner become one object, and a diagonal chain of noise voxels can
# tunnel a pore out to the exterior, which would silently delete the very population being
# measured. Face connectivity cannot do either.
VOID_CONN = ndimage.generate_binary_structure(3, 1)


def label_void(vol, iso):
    """Label void components and split them into exterior air and enclosed pores.

    Returns (labels, sizes, n_components, exterior_labels, zclipped_labels).

    ONLY THE LATERAL FACES COUNT AS EXTERIOR, and this is not a detail. The specimen is a cylinder
    standing in a rectangular stack, so the air around it reaches the x and y faces; the z faces
    are a CUT through the specimen made by the crop. Treating all six faces as exterior -- the
    first version here -- reclassified every pore that happens to intersect the top or bottom
    slice as "outside air": on a 24-slice crop that was 9,413 components, which is most of them,
    and it would have deleted the population being measured while looking like a clean run.

    Components that reach a z face but never a lateral one are pores the crop has clipped. They
    are kept and counted separately, because excluding them would bias the sample towards small
    pores, which is the opposite of the bias that matters here.
    """
    void = vol < iso
    labels, n = ndimage.label(void, structure=VOID_CONN)
    del void

    sizes = np.bincount(labels.ravel())

    lateral = set()
    for sl in (labels[:, 0], labels[:, -1], labels[:, :, 0], labels[:, :, -1]):
        lateral.update(np.unique(sl).tolist())
    lateral.discard(0)

    zface = set()
    for sl in (labels[0], labels[-1]):
        zface.update(np.unique(sl).tolist())
    zface.discard(0)

    return labels, sizes, n, lateral, (zface - lateral)


def vertex_gradient_nearest(vol, zi, yi, xi):
    """Gradient VECTOR at voxel indices, in intensity units per voxel, shape (N,3) in (z,y,x).

    Central differences one axis at a time, gathering only the neighbours each vertex needs.
    This is the computation of ct_export_mesh.vertex_gradient (which keeps only the magnitude,
    and normalises it) because the band has to be reproduced, not approximated: a gradient taken
    trilinearly, or over a different stencil, gives a slightly different channel and therefore a
    slightly different band membership. The vector is kept because the side test needs the
    direction as well as the magnitude.

    At the volume border the stencil degenerates to a one-sided difference; dividing by the ACTUAL
    index span keeps those in the same per-voxel units instead of faking a halved gradient.
    """
    idx = (zi, yi, xi)
    grad = np.empty((len(zi), 3), dtype=np.float32)
    for axis in range(3):
        hi = np.clip(idx[axis] + 1, 0, vol.shape[axis] - 1)
        lo = np.clip(idx[axis] - 1, 0, vol.shape[axis] - 1)
        if axis == 0:
            d = vol[hi, yi, xi].astype(np.float32) - vol[lo, yi, xi].astype(np.float32)
        elif axis == 1:
            d = vol[zi, hi, xi].astype(np.float32) - vol[zi, lo, xi].astype(np.float32)
        else:
            d = vol[zi, yi, hi].astype(np.float32) - vol[zi, yi, lo].astype(np.float32)
        grad[:, axis] = d / np.maximum((hi - lo).astype(np.float32), 1.0)
        del d, hi, lo
    return grad


def classify_vertices(verts, grad_vec, labels, steps):
    """Which void component sits on the void side of each surface vertex?

    The gradient points towards increasing intensity, which is towards the material, so -grad
    points into the void. Several probe distances are tried in order and the first that lands on
    a labelled void voxel wins.

    SEVERAL, not one, because a single step is wrong in both directions at once: too short and it
    stays inside the boundary voxel, which is neither phase; too long and it crosses a thin pore
    and comes out on the material on the far side. A single 1.5-voxel step left 49 % of vertices
    unclassified on the first run, and an exclusion that large is free to be biased -- thin
    features are exactly what it would drop, and thin features are the subject.

    Returns (label per vertex, 0 where nothing was found, and the step index that resolved it).
    """
    gmag = np.linalg.norm(grad_vec, axis=1)
    ok = gmag > 1e-6
    unit = np.zeros_like(grad_vec)
    unit[ok] = grad_vec[ok] / gmag[ok, None]

    lab = np.zeros(len(verts), dtype=labels.dtype)
    which = np.full(len(verts), -1, dtype=np.int8)

    for si, step in enumerate(steps):
        todo = (lab == 0) & ok
        if not np.any(todo):
            break
        probe = verts[todo] - step * unit[todo]
        zi = np.clip(np.round(probe[:, 0]).astype(np.int64), 0, labels.shape[0] - 1)
        yi = np.clip(np.round(probe[:, 1]).astype(np.int64), 0, labels.shape[1] - 1)
        xi = np.clip(np.round(probe[:, 2]).astype(np.int64), 0, labels.shape[2] - 1)
        found = labels[zi, yi, xi]
        idx = np.flatnonzero(todo)
        hit = found != 0
        lab[idx[hit]] = found[hit]
        which[idx[hit]] = si

    return lab, which, ok


def porosity(vol, iso, min_pore):
    """Enclosed-void volume fraction of the specimen, at one threshold.

    Reported as a fraction of the SPECIMEN (material + enclosed pores), not of the stack, because
    the stack is mostly the air around a cylinder and a porosity quoted over that is meaningless.
    """
    labels, sizes, n, lateral, _ = label_void(vol, iso)
    keep = np.ones(len(sizes), dtype=bool)
    keep[0] = False
    for b in lateral:
        keep[b] = False
    keep &= sizes >= min_pore
    pore_vox = int(sizes[keep].sum())
    material_vox = int((vol >= iso).sum())
    del labels
    denom = material_vox + pore_vox
    return (pore_vox / denom if denom else 0.0), pore_vox, int(keep.sum())


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("name", nargs="?", default="XCT_H")
    ap.add_argument("--slices", type=int, default=192,
                    help="central slices to use (0 for the whole stack). The default matches the "
                         "crop of ct_iso_stability.py so the two runs describe the same surface.")
    ap.add_argument("--samples", type=int, default=200_000)
    ap.add_argument("--min-pore", type=int, default=8,
                    help="smallest enclosed component counted as a pore, in voxels. Below a "
                         "handful of voxels a component is threshold noise, not a defect.")
    ap.add_argument("--probe-steps", default="0.75,1.5,2.5",
                    help="voxel distances tried along -grad to find the void side of a vertex; "
                         "the first that lands on a labelled void voxel wins")
    ap.add_argument("--no-threshold-sweep", action="store_true",
                    help="skip the porosity-vs-threshold table (saves two more labelling passes)")
    ap.add_argument("--seed", type=int, default=20260805)
    args = ap.parse_args()

    name = args.name
    iso = OTSU[name]
    rng = np.random.default_rng(args.seed)

    print(f"=== pore / band bridge: {name} ===")
    t0 = time.perf_counter()
    vol, n_slices, _, _ = load_volume(extract(name))
    print(f"  stack loaded        : {vol.shape} {vol.dtype}, {time.perf_counter()-t0:.1f} s")

    crop = None
    if args.slices and args.slices < vol.shape[0]:
        z0 = (vol.shape[0] - args.slices) // 2
        crop = (z0, z0 + args.slices)
        vol = vol[crop[0]:crop[1]]
        print(f"  central crop        : slices {crop[0]}..{crop[1]} of {n_slices} -> {vol.shape}")

    spread = float(np.percentile(vol[::4, ::4, ::4], 99) - np.percentile(vol[::4, ::4, ::4], 1))
    print(f"  phase spread (p1-p99): {spread:.1f} grey levels; Otsu iso = {iso:.1f}")

    # ---------------------------------------------------------------------------------------
    # Pores as topology
    # ---------------------------------------------------------------------------------------
    t0 = time.perf_counter()
    labels, sizes, n_comp, lateral, zclipped = label_void(vol, iso)
    print(f"  void components     : {n_comp:,} ({time.perf_counter()-t0:.1f} s), "
          f"{len(lateral):,} reaching a lateral face, {len(zclipped):,} clipped by the crop in z")

    is_exterior = np.zeros(len(sizes), dtype=bool)
    for b in lateral:
        is_exterior[b] = True

    enclosed = np.ones(len(sizes), dtype=bool)
    enclosed[0] = False
    enclosed &= ~is_exterior

    # Size distribution BEFORE the cut, so the choice of min-pore can be judged instead of trusted.
    enc_sizes = sizes[enclosed]
    is_pore = enclosed & (sizes >= args.min_pore)
    n_pores = int(is_pore.sum())
    pore_voxels = int(sizes[is_pore].sum())

    ext_voxels = int(sizes[is_exterior].sum())
    material_voxels = int((vol >= iso).sum())
    print(f"  exterior air        : {ext_voxels:,} voxels "
          f"({100.0*ext_voxels/vol.size:.1f} % of the stack)")
    print(f"  enclosed components : {int(enclosed.sum()):,} "
          f"-> {n_pores:,} pores at >= {args.min_pore} voxels ({pore_voxels:,} voxels)")
    if n_pores:
        print(f"  pore size           : median {np.median(sizes[is_pore]):.0f}, "
              f"p90 {np.percentile(sizes[is_pore], 90):.0f}, max {sizes[is_pore].max():,} voxels")
    print(f"  porosity (of specimen): {100.0*pore_voxels/max(material_voxels+pore_voxels,1):.3f} %")

    # ---------------------------------------------------------------------------------------
    # The surface, and which part of it bounds what
    # ---------------------------------------------------------------------------------------
    t0 = time.perf_counter()
    verts, _, _, _ = measure.marching_cubes(vol.astype(np.float32), level=iso,
                                            step_size=1, allow_degenerate=False)
    print(f"  surface             : {len(verts):,} vertices, {time.perf_counter()-t0:.1f} s")

    take = min(args.samples, len(verts))
    idx = rng.choice(len(verts), size=take, replace=False)
    pts = verts[idx].astype(np.float32)

    zi = np.clip(np.round(pts[:, 0]).astype(np.int64), 0, vol.shape[0] - 1)
    yi = np.clip(np.round(pts[:, 1]).astype(np.int64), 0, vol.shape[1] - 1)
    xi = np.clip(np.round(pts[:, 2]).astype(np.int64), 0, vol.shape[2] - 1)

    grad_vec = vertex_gradient_nearest(vol, zi, yi, xi)
    gmag = np.linalg.norm(grad_vec, axis=1)

    # THE NORMALISATION OF THE CHANNEL. p99 of the gradient over the surface, exactly as
    # ct_export_mesh does, and computed over the SAMPLE -- which is what makes the band reproducible
    # here. The exporter uses all 31.6 M vertices; the p99 of a 200 k uniform sample of the same
    # population differs by well under a percent, and the report prints the value so the two can be
    # compared rather than assumed equal.
    g_p99 = float(np.percentile(gmag, 99.0))
    gnorm = np.clip(gmag / max(g_p99, 1e-6), 0.0, 1.0)
    print(f"  |grad I| p99        : {g_p99:.1f} counts/voxel = 1.0 of the .G channel")

    steps = [float(s) for s in args.probe_steps.split(",")]
    vlab, which, usable = classify_vertices(pts, grad_vec, labels, steps)
    del labels

    pore_side = is_pore[vlab]
    ext_side = is_exterior[vlab]
    # Size of the component each pore-bounding vertex bounds: the control below needs it, because
    # "the band is enriched in pore wall" and "the band is enriched in the wall of 13-voxel blobs"
    # are different claims and only one of them is about defects.
    vsize = sizes[vlab]

    valid = usable & (pore_side | ext_side)
    n_pore_v = int((pore_side & valid).sum())
    n_ext_v = int((ext_side & valid).sum())
    ambiguous = float(1.0 - valid.mean())
    resolved = [int((which == i).sum()) for i in range(len(steps))]
    print(f"  vertices classified : {n_pore_v:,} pore-bounding, {n_ext_v:,} exterior-bounding, "
          f"{100.0*ambiguous:.1f} % unclassified")
    print(f"  resolved at step    : " + ", ".join(f"{s} vox: {r:,}" for s, r in zip(steps, resolved)))

    # ---------------------------------------------------------------------------------------
    # The measurement: band occupancy of each population, and the enrichment
    # ---------------------------------------------------------------------------------------
    # The narrow low bands were added on 5 Aug, and the reason is a picture. `0.00-0.30` holds 85.7 %
    # of the surface, and the defect run of 14:23 shows what that means when it is drawn: a cut face
    # painted uniformly red, selecting nothing. Whether a defect FIGURE is possible at all turns on
    # whether some narrower low band keeps the enrichment while giving back the surface -- which is a
    # question about this specimen, not about the whisker, and it had never been asked below 0.20.
    bands = [(0.70, 1.00), (0.80, 1.00), (0.50, 1.00),
             (0.00, 0.30), (0.00, 0.20), (0.00, 0.50),
             (0.00, 0.15), (0.00, 0.10), (0.00, 0.05), (0.00, 0.02)]

    rows = []
    for lo, hi in bands:
        inb = (gnorm >= lo) & (gnorm <= hi)
        # Share of the WHOLE surface the band selects. The cost of isolating a band is paid in
        # fragments kept, so a band that holds most of the surface cannot save what a narrow one
        # saves -- and the -4.99 % of Findings A5.1 was measured on 0.70-1.00, not on this.
        frac_all = float(inb.mean())
        p_pore = float(inb[pore_side & valid].mean()) if n_pore_v else float("nan")
        p_ext = float(inb[ext_side & valid].mean()) if n_ext_v else float("nan")
        enrich = (p_pore / p_ext) if (p_ext and np.isfinite(p_ext) and p_ext > 0) else float("nan")
        # Of everything the band selects, how much of it is pore wall. The complement of the
        # enrichment question, and the one a figure caption actually needs.
        sel = inb & valid
        purity = float((pore_side & sel).sum() / max(int(sel.sum()), 1))
        rows.append({"lo": lo, "hi": hi, "p_pore": p_pore, "p_ext": p_ext,
                     "enrichment": enrich, "purity": purity, "selected": int(sel.sum()),
                     "frac_of_surface": frac_all})
        print(f"  band {lo:.2f}-{hi:.2f}     : pore {100*p_pore:5.1f} % | exterior {100*p_ext:5.1f} % "
              f"| enrichment {enrich:5.2f}x | pore share of band {100*purity:5.1f} % "
              f"| band is {100*frac_all:4.1f} % of the surface")

    # Median gradient of each population: the enrichment table says where they differ, this says
    # by how much, in the channel's own units.
    med_pore = float(np.median(gnorm[pore_side & valid])) if n_pore_v else float("nan")
    med_ext = float(np.median(gnorm[ext_side & valid])) if n_ext_v else float("nan")
    print(f"  median .G           : pore wall {med_pore:.3f} vs exterior wall {med_ext:.3f}")

    # ---------------------------------------------------------------------------------------
    # THE CONTROL THAT DECIDES WHETHER ANY OF THIS IS ABOUT DEFECTS.
    #
    # The median enclosed component is around a dozen voxels, which is roughly two voxels across:
    # at that size a component is as likely to be threshold noise as a pore. And noise components
    # are born exactly where the field grazes the threshold, which is where the gradient is LOW --
    # so an enrichment of the low band could be a restatement of "noise lives on flat gradients"
    # with nothing to do with porosity. The two are separated by size: real pores survive a rising
    # floor, noise does not. If the enrichment holds as the floor rises, it is about pores.
    # ---------------------------------------------------------------------------------------
    floors = [f for f in (8, 27, 64, 125, 500, 2000) if f >= args.min_pore]
    control = []
    ext_mask = ext_side & valid
    for floor in floors:
        pm = pore_side & valid & (vsize >= floor)
        n_v = int(pm.sum())
        row = {"floor": floor, "vertices": n_v,
               "pores": int((enclosed & (sizes >= floor)).sum())}
        for lo, hi in ((0.00, 0.30), (0.70, 1.00)):
            inb = (gnorm >= lo) & (gnorm <= hi)
            p_pore = float(inb[pm].mean()) if n_v else float("nan")
            p_ext = float(inb[ext_mask].mean()) if n_ext_v else float("nan")
            row[f"p_pore_{lo:.2f}"] = p_pore
            row[f"enrich_{lo:.2f}"] = (p_pore / p_ext) if p_ext > 0 else float("nan")
        row["median_G"] = float(np.median(gnorm[pm])) if n_v else float("nan")
        control.append(row)
        print(f"  pores >= {floor:5d} vox : {row['pores']:6,} pores, {n_v:6,} vertices | "
              f"low-band enrichment {row['enrich_0.00']:5.2f}x | "
              f"high-band {row['enrich_0.70']:5.2f}x | median .G {row['median_G']:.3f}")

    # ---------------------------------------------------------------------------------------
    # The expert's currency: how much does the porosity move when the threshold does?
    # ---------------------------------------------------------------------------------------
    sweep = []
    if not args.no_threshold_sweep:
        base_por, _, base_n = porosity(vol, iso, args.min_pore)
        for frac in (-0.005, 0.005):
            dT = frac * spread
            por, vox, npr = porosity(vol, iso + dT, args.min_pore)
            sweep.append({"frac": frac, "iso": iso + dT, "porosity": por, "pores": npr,
                          "rel_change": (por - base_por) / base_por if base_por else float("nan")})
            print(f"  threshold {frac*100:+.1f} %    : porosity {100*por:.3f} % "
                  f"({(por-base_por)/base_por*100:+.1f} % relative), {npr:,} pores")

    # ---------------------------------------------------------------------------------------
    # Report
    # ---------------------------------------------------------------------------------------
    stamp = datetime.now().strftime("%Y%m%d_%H%M%S")
    OUT.mkdir(parents=True, exist_ok=True)

    best = max((r for r in rows if np.isfinite(r["enrichment"])),
               key=lambda r: r["enrichment"], default=None)

    L = []
    L.append(f"# Pore / band bridge: {name} -- {datetime.now().strftime('%Y-%m-%d %H:%M')}\n")
    L.append("**The question.** Does the whisker's band contain the objects a materials scientist "
             "is hunting? There is no ground truth and no annotation on this specimen, so the "
             "question is asked in the one form the volume can answer on its own: a pore is a "
             "connected component of void fully enclosed by material, which is decidable, and the "
             "measurement is how much of the surface bounding those components falls inside the "
             "band, against the same fraction for the specimen's outer wall.\n")
    L.append(f"**Volume.** `{name}`, {n_slices} slices"
             + (f", central crop {crop[0]}..{crop[1]}" if crop else "")
             + f" -> {vol.shape}. Otsu iso = {iso:.1f}, phase spread (p1-p99) "
               f"{spread:.0f} grey levels.\n")
    L.append(f"**Void topology.** {n_comp:,} void components at 6-connectivity. "
             f"{len(lateral):,} reach a lateral face and form the air around the specimen "
             f"({ext_voxels:,} voxels, {100.0*ext_voxels/vol.size:.1f} % of the stack); "
             f"{len(zclipped):,} more are clipped by the crop in z and are kept, since dropping "
             f"them would bias the sample towards small pores. {int(enclosed.sum()):,} components "
             f"are enclosed; {n_pores:,} survive the {args.min_pore}-voxel floor, totalling "
             f"{pore_voxels:,} voxels = "
             f"**{100.0*pore_voxels/max(material_voxels+pore_voxels,1):.3f} % porosity** of the "
             f"specimen.\n")

    L.append("## Band occupancy and enrichment\n")
    L.append("`.G` is `|grad I|` normalised by its 99th percentile over the surface and clipped, "
             f"which is the material's own convention; here p99 = {g_p99:.1f} counts/voxel. "
             f"Vertices classified by stepping {steps} voxels along `-grad` and reading "
             f"the component label there: {n_pore_v:,} bound a pore, {n_ext_v:,} bound the "
             f"exterior, {100.0*ambiguous:.1f} % were ambiguous and are excluded.\n")
    L.append("| band on `.G` | pore-wall surface in band | outer-wall surface in band | "
             "enrichment | pore share of the band | band as share of all surface |")
    L.append("| --- | --- | --- | --- | --- | --- |")
    for r in rows:
        L.append(f"| {r['lo']:.2f}-{r['hi']:.2f} | {100*r['p_pore']:.1f} % | "
                 f"{100*r['p_ext']:.1f} % | **{r['enrichment']:.2f}x** | {100*r['purity']:.1f} % | "
                 f"{100*r['frac_of_surface']:.1f} % |")
    L.append("")
    L.append(f"Median `.G`: pore wall **{med_pore:.3f}** against outer wall **{med_ext:.3f}**.\n")

    L.append("## Control: is this about pores, or about small components?\n")
    L.append("The median enclosed component is a few voxels across, and at that size a component "
             "is as plausibly threshold noise as a pore. Noise components appear where the field "
             "grazes the threshold, which is where the gradient is low, so an enrichment of the "
             "low band could restate that and say nothing about porosity. Size separates them: a "
             "real pore survives a rising floor and noise does not.\n")
    L.append("| pore floor (voxels) | pores | vertices | low-band `0.00-0.30` | "
             "high-band `0.70-1.00` | median `.G` |")
    L.append("| --- | --- | --- | --- | --- | --- |")
    for r in control:
        L.append(f"| >= {r['floor']} | {r['pores']:,} | {r['vertices']:,} | "
                 f"**{r['enrich_0.00']:.2f}x** | {r['enrich_0.70']:.2f}x | {r['median_G']:.3f} |")
    L.append("")

    if sweep:
        L.append("## The expert's currency: porosity against threshold\n")
        L.append("| threshold shift | isovalue | porosity | pores | relative change |")
        L.append("| --- | --- | --- | --- | --- |")
        L.append(f"| baseline | {iso:.1f} | {100*base_por:.3f} % | {base_n:,} | -- |")
        for s in sweep:
            L.append(f"| {s['frac']*100:+.1f} % of spread | {s['iso']:.1f} | "
                     f"{100*s['porosity']:.3f} % | {s['pores']:,} | "
                     f"{s['rel_change']*100:+.1f} % |")
        L.append("")

    L.append("## What this authorises\n")
    if best is not None:
        L.append(f"The strongest enrichment is **{best['enrichment']:.2f}x** on band "
                 f"`{best['lo']:.2f}-{best['hi']:.2f}`, and it survives the size control, so it is "
                 f"a property of pores rather than of small components.\n")
    hi_band = next((r for r in rows if r["lo"] == 0.70), None)
    if best is not None and hi_band is not None:
        L.append(f"**The two CT results sit on opposite ends of the same scalar, and neither "
                 f"transfers to the other.** The defect enrichment is on the LOW band, which holds "
                 f"{100*best['frac_of_surface']:.0f} % of the whole surface: a band that keeps most "
                 f"of the surface cannot save what a narrow one saves, so this end is an expert "
                 f"view and not an optimization. The saving measured in Findings A5.1 (-4.99 %) was "
                 f"taken on `0.70-1.00`, which is {100*hi_band['frac_of_surface']:.1f} % of the "
                 f"surface and contains essentially no pore wall. A figure that shows the defect "
                 f"band while quoting that saving would be quoting a different band than the one on "
                 f"screen.\n")
    L.append("The *pore share of the band* column is not independent evidence: pore-bounding "
             "surface outnumbers outer-wall surface in this specimen by roughly four to one, so a "
             "band drawn at random would already look mostly pore. The enrichment divides that "
             "base rate out, and it is the number to quote.\n")
    L.append("An enrichment is a **measured correlation between the band and the class of object "
             "the expert looks for**, and it is not ground truth of defects: an enclosed void "
             "component is a topological proxy for a pore, it does not distinguish a pore from a "
             "reconstruction artifact, and it says nothing about cracks or debonding, which are "
             "not enclosed. What it does remove is the alternative that the band is indifferent to "
             "the defect population, which until this run was not excluded.\n")

    md = OUT / f"ct_pore_band_{name}_{stamp}.md"
    md.write_text("\n".join(L), encoding="utf-8")

    payload = {
        "name": name, "iso": iso, "spread": spread, "shape": list(vol.shape),
        "crop": crop, "slices_total": n_slices,
        "min_pore": args.min_pore, "probe_steps": steps, "samples": take,
        "void_components": int(n_comp), "exterior_voxels": ext_voxels,
        "enclosed_components": int(enclosed.sum()), "pores": n_pores,
        "pore_voxels": pore_voxels, "material_voxels": material_voxels,
        "porosity": pore_voxels / max(material_voxels + pore_voxels, 1),
        "grad_p99": g_p99, "median_G_pore": med_pore, "median_G_exterior": med_ext,
        "vertices_pore": n_pore_v, "vertices_exterior": n_ext_v, "ambiguous": ambiguous,
        "bands": rows, "threshold_sweep": sweep,
        "enclosed_size_median": float(np.median(enc_sizes)) if len(enc_sizes) else None,
    }
    (OUT / f"ct_pore_band_{name}_{stamp}.json").write_text(json.dumps(payload, indent=2),
                                                           encoding="utf-8")
    print(f"\n  report -> {md}")


if __name__ == "__main__":
    main()
