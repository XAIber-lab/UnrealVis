"""Offline isosurface benchmark for the micro-CT volumes (block D of the checklist).

For each XCT resolution: real uncompressed volume size, marching-cubes triangle count,
and extraction time. These are the numbers that decide whether the Nanite story is
worth telling (R3.1/R3.2) and whether any "massive data" claim survives (R1.11).

Run:  python scripts/ct_iso_bench.py [XCT_H XCT_M ...]
Out:  data/numbers/ct.json, data/meshes/<name>_iso.ply
"""

import json
import sys
import time
import zipfile
from collections import Counter
from pathlib import Path

import numpy as np
import tifffile
import trimesh
from skimage import measure
from skimage.filters import threshold_otsu

ROOT = Path(__file__).resolve().parent.parent
RAW = ROOT / "data" / "raw"
EXTRACT = ROOT / "data" / "extracted"
MESHES = ROOT / "data" / "meshes"
OUT = ROOT / "data" / "numbers"

# Nanite is worth it above roughly this triangle count; below it a plain LOD chain is fine.
NANITE_RELEVANCE_TRIS = 1_000_000


def extract(zip_name):
    zpath = RAW / f"{zip_name}.zip"
    dest = EXTRACT / zip_name
    if dest.exists() and any(dest.rglob("*.tif")):
        return dest
    dest.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(zpath) as z:
        z.extractall(dest)
    return dest


def load_volume(folder: Path):
    """Load a TIFF slice stack into a single (Z, Y, X) array, in slice-index order.

    The archives were zipped on macOS: skip __MACOSX and the ._* AppleDouble sidecars,
    which carry a .tif extension but are resource forks, not images.
    """
    tifs = sorted(
        t for t in folder.rglob("*.tif")
        if not t.name.startswith("._") and "__MACOSX" not in t.parts
    )
    if not tifs:
        raise FileNotFoundError(f"no .tif under {folder}")

    # The published stack is not uniformly oriented: a few slices are stored transposed.
    # Take the majority shape as canonical and transpose the outliers, counting them.
    shapes = Counter()
    for t in tifs:
        with tifffile.TiffFile(t) as f:
            shapes[f.pages[0].shape] += 1
    canonical, _ = shapes.most_common(1)[0]

    vol = np.empty((len(tifs), *canonical), dtype=np.uint16)
    transposed = 0
    for i, t in enumerate(tifs):
        img = tifffile.imread(t)
        if img.shape != canonical:
            if img.T.shape == canonical:
                img = img.T
                transposed += 1
            else:
                raise ValueError(f"{t.name}: shape {img.shape} incompatible with {canonical}")
        vol[i] = img
    return vol, len(tifs), transposed, dict(shapes)


def bench(name):
    print(f"\n=== {name} ===")
    folder = extract(name)

    t0 = time.perf_counter()
    vol, n_slices, transposed, shapes = load_volume(folder)
    load_s = time.perf_counter() - t0

    print(f"  slices              : {n_slices:,}")
    print(f"  volume shape (Z,Y,X): {vol.shape}")
    print(f"  dtype               : {vol.dtype}")
    print(f"  uncompressed        : {vol.nbytes:,} B  ({vol.nbytes/1e9:.2f} GB)")
    print(f"  stack load time     : {load_s:.1f} s  ({(vol.nbytes/1e6)/load_s:.0f} MB/s)")
    if transposed:
        print(f"  [data quirk]        : {transposed} slice(s) stored transposed, "
              f"re-oriented on load. shapes seen: {shapes}")

    # Otsu on a subsample: full-volume Otsu is wasteful and the threshold is stable.
    sub = vol[::4, ::4, ::4].astype(np.float32)
    iso = float(threshold_otsu(sub))
    print(f"  Otsu threshold      : {iso:.1f}   (range {vol.min()}..{vol.max()})")

    t0 = time.perf_counter()
    verts, faces, normals, _ = measure.marching_cubes(vol.astype(np.float32), level=iso)
    mc_s = time.perf_counter() - t0

    n_tris, n_verts = len(faces), len(verts)
    print(f"  marching_cubes      : {mc_s:.1f} s")
    print(f"  isosurface          : {n_tris:,} triangles / {n_verts:,} vertices")
    print(f"  Nanite relevant     : {'YES' if n_tris > NANITE_RELEVANCE_TRIS else 'no'}"
          f"  (threshold {NANITE_RELEVANCE_TRIS:,} tris)")

    MESHES.mkdir(parents=True, exist_ok=True)
    mesh = trimesh.Trimesh(vertices=verts, faces=faces, vertex_normals=normals, process=False)
    mesh_path = MESHES / f"{name}_iso.ply"
    mesh.export(mesh_path)
    mesh_bytes = mesh_path.stat().st_size
    print(f"  mesh on disk        : {mesh_bytes:,} B  ({mesh_bytes/1e6:.0f} MB)  -> {mesh_path.name}")

    return {
        "slices": n_slices,
        "slices_transposed_on_load": transposed,
        "shape_zyx": list(vol.shape),
        "dtype": str(vol.dtype),
        "voxels": int(np.prod(vol.shape)),
        "uncompressed_bytes": int(vol.nbytes),
        "zip_bytes": (RAW / f"{name}.zip").stat().st_size,
        "stack_load_seconds": round(load_s, 2),
        "otsu_threshold": iso,
        "intensity_range": [int(vol.min()), int(vol.max())],
        "marching_cubes_seconds": round(mc_s, 2),
        "isosurface_triangles": int(n_tris),
        "isosurface_vertices": int(n_verts),
        "mesh_file_bytes": int(mesh_bytes),
        "nanite_relevant": bool(n_tris > NANITE_RELEVANCE_TRIS),
    }


def main():
    names = sys.argv[1:] or ["XCT_H", "XCT_M", "XCT_L"]
    OUT.mkdir(parents=True, exist_ok=True)
    path = OUT / "ct.json"
    results = json.loads(path.read_text()) if path.exists() else {}

    for name in names:
        if not (RAW / f"{name}.zip").exists():
            print(f"[skip] {name}.zip not downloaded yet")
            continue
        results[name] = bench(name)
        path.write_text(json.dumps(results, indent=2), encoding="utf-8")  # checkpoint each volume

    print(f"\nwrote {path}")


if __name__ == "__main__":
    main()
