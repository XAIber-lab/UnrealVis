"""Cut the panels for fig:nanite -- the verification that the isosurface is Nanite geometry, not a flag.

WHY THIS EXISTS. Nanite Visualizer screenshots verify the claim, and the
distinction the figure has to carry is between an asset with the Nanite box ticked and an asset the
renderer is actually virtualizing. Two panels answer that from opposite directions: the cluster view
shows the decomposition on this specimen, and the asset's own statistics give the counts that a flag
alone would not produce (63,201,380 Nanite triangles against a 106,518-triangle fallback, and
1,149.88 MB of streaming data).

WHAT IS ALREADY IN THE REPO. The statistics panel: it is the top-left overlay of the static-mesh
editor in data/evidence/2026-07-22_nanite-CT/2026-07-22_174259_moneyshot-nanite-ab.png, captured on
22 Jul 2026 at 2559 px. This script cuts it at native resolution -- the numbers in the figure are
pixels from that capture, never retyped.

WHAT IS NOT, AND HOW TO GET IT. The cluster view. Capture it with the CT dataset loaded, from the
pose the section already uses, and drop the file at the path in CLUSTER_SRC below. The mode is
reached from the console in any viewport:

    unrealvis.LoadDataset ct
    unrealvis.CtAim                     ; report the pose without moving anything
    r.Nanite.Visualize Clusters
    HighResShot 2
    r.Nanite.Visualize off

`r.Nanite.Visualize <mode>` forces the VisualizeNanite show flag on by itself, so no menu step is
needed; this is FNaniteVisualizationData::Update in the engine source, which sets bForceShowFlag when
the console string names a known mode, and `Clusters` is registered as one. `off` and `none` are the
two strings that turn it back off.

Usage:  python scripts/fig_nanite.py            # write whatever panels can be written
        python scripts/fig_nanite.py --dry-run  # report the derivation, write nothing
"""

import sys
from pathlib import Path

from PIL import Image

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "paper" / "new" / "figs"

STATS_SRC = (ROOT / "data" / "evidence" / "2026-07-22_nanite-CT"
             / "2026-07-22_174259_moneyshot-nanite-ab.png")
# The statistics overlay of the static-mesh editor, located by eye on the capture and held here so
# the cut is reproducible rather than remade each time.
STATS_BOX = (14, 207, 780, 550)

CLUSTER_SRC = (ROOT / "data" / "evidence" / "2026-08-07_nanite-clusters"
               / "nanite_clusters.png")
CLUSTER_WIDTH = 1100  # px; 86 mm at ~325 dpi, the column the figure is set in
# HighResShot 2 renders the viewport at twice its size, and the specimen sits in the middle of it:
# on the 7 Aug capture the lit pixels occupy 1552x1898 of a 5108x2976 frame, so four fifths of the
# file is the black background the viewport had. Scaling that whole frame to column width would
# leave the specimen near 330 px and the clusters unreadable, so the panel is cut to the lit region
# first. The cut is measured from the pixels rather than typed, which keeps it correct if the pose
# or the viewport size ever changes.
CLUSTER_MARGIN = 24  # px of background kept around the specimen, at capture resolution
CLUSTER_THRESHOLD = 12  # 0-255; above this a pixel counts as specimen, not viewport background

# ---------------------------------------------------------------- body cuts --
# The figure went into the manuscript at full column width for both panels and cost some 150 mm of a
# 240 mm column, which is most of the space the argument it settles is worth. Two observations shrink
# it without weakening it. The specimen at column width shows the clusters as specks: the decomposition
# reads BETTER magnified over a smaller window, so the body panel is a square window rather than the
# whole shell, and the whole shell goes to the supplemental. And of the fourteen lines the static-mesh
# editor prints, four carry the distinction between a virtualized asset and a ticked box -- the Nanite
# and fallback triangle and vertex counts -- so the body cut is those four lines and the full overlay
# goes to the supplemental with them. Both cuts stay native-resolution pixels of the capture.
CLUSTER_ZOOM_FRAC = 0.42   # side of the square window, as a fraction of the lit region's height
CLUSTER_ZOOM_WIDTH = 900   # px written; 42 mm in the body panel
# Rows of the overlay, measured on the crop by the per-row ink projection rather than typed by eye:
# the fourteen lines sit on a 24 px pitch starting at y = 13, and lines 5..8 are Nanite Triangles,
# Nanite Vertices, Fallback Triangles, Fallback Vertices.
STATS_ROWS = (126, 222)
# The overlay is semi-transparent and the right two thirds of every line is the blurred viewport
# behind it, which reads as a smear next to the numbers. Ink stops at column 256 on this cut, measured
# by the per-column projection, so the body version is trimmed just past it.
STATS_COLS = (0, 268)


