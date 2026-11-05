# Splat sweep: splat_street_v2 -- 2026-08-05 16:56

Point size x gap filling at one fixed pose. **Size bias pinned at 0.045 in every cell** -- it is the third factor, and the run of 31 Jul moved all three at once, which is why that run could not attribute the degradation to any of them.

45 frames sampled per cell after settle; frame cap removed for the duration; the entry configuration (size 1.00 / bias 0.035 / gap 0.00) is restored at the end.

**Pose: CameraMan_C_2.** These images are comparable with each other and with nothing taken from a different pose (§C.3).

| cell | size | gap fill | frame ms | vs. hero | GPU ms | selected pts | draw calls | settled | image |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| size 1.5, gap on | 1.50 | 1 | **12.74** | +0.0 % | 11.98 | not measured | -- | yes | `splat_splat_street_v2_s150_g1.png` |
| size 1.5, gap off | 1.50 | 0 | **12.64** | -0.8 % | 11.91 | not measured | -- | yes | `splat_splat_street_v2_s150_g0.png` |
| size 1.0, gap on | 1.00 | 1 | **12.45** | -2.2 % | 11.81 | not measured | -- | yes | `splat_splat_street_v2_s100_g1.png` |
| size 1.0, gap off | 1.00 | 0 | **12.31** | -3.4 % | 11.61 | not measured | -- | yes | `splat_splat_street_v2_s100_g0.png` |
| size 0.6, gap on | 0.60 | 1 | **12.23** | -4.0 % | 11.45 | not measured | -- | yes | `splat_splat_street_v2_s060_g1.png` |
| size 0.6, gap off | 0.60 | 0 | **12.21** | -4.1 % | 11.54 | not measured | -- | yes | `splat_splat_street_v2_s060_g0.png` |
| size 0.3, gap on | 0.30 | 1 | **11.82** | -7.2 % | 11.15 | not measured | -- | yes | `splat_splat_street_v2_s030_g1.png` |
| size 0.3, gap off | 0.30 | 0 | **11.70** | -8.2 % | 11.09 | not measured | -- | yes | `splat_splat_street_v2_s030_g0.png` |
| size 1.5, gap on *(repeat)* | 1.50 | 1 | **12.67** | -0.5 % | 11.94 | not measured | -- | yes | `splat_splat_street_v2_s150_g1_repeat.png` |

*(ms, medians over the sampled window. Images in Saved/Screenshots/UnrealVis.)*

**Drift.** The first configuration, re-measured at the end: 12.74 -> 12.67 ms, **0.5 %**. Below the 8.4 % threshold, so the frame column is usable at that resolution.

Selected-point counts were not measured (the plugin's stat counters were not armed), so this run carries no check that the camera stayed still.

## How to read the images

Each cell differs from its neighbour in ONE factor.

- **Down a gap column** (same gap filling, decreasing size): what point size alone does.
- **Across the two gap columns at the same size**: what gap filling alone does. This is the comparison the question turns on:

| what the gap 1 -> gap 0 pair shows | what it means |
| --- | --- |
| surface stays closed | the points are there. The sprites were merely covering, and the fix is a rendering setting. |
| holes open | gap filling was **manufacturing** that surface by interpolating between splats. At street level the hero configuration then shows interpolated surface, not sampled surface -- which is a property of an aerial acquisition seeing facades at a grazing angle, and belongs in the caption and in the limitations, not in a bug list. |

The images are the evidence for whichever row applies; this file only says which two to hold side by side.
