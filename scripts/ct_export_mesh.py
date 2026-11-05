"""Export a UE-importable isosurface mesh (GLB) from a micro-CT volume, with the
per-vertex intensity scalar baked into vertex colour.

Why GLB, not the PLY from ct_iso_bench.py: UE 5.3 imports .glb via the built-in
glTF importer (Static Mesh, with a "Build Nanite" checkbox); it does NOT import
.ply. So the benchmark PLY cannot be dropped into the editor as-is.

Why bake the scalar: the redesigned whisker (materials workflow) selects an
ambiguous band on |intensity - iso|; baking normalised intensity into vertex
colour means the material reads the confidence scalar with zero extra data. One
mesh serves both jobs:
  - Session 3: import with Nanite ON -> Nanite Visualizer screenshots (R3.2)
  - later:     whisker materials band reads COLOR_0 as |value - isoParam|

TWO scalars are baked, one per channel, because the two expert questions are not
the same question (the material picks with its ScalarChannel parameter):

  .R = normalised intensity        -> band on |I - iso| = "how sure am I this
       surface is really here": the ambiguous shell around the threshold, the
       9,14 % of the volume that Otsu cannot commit to.
  .G = normalised |grad I|         -> band on gradient magnitude = "where does
       the material CHANGE": fibre/matrix interfaces, pore walls, and above all
       BROKEN FIBRE ENDS, which are a sharp local intensity step inside an
       otherwise smooth fibre. Isolating the high-gradient band is the defect
       hunt itself, not a proxy for it.

|grad I| is sampled at the VERTICES, not over the whole volume: central
differences on 31,6 M vertices cost ~0,7 GB of temporaries, np.gradient on a
630 M-voxel volume costs 3 x 2,5 GB of float32 for the identical values at the
only points that end up in the mesh.

WHY --chunks EXISTS: UE 5.3 stores a static mesh's source geometry as a MeshDescription
whose per-corner attribute arrays are TArray, and TArray indexes with int32. A triangle
soup has 3 corners per face, so an attribute of ElementSize bytes caps the mesh at
INT32_MAX / (3 * ElementSize) triangles: 59,652,323 for a 12-byte FVector3f (normal,
tangent) and 44,739,242 for a 16-byte FVector4f (vertex colour). XCT_H is 63,201,390
triangles and sits above BOTH. It imported once and then lived only in the derived data
cache; the first cache miss sends the editor down the rebuild path, TArray's overflow
ensure fires (Array.h:1295), the allocation never happens, and the garbage that is read
back lands in an FName -- "FName's 1023 max length exceeded. Got 117534 characters" --
and kills the editor. Splitting the SAME marching-cubes output into contiguous face
groups puts every chunk under the ceiling while the totals are preserved exactly, so the
63,201,390 already reported stays true. The groups are contiguous in marching-cubes order,
which is z-slice order, so each chunk is a spatial slab rather than a scatter -- Nanite's
cluster bounds and the frustum test stay meaningful.

Run:  python scripts/ct_export_mesh.py XCT_H              # one mesh, unchanged
      python scripts/ct_export_mesh.py XCT_H --chunks 2   # two slabs, same totals
Out:  data/meshes/<name>_iso_ue.glb                       (chunks: <name>_iso_ue_c<i>of<n>.glb)
      prints the material parameters to set
"""
import sys
import time
from pathlib import Path

import numpy as np
import trimesh
from skimage import measure
from skimage.filters import threshold_otsu

# Reuse the exact volume loader used for the paper's numbers so the mesh matches ct.json.
sys.path.insert(0, str(Path(__file__).resolve().parent))
from ct_iso_bench import extract, load_volume  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
MESHES = ROOT / "data" / "meshes"
UINT16_MAX = 65535.0
TARGET_SPAN_UU = 300.0  # scale longest axis to this many UE units (cm) -> visible, centred at origin