def content_box(im, threshold, margin):
    """Bounding box of everything brighter than `threshold`, grown by `margin` and clamped."""
    from PIL import ImageChops
    diff = ImageChops.difference(im, Image.new("RGB", im.size, (0, 0, 0))).convert("L")
    box = diff.point(lambda p: 255 if p > threshold else 0).getbbox()
    if box is None:
        return None
    w, h = im.size
    return (max(0, box[0] - margin), max(0, box[1] - margin),
            min(w, box[2] + margin), min(h, box[3] + margin))


def main() -> int:
    dry = "--dry-run" in sys.argv
    missing = []

    if STATS_SRC.is_file():
        im = Image.open(STATS_SRC).convert("RGB")
        cut = im.crop(STATS_BOX)
        print(f"{STATS_SRC.name}: {im.size[0]}x{im.size[1]}")
        print(f"  nanite_stats.png <- x {STATS_BOX[0]}..{STATS_BOX[2]}, "
              f"y {STATS_BOX[1]}..{STATS_BOX[3]}  ({cut.size[0]}x{cut.size[1]})")
        rows = cut.crop((STATS_COLS[0], STATS_ROWS[0], STATS_COLS[1], STATS_ROWS[1]))
        print(f"  nanite_stats_cut.png <- rows y {STATS_ROWS[0]}..{STATS_ROWS[1]}, "
              f"cols x {STATS_COLS[0]}..{STATS_COLS[1]} of that cut "
              f"({rows.size[0]}x{rows.size[1]}): the four Nanite/fallback counts")
        if not dry:
            cut.save(OUT / "nanite_stats.png", optimize=True)
            rows.save(OUT / "nanite_stats_cut.png", optimize=True)
    else:
        missing.append(str(STATS_SRC))

    if CLUSTER_SRC.is_file():
        im = Image.open(CLUSTER_SRC).convert("RGB")
        w, h = im.size
        print(f"{CLUSTER_SRC.name}: {w}x{h}")
        box = content_box(im, CLUSTER_THRESHOLD, CLUSTER_MARGIN)
        if box is not None:
            im = im.crop(box)
            print(f"  lit region  x {box[0]}..{box[2]}, y {box[1]}..{box[3]}"
                  f"  ({im.size[0]}x{im.size[1]}, {100 * im.size[0] * im.size[1] / (w * h):.0f} %"
                  f" of the frame)")
        cw, ch = im.size
        panel = im.resize((CLUSTER_WIDTH, round(ch * CLUSTER_WIDTH / cw)), Image.LANCZOS)
        print(f"  nanite_clusters.png -> {panel.size[0]}x{panel.size[1]}")

        side = round(ch * CLUSTER_ZOOM_FRAC)
        left, top = (cw - side) // 2, (ch - side) // 2
        zoom = im.crop((left, top, left + side, top + side))
        zoom = zoom.resize((CLUSTER_ZOOM_WIDTH, CLUSTER_ZOOM_WIDTH), Image.LANCZOS)
        print(f"  nanite_clusters_zoom.png <- centred {side}x{side} window of the lit region "
              f"-> {CLUSTER_ZOOM_WIDTH}x{CLUSTER_ZOOM_WIDTH} "
              f"({CLUSTER_ZOOM_WIDTH / side:.2f}x magnification against the capture)")
        if not dry:
            panel.save(OUT / "nanite_clusters.png", optimize=True)
            zoom.save(OUT / "nanite_clusters_zoom.png", optimize=True)
    else:
        missing.append(str(CLUSTER_SRC))

    if missing:
        print("\nnot present, so not written:")
        for m in missing:
            print(f"  {m}")
        print("  (the cluster view is a capture; the recipe is in this file's docstring)")
    if dry:
        print("\ndry run: nothing written")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
