"""Image fidelity of an optimization, as the second axis of a measured cell.

For each cell the optimized frame is compared with the baseline frame taken at the same viewpoint and
preset, and two baseline frames of the same configuration give the noise floor: a difference at the floor
is no difference. Frames are the `<label>_NO-OVERLAY.png` captures of `unrealvis.Shot`.

Metrics: SSIM [Wang et al. 2004] on RGB in [0, 1], PSNR in dB, and the share of pixels whose largest channel
moves by more than 8/255. With a region of interest, SSIM is the mean of the SSIM map over its pixels.

Usage:
    python -I scripts/fidelity_ssim.py <spec.json> [out.md]

spec.json:
    {"dir": "<folder of the captures>",
     "rows": [{"cell": "...", "ref": "a", "floor": "a2", "test": "b",
               "roi_full": "full", "roi_without": "inverse"}]}
    names are capture labels (the _NO-OVERLAY.png suffix is added). "floor" is a second capture of the
    reference configuration. "roi_full"/"roi_without" define the region of interest as the pixels where the
    two captures differ: the full scene against the scene without the selected elements, i.e. the pixels
    where the selected elements are the visible surface of the full scene.
"""
import json
import os
import sys

import numpy as np
from PIL import Image
from skimage.metrics import peak_signal_noise_ratio, structural_similarity

MOVED = 8.0 / 255.0


def load(folder, label):
    path = os.path.join(folder, label + "_NO-OVERLAY.png")
    return np.asarray(Image.open(path).convert("RGB"), dtype=np.float32) / 255.0


def compare(ref, test, roi=None):
    score, smap = structural_similarity(ref, test, channel_axis=2, data_range=1.0, full=True)
    moved = np.abs(ref - test).max(axis=2) > MOVED
    out = {
        "ssim": float(score),
        "psnr": float(peak_signal_noise_ratio(ref, test, data_range=1.0)),
        "moved": float(moved.mean()),
    }
    if roi is not None and roi.any():
        out["ssim_roi"] = float(smap.mean(axis=2)[roi].mean())
        out["moved_roi"] = float(moved[roi].mean())
        mse = float(((ref - test) ** 2)[roi].mean())
        out["psnr_roi"] = float(10.0 * np.log10(1.0 / mse)) if mse > 0 else float("inf")
    return out


def roi_mask(folder, full, without):
    a, b = load(folder, full), load(folder, without)
    return np.abs(a - b).max(axis=2) > MOVED


def main():
    spec = json.load(open(sys.argv[1], encoding="utf-8-sig"))
    folder = spec["dir"]
    lines = [
        "| Cell | SSIM | floor | PSNR (dB) | floor | moved px | floor | SSIM in ROI | floor | PSNR in ROI | floor | moved in ROI | floor | ROI px |",
        "| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |",
    ]
    for row in spec["rows"]:
        ref = load(folder, row["ref"])
        test = load(folder, row["test"])
        floor = load(folder, row["floor"]) if row.get("floor") else None
        roi = roi_mask(folder, row["roi_full"], row["roi_without"]) if row.get("roi_full") else None
        t = compare(ref, test, roi)
        f = compare(ref, floor, roi) if floor is not None else None

        def cell(key, fmt):
            v = fmt.format(t[key]) if key in t else ""
            w = fmt.format(f[key]) if f is not None and key in f else ""
            return v, w

        s, sf = cell("ssim", "{:.4f}")
        p, pf = cell("psnr", "{:.2f}")
        m, mf = cell("moved", "{:.1%}")
        r, rf = cell("ssim_roi", "{:.4f}")
        q, qf = cell("psnr_roi", "{:.2f}")
        v, vf = cell("moved_roi", "{:.1%}")
        share = "{:.1%}".format(roi.mean()) if roi is not None else ""
        lines.append(f"| {row['cell']} | {s} | {sf} | {p} | {pf} | {m} | {mf} | {r} | {rf} | {q} | {qf} | {v} | {vf} | {share} |")

    report = "\n".join(lines) + "\n"
    print(report)
    if len(sys.argv) > 2:
        with open(sys.argv[2], "w", encoding="utf-8") as out:
            out.write("# Image fidelity of the measured cells\n\n")
            out.write("SSIM and PSNR of the optimized frame against the baseline frame at the same viewpoint;"
                      " *floor* compares two baseline frames of one configuration. Produced by"
                      " `scripts/fidelity_ssim.py` from `" + sys.argv[1].replace("\\", "/") + "`.\n\n")
            out.write(report)


if __name__ == "__main__":
    main()