# The binding int32 ceiling of UE 5.3's MeshDescription, in triangles per static mesh.
# 16 bytes is the widest per-corner attribute we bake (FVector4f vertex colour); the
# 12-byte normal caps at 59,652,323, so clearing the 16-byte one clears both.
INT32_MAX = 2_147_483_647
UE_MAX_TRIS_PER_MESH = INT32_MAX // (3 * 16)  # 44,739,242


def vertex_gradient(vol, zi, yi, xi):
    """|grad I| at the given voxel indices, normalised to [0,1]. Returns (values, p99_raw).

    Central differences ONE AXIS AT A TIME, gathering only the 2 x N neighbours each vertex
    needs, so peak memory is a few hundred MB instead of the ~10 GB np.gradient would take on
    the full 630 M-voxel volume for values we would then throw away everywhere except at the
    31,6 M vertices. At the volume border the stencil degenerates to a forward/backward
    difference; dividing by the ACTUAL index span keeps those in the same per-voxel units, so
    the border does not fake a halved gradient.

    Normalisation is the 99th percentile, not the max: a handful of extreme voxels (the two
    corrupted slices already recorded in Data_Numbers) would otherwise compress every real
    fibre interface into the bottom of the 8-bit channel and make the band useless.
    """
    acc = np.zeros(zi.shape, dtype=np.float32)
    for axis, idx in enumerate((zi, yi, xi)):
        hi = np.clip(idx + 1, 0, vol.shape[axis] - 1)
        lo = np.clip(idx - 1, 0, vol.shape[axis] - 1)
        if axis == 0:
            d = vol[hi, yi, xi].astype(np.float32) - vol[lo, yi, xi].astype(np.float32)
        elif axis == 1:
            d = vol[zi, hi, xi].astype(np.float32) - vol[zi, lo, xi].astype(np.float32)
        else:
            d = vol[zi, yi, hi].astype(np.float32) - vol[zi, yi, lo].astype(np.float32)
        d /= np.maximum((hi - lo).astype(np.float32), 1.0)
        acc += d * d
        del d, hi, lo

    np.sqrt(acc, out=acc)
    p99 = float(np.percentile(acc, 99.0))
    acc /= max(p99, 1e-6)
    np.clip(acc, 0.0, 1.0, out=acc)
    return acc, p99


def write_chunks(name: str, v, n, colours, faces, chunks: int):
    """Write the mesh as `chunks` GLBs, splitting the face array into contiguous groups.

    Each group is reindexed against the vertices it actually touches (np.unique gives the
    used set and the remap in one pass), so a chunk carries no orphan vertices and the
    shared border vertices are duplicated into both slabs -- a few thousand extra vertices
    against a ceiling we are trying to get under, which is the right trade. Face COUNT is
    partitioned, never resampled: summing the chunks returns the original triangle total.
    """
    out_paths = []
    bounds = np.linspace(0, len(faces), chunks + 1).astype(np.int64)
    for i, (a, b) in enumerate(zip(bounds[:-1], bounds[1:]), start=1):
        sel = faces[a:b]
        used, remap = np.unique(sel, return_inverse=True)
        part = trimesh.Trimesh(vertices=v[used],
                               faces=remap.reshape(sel.shape).astype(np.uint32),
                               vertex_normals=n[used],
                               vertex_colors=colours[used],
                               process=False)
        out = MESHES / f"{name}_iso_ue_c{i}of{chunks}.glb"
        part.export(out)
        out_paths.append(out)
        headroom = UE_MAX_TRIS_PER_MESH - len(sel)
        verdict = "under the ceiling" if headroom >= 0 else "STILL OVER -- raise --chunks"
        print(f"        chunk {i}/{chunks}: {len(sel):,} tris / {len(used):,} verts  "
              f"({headroom:+,} vs the {UE_MAX_TRIS_PER_MESH:,} cap -- {verdict})  "
              f"{out.stat().st_size / 1e6:.0f} MB")
        del sel, used, remap, part
    return out_paths


