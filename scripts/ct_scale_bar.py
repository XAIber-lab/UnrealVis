"""A scale bar is a measurement printed on the image, so it is derived, never eyeballed.

WHY THIS EXISTS. The B2 triptych is a perspective render of a specimen whose physical size is known
only through the volume it was meshed from. Nothing in the picture says how big anything is, and the
temptation is to reason from the actor's scale -- which is wrong twice over: the actor scale is a
modelling convenience, and under perspective the scale is a property of a DEPTH, not of the frame.

So the length comes from the engine, measured through the projection the renderer actually used:
`unrealvis.CtScale` puts two points a known distance apart AT THE AIMED DEPTH, projects both to the
screen, and reports micrometres per pixel. This script does the remaining arithmetic -- the panels
are a HighResShot 2 resampled to 2560 px, so the bar has to be restated in the panel's pixels -- and
burns the bar in.

THE ONE CORRECTION APPLIED. The measurement session and the capture session ran at slightly different
viewport aspects (2578x1468 vs 2572x1468), and the aim framing solves for the aspect, so the camera
sat 6082 uu out at capture against 6095 uu at measurement. That is 0.21 % on the frame width and it
is carried explicitly below rather than ignored, because carrying it costs one multiplication.

WHAT THE BAR IS AND IS NOT. It is exact at the aimed depth. This is a perspective view: surface
nearer the camera than the aim point measures larger and surface behind it measures smaller. The
caption has to say so -- a scale bar on a perspective render is a statement about one plane.

WHERE IT GOES. Bottom-left, over the black wedge outside the specimen. The wedge is measured on
`ct_b2_context` -- the unbanded panel, whose silhouette is the FULL silhouette, so background there
is background in all three. The bar is longer than the wedge is wide; the overhang is reported in
percent so the choice to cross onto the specimen is a recorded one and not an accident.

Usage:  python scripts/ct_scale_bar.py            # burn into all three panels, in place
        python scripts/ct_scale_bar.py --dry-run  # report the derivation, write nothing
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont

FIGS = Path(__file__).resolve().parent.parent / "paper" / "new" / "figs"
PANELS = ["ct_b2_context", "ct_b2_band_high", "ct_b2_band_low"]
CONTEXT = "ct_b2_context"

# --- measured, from `unrealvis.CtScale` on 5 Aug 2026 (UnrealVis.log:1526-1537) -------------------
FRAME_MICRONS_AT_MEASURE = 261.6   # frame width at the aimed depth, viewport 2578 px
DIST_AT_CAPTURE_UU = 6082.0        # aim framing distance, aspect 1.75 (capture session)
DIST_AT_MEASURE_UU = 6095.0        # aim framing distance, aspect 1.76 (measurement session)

BAR_MICRONS = 50.0                 # CtScale's pick: nearest round bar to 15 % of the frame width
BAR_THICKNESS_FRAC = 0.0063        # of panel width -> ~0.4 mm at the 58 mm print width
FONT_FRAC = 0.043                  # of panel width -> ~7 pt printed
MARGIN_FRAC = 0.022                # of panel width, from the left and bottom edges
BACKGROUND_MAX_CHANNEL = 8         # same geometric silhouette threshold as ct_figure_forensics.py

FONT_PATH = Path("C:/Windows/Fonts/arialbd.ttf")


def background_run(context_gray: np.ndarray, row: int, thr: int) -> int:
    """How far the black wedge reaches on `row` before the specimen starts."""
    width = context_gray.shape[1]
    x = 0
    while x < width and context_gray[row, x] <= thr:
        x += 1
    return x


def outlined_rect(draw: ImageDraw.ImageDraw, box, outline_px: int) -> None:
    x0, y0, x1, y1 = box
    draw.rectangle([x0 - outline_px, y0 - outline_px, x1 + outline_px, y1 + outline_px], fill=(0, 0, 0))
    draw.rectangle([x0, y0, x1, y1], fill=(255, 255, 255))


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--dry-run", action="store_true", help="report the derivation, write nothing")
    ap.add_argument("--bar", type=float, default=BAR_MICRONS, help="bar length in micrometres")
    args = ap.parse_args()

    context_path = FIGS / f"{CONTEXT}.png"
    if not context_path.exists():
        print(f"missing panel: {context_path}", file=sys.stderr)
        return 1

    context_img = Image.open(context_path).convert("RGB")
    width, height = context_img.size
    context_max = np.asarray(context_img).max(axis=2)

    frame_microns = FRAME_MICRONS_AT_MEASURE * (DIST_AT_CAPTURE_UU / DIST_AT_MEASURE_UU)
    microns_per_px = frame_microns / width
    bar_px = int(round(args.bar / microns_per_px))

    thickness = max(2, int(round(width * BAR_THICKNESS_FRAC)))
    margin = int(round(width * MARGIN_FRAC))
    font_size = int(round(width * FONT_FRAC))
    font = ImageFont.truetype(str(FONT_PATH), font_size)

    bar_x0 = margin
    bar_x1 = bar_x0 + bar_px
    bar_y1 = height - margin
    bar_y0 = bar_y1 - thickness

    label = f"{args.bar:.0f} \u00b5m"
    probe = ImageDraw.Draw(context_img)
    lx0, ly0, lx1, ly1 = probe.textbbox((0, 0), label, font=font)
    label_w, label_h = lx1 - lx0, ly1 - ly0
    label_x = bar_x0 + (bar_px - label_w) // 2 - lx0
    label_y = bar_y0 - int(round(font_size * 0.42)) - label_h - ly0

    wedge_at_bar = background_run(context_max, bar_y1 - 1, BACKGROUND_MAX_CHANNEL)
    wedge_at_label = background_run(context_max, label_y + label_h // 2, BACKGROUND_MAX_CHANNEL)
    overhang_px = max(0, bar_x1 - wedge_at_bar)

    print(f"panel {width}x{height} | frame {frame_microns:.2f} um at the aimed depth "
          f"(261.6 um corrected by {DIST_AT_CAPTURE_UU:.0f}/{DIST_AT_MEASURE_UU:.0f} for the pose)")
    print(f"  {microns_per_px:.6f} um/px -> {args.bar:.0f} um = {bar_px} px "
          f"({100.0 * bar_px / width:.1f} % of width)")
    print(f"  bar   x {bar_x0}..{bar_x1}, y {bar_y0}..{bar_y1}, {thickness} px thick")
    print(f"  label '{label}' at {font_size} px, x {label_x}..{label_x + label_w}")
    print(f"  black wedge on '{CONTEXT}' reaches x={wedge_at_bar} at the bar's row, "
          f"x={wedge_at_label} at the label's row")
    if overhang_px:
        print(f"  ! the bar crosses onto the specimen for its last {overhang_px} px "
              f"({100.0 * overhang_px / bar_px:.0f} % of the bar) -- white on black outline, so legible")
    else:
        print("  the bar and its label sit entirely on background: no data covered")

    if args.dry_run:
        print("dry run: nothing written")
        return 0

    for name in PANELS:
        path = FIGS / f"{name}.png"
        img = Image.open(path).convert("RGB")
        if img.size != (width, height):
            print(f"! {name} is {img.size}, not {(width, height)} -- skipped", file=sys.stderr)
            continue
        draw = ImageDraw.Draw(img)
        outlined_rect(draw, (bar_x0, bar_y0, bar_x1, bar_y1), max(2, thickness // 4))
        draw.text((label_x, label_y), label, font=font, fill=(255, 255, 255),
                  stroke_width=max(2, font_size // 22), stroke_fill=(0, 0, 0))
        img.save(path)
        print(f"  wrote {path.relative_to(FIGS.parent.parent.parent)}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
