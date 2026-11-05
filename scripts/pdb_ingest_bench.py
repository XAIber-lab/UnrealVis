"""Offline ingestion benchmark for the molecular datasets (block D of the checklist).

Produces the numbers the paper is missing (R1.11, R1.5) without touching Unreal:
byte sizes on disk, real atom counts, parser throughput, and the geometry budget
of an impostor representation versus the static-mesh representation currently used.

Run:  python scripts/pdb_ingest_bench.py
Out:  data/numbers/molecular.json  (+ table on stdout)
"""

import gzip
import json
import time
from pathlib import Path

RAW = Path(__file__).resolve().parent.parent / "data" / "raw"
OUT = Path(__file__).resolve().parent.parent / "data" / "numbers"

ENTRIES = ["3J3Q", "3J3Y", "8B0X"]

# Van der Waals radii (Angstrom), Bondi 1964. Enough for the elements in a PDB entry.
VDW = {
    "H": 1.20, "C": 1.70, "N": 1.55, "O": 1.52, "P": 1.80, "S": 1.80,
    "MG": 1.73, "ZN": 1.39, "FE": 2.00, "NA": 2.27, "K": 2.75, "CA": 2.31,
    "MN": 2.05, "CL": 1.75, "F": 1.47, "SE": 1.90,
}
DEFAULT_RADIUS = 1.70

# What one atom costs in each representation.
IMPOSTOR_BYTES_PER_ATOM = 16          # float3 centre + float radius, one instanced draw
SM_INSTANCE_BYTES_PER_ATOM = 64       # float4x4 instance transform (the ISM/HISM path)
# Triangle count of a sphere static mesh, by tessellation. UE's default sphere is ~768.
SPHERE_MESH_TRIS = {"low (icosphere, 80 tris)": 80, "UE default sphere (~768 tris)": 768}


def parse_mmcif_atoms(path: Path):
    """Parse ATOM/HETATM rows of an mmCIF file into (x, y, z, radius).

    Deliberately a plain single-pass line parser: it mirrors what an ingestion
    module actually does (tokenise -> position + radius -> instance buffer) so the
    throughput is comparable in kind to the engine-side loader.
    """
    positions = []
    radii = []
    col = {}
    in_atom_loop = False

    with gzip.open(path, "rt", encoding="utf-8", errors="replace") as fh:
        for line in fh:
            if line.startswith("_atom_site."):
                col[line.strip().split(".", 1)[1]] = len(col)
                in_atom_loop = True
                continue
            if in_atom_loop and (line.startswith("ATOM") or line.startswith("HETATM")):
                f = line.split()
                positions.append(
                    (float(f[col["Cartn_x"]]), float(f[col["Cartn_y"]]), float(f[col["Cartn_z"]]))
                )
                radii.append(VDW.get(f[col["type_symbol"]].upper(), DEFAULT_RADIUS))
            elif in_atom_loop and positions and line.startswith("#"):
                break  # end of the atom_site loop
    return positions, radii


def human(n):
    for unit in ["B", "KB", "MB", "GB", "TB"]:
        if abs(n) < 1024:
            return f"{n:.1f} {unit}"
        n /= 1024
    return f"{n:.1f} PB"


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    results = {}

    for entry in ENTRIES:
        gz = RAW / f"{entry}.cif.gz"
        if not gz.exists():
            print(f"[skip] {gz} not found")
            continue

        size_gz = gz.stat().st_size
        with gzip.open(gz, "rb") as fh:
            size_raw = sum(len(chunk) for chunk in iter(lambda: fh.read(1 << 20), b""))

        t0 = time.perf_counter()
        positions, radii = parse_mmcif_atoms(gz)
        elapsed = time.perf_counter() - t0

        n = len(positions)
        impostor_vram = n * IMPOSTOR_BYTES_PER_ATOM
        sm_instance_vram = n * SM_INSTANCE_BYTES_PER_ATOM

        results[entry] = {
            "file_bytes_gzip": size_gz,
            "file_bytes_uncompressed": size_raw,
            "atoms_parsed": n,
            "parse_seconds": round(elapsed, 3),
            "atoms_per_second": round(n / elapsed),
            "uncompressed_MB_per_second": round((size_raw / 1e6) / elapsed, 1),
            "impostor_instance_buffer_bytes": impostor_vram,
            "staticmesh_instance_buffer_bytes": sm_instance_vram,
            "staticmesh_triangles": {k: n * v for k, v in SPHERE_MESH_TRIS.items()},
        }

        print(f"\n=== {entry} ===")
        print(f"  on disk (gzip)      : {size_gz:>14,} B  ({human(size_gz)})")
        print(f"  on disk (mmCIF)     : {size_raw:>14,} B  ({human(size_raw)})")
        print(f"  atoms parsed        : {n:>14,}")
        print(f"  parse time          : {elapsed:>14.2f} s")
        print(f"  parser throughput   : {n/elapsed:>14,.0f} atoms/s"
              f"   ({(size_raw/1e6)/elapsed:.1f} MB/s uncompressed)")
        print("  --- geometry budget for the SAME atoms ---")
        print(f"  impostor buffer     : {impostor_vram:>14,} B  ({human(impostor_vram)})"
              f"   [1 instanced draw, 2 tris/atom = {n*2:,} tris]")
        print(f"  static-mesh xforms  : {sm_instance_vram:>14,} B  ({human(sm_instance_vram)})")
        for label, tris in results[entry]["staticmesh_triangles"].items():
            print(f"  static-mesh tris    : {tris:>14,}   [{label}]")

    (OUT / "molecular.json").write_text(json.dumps(results, indent=2), encoding="utf-8")
    print(f"\nwrote {OUT / 'molecular.json'}")
    print("\nNOTE: parser throughput is a pure-Python single-pass reference, not the engine's "
          "C++ loader. It bounds the intrinsic cost of the format; the engine number still has "
          "to be measured in-engine to answer R1.5 (engine bottleneck vs intrinsic I/O).")


if __name__ == "__main__":
    main()
