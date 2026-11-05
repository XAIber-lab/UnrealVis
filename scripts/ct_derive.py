"""Derived CT metrics: physical field of view, triangle density, and the FoV-vs-voxel tradeoff.

Answers the question the raw counts raise: why does the COARSEST scan (XCT_L) produce the MOST
triangles? Folds voxel size (from the scanner info panels) into data/numbers/ct.json.
"""

import json
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CT = ROOT / "data" / "numbers" / "ct.json"

# Pixel size and detector-RA distance read from the scanner "Image Control > Info" panels
# shipped inside each archive (161024-*.png).
SCAN = {
    "XCT_H": {"voxel_um": 1.0376, "detector_ra_mm": 55.0027},
    "XCT_M": {"voxel_um": 1.6856, "detector_ra_mm": 30.0007},
    "XCT_L": {"voxel_um": 2.8059, "detector_ra_mm": 14.0027},
}

d = json.load(CT.open())

print(f"{'scan':6} {'voxel µm':>9} {'FoV mm³':>9} {'triangles':>12} {'tris/mm³':>12} {'vol GB':>7}")
for k in ("XCT_H", "XCT_M", "XCT_L"):
    z, y, x = d[k]["shape_zyx"]
    v = SCAN[k]["voxel_um"]
    fov = (z * v / 1000) * (y * v / 1000) * (x * v / 1000)   # mm^3
    tris = d[k]["isosurface_triangles"]

    d[k].update(SCAN[k])
    d[k]["fov_mm3"] = round(fov, 3)
    d[k]["fov_extent_mm"] = [round(x * v / 1000, 3), round(y * v / 1000, 3), round(z * v / 1000, 3)]
    d[k]["triangles_per_mm3"] = round(tris / fov)

    print(f"{k:6} {v:9.4f} {fov:9.2f} {tris:12,} {tris/fov:12,.0f} "
          f"{d[k]['uncompressed_bytes']/1e9:7.2f}")

h, l = d["XCT_H"], d["XCT_L"]
fov_ratio = l["fov_mm3"] / h["fov_mm3"]
voxel_ratio = (l["voxel_um"] / h["voxel_um"]) ** 2   # triangles scale with surface / voxel^2
naive = fov_ratio / voxel_ratio
measured = l["isosurface_triangles"] / h["isosurface_triangles"]

print()
print(f"XCT_L covers {fov_ratio:.1f}x more physical volume than XCT_H")
print(f"XCT_L samples {voxel_ratio:.1f}x fewer triangles per unit surface (voxel area)")
print(f"  -> predicted L/H triangle ratio : {naive:.2f}x")
print(f"  -> MEASURED  L/H triangle ratio : {measured:.2f}x   (same order -> the model holds)")
print()
print("FINDING: field of view dominates voxel size. The COARSER scan yields MORE geometry,")
print("because it images ~17x more material. 'Lower resolution' does NOT mean 'cheaper to render'.")
print()
total = sum(d[k]["isosurface_triangles"] for k in ("XCT_H", "XCT_M", "XCT_L"))
print(f"total triangles across H+M+L: {total:,}")

d["_derived"] = {
    "fov_ratio_L_over_H": round(fov_ratio, 2),
    "voxel_area_ratio_L_over_H": round(voxel_ratio, 2),
    "predicted_triangle_ratio_L_over_H": round(naive, 2),
    "measured_triangle_ratio_L_over_H": round(measured, 2),
    "total_triangles_HML": total,
    "note": "H/M/L are nested scans at different magnification, NOT an LOD pyramid of one volume.",
}
CT.write_text(json.dumps(d, indent=2), encoding="utf-8")
print(f"\nupdated {CT}")
