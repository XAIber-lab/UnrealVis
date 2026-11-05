"""Audit the CT shading sweep from the images it produced, not from the report it wrote.

WHY THIS EXISTS. The in-engine luma column of unrealvis.CtShadeSweep came back 0.00 for every cell,
backdrop included, over 0 masked pixels -- while the PNGs it wrote in the same frames weigh 5 MB each.
A black frame does not compress to 5 MB. So the readback failed, not the render: FViewport::ReadPixels
called from a ticker does not see the back buffer the screenshot path sees. The verdict that report
printed ("the lit path is dead") is a false negative produced by a broken instrument.

This script measures the same quantities from the files themselves, which are the ground truth: same
mask discipline (mask taken from the reference image and reused unchanged), same Rec.709 luma on
displayed bytes, so the numbers are comparable with §N and with whatever the fixed sweep reports later.

It answers two questions the images cannot be eyeballed for:
  1. did EmissiveStrength arrive at all?  -> the e0.30 vs e0.00 pair must differ. If they are identical
     to the byte, the parameter never reached the material and every cell measured one configuration.
  2. is the lit path alive?               -> at emissive 0 the specimen is lit by the lamps alone, so a
     non-black subject there means the surface does take light.

Usage: python scripts/ct_shade_audit.py [directory of ctshade_*.png]
"""

import sys
from pathlib import Path

import numpy as np
from PIL import Image

DEFAULT_DIR = Path(__file__).resolve().parent.parent / "source" / "Saved" / "Screenshots" / "UnrealVis"

# A pixel this bright in the REFERENCE image is specimen; everything else is backdrop.
#
# 150, not the 32 the C++ sweep used. Measured, not chosen: at 32 the mask took 100.0 % of the frame,
# because the studio backdrop is a lavender gradient sitting at luma 60-90, not the black the threshold
# assumed. A mask that contains the backdrop reports the average of the whole picture and calls it the
# specimen -- which is how a 2.9-level difference in the subject can hide inside a 0.4-level difference
# in the frame. The specimen is pale (200+), so 150 separates them with margin on both sides.
SUBJECT_LUMA_THRESHOLD = 150.0
SATURATED_LEVEL = 250


def luma(rgb: np.ndarray) -> np.ndarray:
    """Rec.709 on displayed bytes -- the quantity the 3 Aug numbers are in."""
    return 0.2126 * rgb[..., 0] + 0.7152 * rgb[..., 1] + 0.0722 * rgb[..., 2]


def load(path: Path) -> np.ndarray:
    return np.asarray(Image.open(path).convert("RGB"), dtype=np.float32)


def cell_sort_key(path: Path):
    """e030_l100 -> (0.30, 1.00). The repeat sorts last so the drift row stays at the bottom."""
    stem = path.stem
    emissive = int(stem.split("_e")[1][:3]) / 100.0
    scale = int(stem.split("_l")[1][:3]) / 100.0
    return (stem.endswith("repeat"), -emissive, scale)


def main() -> int:
    directory = Path(sys.argv[1]) if len(sys.argv) > 1 else DEFAULT_DIR
    shots = sorted(directory.glob("ctshade_*_e*_l*.png"), key=cell_sort_key)
    if not shots:
        print(f"no ctshade_*.png in {directory}")
        return 1

    reference = load(shots[0])
    ref_luma = luma(reference)
    mask = ref_luma > SUBJECT_LUMA_THRESHOLD
    backdrop = ~mask

    print(f"reference: {shots[0].name}  ({reference.shape[1]} x {reference.shape[0]})")
    print(f"mask: {mask.sum():,} subject px ({100.0 * mask.mean():.1f} % of frame), "
          f"{backdrop.sum():,} backdrop px\n")

    header = f"{'cell':<28} {'subject':>8} {'sd':>7} {'backdrop':>9} {'sat %':>7} {'vs ref':>9}"
    print(header)
    print("-" * len(header))

    rows = []
    for path in shots:
        rgb = load(path)
        L = luma(rgb)
        subject = L[mask]
        saturated = (rgb[..., 0] >= SATURATED_LEVEL) & (rgb[..., 1] >= SATURATED_LEVEL) & (rgb[..., 2] >= SATURATED_LEVEL)

        # Mean absolute difference against the reference, over the subject only. This is the column that
        # says whether the treatment arrived: two cells that differ by 0.00 are the same configuration
        # rendered twice, whatever the filename claims.
        delta = float(np.abs(L - ref_luma)[mask].mean())

        rows.append((path.name, float(subject.mean()), float(subject.std()),
                     float(L[backdrop].mean()), 100.0 * float(saturated[mask].mean()), delta))
        print(f"{path.stem.replace('ctshade_hero_', ''):<28} {rows[-1][1]:>8.2f} {rows[-1][2]:>7.2f} "
              f"{rows[-1][3]:>9.2f} {rows[-1][4]:>7.2f} {delta:>9.3f}")

    print("\n(luma out of 255; sd is the spatial standard deviation over the subject -- relief lives there)")

    # --- the two questions, answered in numbers -------------------------------------------------
    by_name = {name: row for name, *row in [(r[0], *r[1:]) for r in rows]}

    def find(emissive: int, scale: int):
        for name, row in by_name.items():
            if f"_e{emissive:03d}_l{scale:03d}" in name and not name.endswith("repeat.png"):
                return row
        return None

    shipped = find(30, 100)
    dark = find(0, 100)
    dark_up = find(0, 400)

    print("\n## Did EmissiveStrength arrive?")
    if shipped and dark:
        # rows are (mean, sd, backdrop, sat, delta_vs_ref)
        print(f"  e0.30 -> e0.00 changes the subject by {dark[4]:.3f} luma levels on average.")
        if dark[4] < 0.5:
            print("  -> NO. The two cells are the same image. The parameter never reached the material:")
            print("     every cell of that sweep measured one configuration, and the sweep's own")
            print("     'which emissive looks best' question was never posed.")
        else:
            print("  -> yes, the parameter moves the image.")

    print("\n## Is the lit path alive?")
    if dark:
        print(f"  At emissive 0 the specimen reads {dark[0]:.2f} / 255 (sd {dark[1]:.2f}).")
        if dark[0] > 2.0:
            print("  -> YES. With no emissive term the lamps are the only thing lighting it, and it is not")
            print("     black. 'The material is unlit' is refuted by the image.")
        else:
            print("  -> no. Black with the rig installed: the lamps have nothing to shade.")
    if dark and dark_up:
        ratio = dark_up[0] / dark[0] if dark[0] > 1e-3 else 0.0
        print(f"  Rig x1 -> x4 at emissive 0: {dark[0]:.2f} -> {dark_up[0]:.2f} luma (x{ratio:.2f}).")

    print("\n## Headroom")
    if shipped:
        print(f"  Shipped cell: {shipped[3]:.2f} % of the subject has no headroom left, "
              f"mean {shipped[0]:.2f} / 255.")
        if shipped[0] > 200:
            print("  -> the specimen sits high on the curve: a pale surface loses its colour there, which")
            print("     is what makes the figure read as flat even when the lighting is working.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
