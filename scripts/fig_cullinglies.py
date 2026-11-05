"""The counter that keeps reading a full dataset over a black screen: cut the panels for fig:cullinglies.

WHY THIS EXISTS. Section 5.2 "Where the engine offers no hook" rests on a dissociation that is only
convincing if the reader sees both halves of it in the same instant: the renderer has thrown the data
away, and the point-cloud plugin's own selector says it is all still there. That is a claim about an
on-screen readout, so the figure has to show the readout, not a transcription of it.

The two frames already exist. They were captured on 25 Jul 2026 for the distance-culling series of
Data_Numbers section E, at 2559 px wide with `stat LidarPointCloud` up, and they are in
data/evidence/2026-07-25_lidar_distance/. No engine session is needed to build the figure; this
script only cuts them.

THE PROBLEM THIS SOLVES. At one VGTC column (86 mm) the engine overlay is 0.5 mm tall and unreadable,
and enlarging the whole overlay does not help because most of its area is empty. So the panel is
shown at column width for the SCENE, and the two counter rows that carry the argument are cut at
native resolution and set beside typeset labels, where they land at roughly 7 pt. The numbers in the
figure are therefore pixels from the capture, never retyped.

WHAT IS CUT, AND WHERE THE COORDINATES COME FROM. Nothing here is eyeballed: the rows were located by
scanning for the overlay's green text (G > 120, R and B < 110) inside the counter block, which gives
the row bands below, and the same scan across x gives the Max and Min columns at 1032..1253.
Both captures share the row pitch, but NOT the row order: with the cull at 20,000 uu the Draw Calls
row is empty and sorts last, so Loaded Nodes moves up one row. That is why the two Loaded Nodes cuts
have different y.

THE CAVEAT THE FIGURE MUST CARRY. On the tight frame the Visible Points counter is not stable: Max
reads 45,665,160.00 and Min reads 0.00, so it oscillates between the whole selection and nothing over
the capture window. Loaded Nodes is stable at 8,321.00 in both frames, Max equal to Min, and it is
the stable half of the dissociation. Both rows are cut for exactly that reason -- the caption states
the oscillation rather than cropping it out.

Usage:  python scripts/fig_cullinglies.py            # write the six panels
        python scripts/fig_cullinglies.py --dry-run  # report the derivation, write nothing
"""

import sys
from pathlib import Path

from PIL import Image

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / "data" / "evidence" / "2026-07-25_lidar_distance"
OUT = ROOT / "paper" / "new" / "figs"

# Max and Min columns of the counter block, measured by the green-text scan (see docstring).
COL_X = (1025, 1262)

# (source file, output stem, Visible Points band, Loaded Nodes band)
# The Loaded Nodes bands differ because the empty Draw Calls row sorts last on the tight frame.
FRAMES = [
    ("Lidar_DC_illimitato.png", "cull_far", (419, 440), (485, 505)),
    ("Lidar_DC_20k.png", "cull_near", (419, 440), (463, 483)),
]

PANEL_WIDTH = 1100  # px; 86 mm at ~325 dpi, which is the column the figure is set in

# The panels are cropped to a band, not shown whole: at column width a 16:10 frame would make the
# figure taller than the argument is worth. The band keeps the full overlay (y 120..510) and the
# street, and drops the foreground quay. Same band on both frames, so the pair stays comparable.
PANEL_BAND = (0, 100, 2559, 1000)


def main() -> int:
    dry = "--dry-run" in sys.argv
    if not SRC.is_dir():
        print(f"missing source directory: {SRC}")
        return 1

    for name, stem, vp_band, ln_band in FRAMES:
        path = SRC / name
        if not path.is_file():
            print(f"missing capture: {path}")
            return 1
        im = Image.open(path).convert("RGB")
        w, h = im.size

        band = im.crop(PANEL_BAND)
        bw, bh = band.size
        panel = band.resize((PANEL_WIDTH, round(bh * PANEL_WIDTH / bw)), Image.LANCZOS)
        cuts = {
            f"{stem}_visible": im.crop((COL_X[0], vp_band[0], COL_X[1], vp_band[1])),
            f"{stem}_nodes": im.crop((COL_X[0], ln_band[0], COL_X[1], ln_band[1])),
        }

        print(f"{name}: {w}x{h}")
        print(f"  panel        -> {stem}.png  {panel.size[0]}x{panel.size[1]}")
        for out_name, cut in cuts.items():
            print(f"  {out_name:<20} <- x {COL_X[0]}..{COL_X[1]}, y "
                  f"{vp_band if out_name.endswith('visible') else ln_band}"
                  f"  ({cut.size[0]}x{cut.size[1]})")

        if dry:
            continue
        panel.save(OUT / f"{stem}.png", optimize=True)
        for out_name, cut in cuts.items():
            cut.save(OUT / f"{out_name}.png", optimize=True)

    if dry:
        print("\ndry run: nothing written")
    else:
        print(f"\nwritten to {OUT}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
