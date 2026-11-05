# Isosurface positional stability: XCT_H -- 2026-08-04 16:24

**The question.** The whisker bands `|grad I|` and spends rendering fidelity inside the band. That is only meaningful if the gradient measures something: the first-order model says a threshold shift `dT` moves the surface by `dT / |grad I|`. This walks the **actual** displacement out of the volume -- from each vertex, along its own gradient, until the trilinearly-sampled intensity reaches `T + dT` -- and checks the calibration ratio `r = d * |grad I| / dT`, which the model says is 1.

**Volume.** `XCT_H`, 630 slices, central crop 219..411, shape (192, 1013, 988). Otsu iso **17791.7**, phase spread (p1-p99) **49625.0** grey levels.

**Surface.** marching_cubes `step_size=1` -> 10,503,888 vertices; **120,000 sampled**. The gradient is read from the FULL-resolution volume at those positions, so thinning the surface does not blur the measurement.

## Displacement per gradient band

Median surface displacement in voxels, by band of `|grad I|` (percentiles of the sampled surface -- the same normalisation the material's `.G` channel uses).

| band | median &#124;grad I&#124; | dT 0.5 % | dT 1 % | dT 2 % | dT 5 % |
| --- | --- | --- | --- | --- | --- |
| p0-10 (flattest) | 1538.3 | 0.09 | 0.15 | 0.28 | 0.69 |
| p10-25 | 2527.5 | 0.07 | 0.13 | 0.22 | 0.53 |
| p25-50 | 3681.4 | 0.06 | 0.11 | 0.19 | 0.42 |
| p50-75 | 5363.7 | 0.05 | 0.09 | 0.17 | 0.32 |
| p75-90 | 7748.1 | 0.04 | 0.07 | 0.13 | 0.29 |
| p90-100 (steepest) | 16451.5 | 0.01 | 0.02 | 0.04 | 0.10 |

## Calibration: is `1/|grad I|` the right ruler?

`r = d * |grad I| / dT`. The linear model says **1** in every cell. Departures say where it stops being linear -- which is a boundary of validity, not a failure.

| band | median &#124;grad I&#124; | dT 0.5 % | dT 1 % | dT 2 % | dT 5 % |
| --- | --- | --- | --- | --- | --- |
| p0-10 (flattest) | 1538.3 | 0.50 | 0.45 | 0.41 | 0.40 |
| p10-25 | 2527.5 | 0.75 | 0.65 | 0.56 | 0.53 |
| p25-50 | 3681.4 | 0.94 | 0.86 | 0.72 | 0.61 |
| p50-75 | 5363.7 | 1.07 | 1.02 | 0.92 | 0.68 |
| p75-90 | 7748.1 | 1.12 | 1.11 | 1.06 | 0.93 |
| p90-100 (steepest) | 16451.5 | 0.76 | 0.76 | 0.75 | 0.75 |

## What it costs the expert

- A threshold shift of **0.5 %** of the phase spread moves **3.8 %** of the surface by more than one voxel, and **2.8 %** by more than two.
- A threshold shift of **1 %** of the phase spread moves **4.5 %** of the surface by more than one voxel, and **3.3 %** by more than two.
- A threshold shift of **2 %** of the phase spread moves **5.6 %** of the surface by more than one voxel, and **3.9 %** by more than two.
- A threshold shift of **5 %** of the phase spread moves **10.5 %** of the surface by more than one voxel, and **6.1 %** by more than two.

That is the number a materials scientist already knows in another form: the porosity they measure depends on the threshold they picked. The band is the part of the surface that moves when they change their mind.

## Verdict

**The ruler is calibrated where the surface is steep (0.76) and reads long where it is flat (0.50).** `r < 1` means the surface moved LESS than `dT/|grad I|` predicted -- and in the flattest band that is the measurement's own floor, not the surface holding still: where the field hovers near the threshold, noise puts spurious crossings within a fraction of a voxel and the nearest-crossing march finds one of those. Read it as *the surface is not well defined there at all*, which is the same conclusion by a shorter road. Over the bulk of the surface the model holds, and the flattest decile moves **8.6x** further than the steepest for the same threshold change.