def export(name: str, chunks: int = 1):
    folder = extract(name)
    vol, *_ = load_volume(folder)            # (Z, Y, X) uint16
    volf = vol.astype(np.float32)

    # Same Otsu-on-subsample threshold as the benchmark: stable, cheap.
    iso = float(threshold_otsu(volf[::4, ::4, ::4]))
    verts, faces, normals, _ = measure.marching_cubes(volf, level=iso)  # verts float in (z,y,x)
    faces = faces.astype(np.uint32)

    # Per-vertex intensity via nearest voxel -> normalised [0,1] baked scalar.
    zi = np.clip(np.rint(verts[:, 0]).astype(np.int32), 0, vol.shape[0] - 1)
    yi = np.clip(np.rint(verts[:, 1]).astype(np.int32), 0, vol.shape[1] - 1)
    xi = np.clip(np.rint(verts[:, 2]).astype(np.int32), 0, vol.shape[2] - 1)
    inten = (vol[zi, yi, xi].astype(np.float32) / UINT16_MAX)

    grad, grad_p99 = vertex_gradient(vol, zi, yi, xi)

    r = np.clip(inten * 255.0, 0, 255).astype(np.uint8)
    g = np.clip(grad * 255.0, 0, 255).astype(np.uint8)
    colours = np.stack([r, g, r, np.full_like(r, 255)], axis=1)  # R=intensity, G=|grad I|, B=R (preview stays grey-ish)

    # (z,y,x) -> (x,y,z), centre, scale longest axis to TARGET_SPAN_UU.
    v = verts[:, [2, 1, 0]].astype(np.float32)
    v -= v.mean(axis=0)
    span = float((v.max(axis=0) - v.min(axis=0)).max())
    v *= (TARGET_SPAN_UU / span)
    n = normals[:, [2, 1, 0]].astype(np.float32)

    MESHES.mkdir(parents=True, exist_ok=True)
    print(f"[{name}] {len(faces):,} tris / {len(verts):,} verts")
    if len(faces) > UE_MAX_TRIS_PER_MESH and chunks == 1:
        need = -(-len(faces) // UE_MAX_TRIS_PER_MESH)
        print(f"        ! {len(faces):,} tris is above UE 5.3's per-mesh ceiling of "
              f"{UE_MAX_TRIS_PER_MESH:,}. The asset will import, then die on the first "
              f"rebuild after a DDC miss. Re-run with --chunks {need} (or more).")

    if chunks > 1:
        outs = write_chunks(name, v, n, colours, faces, chunks)
        out = outs[0]
    else:
        mesh = trimesh.Trimesh(vertices=v, faces=faces, vertex_normals=n,
                               vertex_colors=colours, process=False)
        out = MESHES / f"{name}_iso_ue.glb"
        mesh.export(out)

    print(f"        VC.R = intensity   iso(raw)={iso:.1f}  iso(norm 0..1)={iso / UINT16_MAX:.4f}")
    print(f"                           -> ScalarChannel=0, IsoValue={iso / UINT16_MAX:.4f}  (band on the ambiguous shell)")
    print(f"        VC.G = |grad I|    p99(raw)={grad_p99:.1f} counts/voxel  (the 1.0 of the channel; above it clamps)")
    print(f"                           median={float(np.median(grad)):.3f}  p90={float(np.percentile(grad, 90)):.3f}")
    print(f"                           -> ScalarChannel=1, IsoValue~0.85 BandWidth~0.15  (defect hunt: fibre ends / pore walls)")
    if chunks > 1:
        print(f"        wrote {chunks} chunks in {MESHES}  (totals above are the WHOLE surface, "
              f"unchanged: import all {chunks} and the triangle count still sums to {len(faces):,})")
    else:
        print(f"        wrote {out}  ({out.stat().st_size / 1e6:.0f} MB)")
    print(f"        UE import: enable 'Build Nanite'; leave 'Vertex Color Import Option' = Replace (keeps COLOR_0).")


if __name__ == "__main__":
    args = sys.argv[1:]
    chunks = 1
    if "--chunks" in args:
        i = args.index("--chunks")
        chunks = max(1, int(args[i + 1]))
        del args[i:i + 2]

    for nm in (args or ["XCT_H"]):
        t = time.perf_counter()
        export(nm, chunks)
        print(f"        {time.perf_counter() - t:.0f}s")
