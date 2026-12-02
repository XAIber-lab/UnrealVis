# UnrealVis

[![UnrealVis: Demonstration Video]([https://youtube.com](https://youtu.be/VTH83fuy3Yw?si=qzwTaVhrMgkch2d3))]([https://youtu.be](https://youtu.be/VTH83fuy3Yw?si=qzwTaVhrMgkch2d3))

UnrealVis is a testing laboratory of rendering optimization techniques, built natively in
Unreal Engine 5.3 for scientific visualization. It loads one dataset per rendering regime
(airborne LiDAR, micro-CT isosurface, molecular assembly), exposes the engine's optimizations
as regime-aware toggles, records every exploration as a benchmark run, and compares runs over
time. A two-way whisker selects an interval of a per-element scalar of the data (elevation,
intensity gradient, B-factor) and keeps full fidelity inside it.

This repository contains the source of the system and the data behind every number reported
in the accompanying paper: the measurement logs, the per-frame telemetry, the literature corpus
and its search scripts, and the anonymized results of the formative study.

## Layout

| Path | Content |
| --- | --- |
| `source/` | The Unreal Engine 5.3 project: C++ modules (`Source/UnrealVis`), Blueprint UI and maps (`Content`, Git LFS), configuration, the `FileSDK` plugin, the molecular inputs (`Data/Molecular`) and the menu gallery (`Data/Gallery`). |
| `source/Saved/Telemetry/` | Per-frame telemetry captures (CSV: frame, game, render, RHI and GPU time per frame). |
| `source/Saved/Profiling/` | Per-pass GPU statistics of the molecular regime. |
| `data/numbers/` | Measurement logs of the ablation and of every cell reported in the paper (JSON and Markdown). Some notes are in Italian. |
| `data/corpus/` | The literature corpus: OpenAlex candidates, screening, multi-label coding, the final 162 works, and the generator of the supplemental table. |
| `data/user_study/` | Formative study: anonymized questionnaire responses, the images shown in the questionnaire, and the runs exported by the one participant who sent them. |
| `scripts/` | Analysis scripts: corpus search, study summary and Likert figure, micro-CT isosurface derivation and probes, molecular ingestion benchmark, GPU pass report, figure panels. |

## Requirements

- Windows 10/11, Unreal Engine 5.3.2, Visual Studio 2022 with the C++ game development workload.
- Git LFS, to fetch the `.uasset` and `.umap` files.
- Engine plugin **LiDAR Point Cloud** (ships with the engine) for the point-cloud regime.
- Python 3.10+ for the scripts in `scripts/` and `data/corpus/`.

## Datasets

The two large assets are not in the repository, because each exceeds the hosting size limits.
They are public and are rebuilt from their sources.

- **Airborne LiDAR.** Tile `25GN1_02` of the Dutch national elevation survey (Actueel
  Hoogtebestand Nederland, AHN), distributed as LAZ through GeoTiles. A sub-tile of the
  Amsterdam Centrum area, 29,219,688 points. Import the LAZ with the LiDAR Point Cloud plugin.
- **Micro-CT.** Unidirectional glass-fibre-reinforced polymer composite, Emerson et al., Zenodo
  [10.5281/zenodo.1195879](https://doi.org/10.5281/zenodo.1195879), high-magnification scan.
  The isosurface is extracted offline by Otsu thresholding and marching cubes
  (`scripts/ct_export_mesh.py`) and imported as a static mesh with Nanite enabled at import.
- **Molecular.** PDB entry 8B0X (two-part bundle, in `source/Data/Molecular`) and 3J3Q
  (download from RCSB if needed).

## Running

Open `source/UnrealVis.uproject`, build the `UnrealVisEditor` target, and run the application
as **Standalone** (`-game`). Measurements are read in Standalone with the frame-rate cap removed,
never in Play-In-Editor. The interface follows the workflow of the paper: choose the
optimizations, name the run, load a dataset, explore while the run is recorded, then compare
runs in Compare Charts and Analyze Performance.

The measurements of the paper were driven from the console surface, which calls the same
dispatcher as the panel. The main commands:

| Command | Purpose |
| --- | --- |
| `unrealvis.LoadDataset`, `unrealvis.Camera` | Load a regime and move to a named pose. |
| `unrealvis.OptList`, `unrealvis.OptToggle`, `unrealvis.OptStatus` | Inspect and toggle the optimizations of the loaded regime. |
| `unrealvis.Ablation`, `unrealvis.AblationAll` | Automated ablation of every applicable optimization, with a baseline read before and after each one. |
| `unrealvis.TelemetryStart <label>`, `unrealvis.TelemetryStop` | Per-frame capture, written as CSV to `Saved/Telemetry`. |
| `unrealvis.LidarBand`, `unrealvis.MolBand`, `unrealvis.Band` | The two-way whisker on elevation, B-factor, or the active regime's scalar. |
| `unrealvis.BandAlloc` | Whisker against the engine's uniform point budget at an equal number of points. |
| `unrealvis.GpuPasses` | Per-pass GPU statistics. |
| `unrealvis.LidarCounters` | Cross-checked work counters of the point cloud. |

### Known behaviors of the interface

- **Start every run from the optimization panel.** The *Opt Used* row of the run overlay reads the
  panel, while the dispatcher applies the selection saved with *Save*. A run started from *Start
  Simulation* without passing through the panel and *Save* shows the cards of the previous run, the
  log reads `no selection`, and every lever stays at its baseline. The formative study always went
  through panel, *Save* and *Start Simulation*.
- **Frustum culling on the point cloud is already on at the engine baseline.** Selecting its card in
  the panel therefore leaves the configuration unchanged. The frustum-off baseline of the paper is
  set by the console, through the automated ablation, which disables each technique explicitly
  (supplemental, *Panel and console*). The same holds for Nanite and Nanite's own occlusion.
- **"GPU Frame Time" in the charts is the render-thread time**, as the paper states.

## Reproducing the study numbers

```
python scripts/study_summary.py data/user_study/responses_anonymized.csv
python scripts/fig_study_likert.py data/user_study/responses_anonymized.csv --out fig_likert_study.tex
```

The questionnaire was generated by `scripts/build_user_study_form.gs` (Google Apps Script). Five
items were added afterwards in the form editor: the four "Overall, I liked ..." statements and the
closing open question. The header row of `data/user_study/responses_anonymized.csv` therefore gives
every item exactly as administered. Responses are anonymized: timestamp, age range and gender are
removed.

## Regenerating the corpus table

```
python data/corpus/emit_supp_table.py
```

## License

GNU General Public License v3.0, see `LICENSE`. The `FileSDK` plugin keeps its own license in
`source/Plugins/FileSDK/LICENSE`. The datasets keep the licenses of their sources.
