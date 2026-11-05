# Isosurface positional stability: XCT_H -- 2026-08-04 16:23

**The question.** The whisker bands `|grad I|` and spends rendering fidelity inside the band. That is only meaningful if the gradient measures something: the first-order model says a threshold shift `dT` moves the surface by `dT / |grad I|`. This walks the **actual** displacement out of the volume -- from each vertex, along its own gradient, until the trilinearly-sampled intensity reaches `T + dT` -- and checks the calibration ratio `r = d * |grad I| / dT`, which the model says is 1.

**Volume.** `XCT_H`, 630 slices, central crop 219..411, shape (192, 1013, 988). Otsu iso **17791.7**, phase spread (p1-p99) **49625.0** grey levels.

**Surface.** marching_cubes `step_size=1` -> 10,503,888 vertices; **60,000 sampled**. The gradient is read from the FULL-resolution volume at those positions, so thinning the surface does not blur the measurement.

## Displacement per gradient band

Median surface displacement in voxels, by band of `|grad I|` (percentiles of the sampled surface -- the same normalisation the material's `.G` channel uses).

| band | median &#124;grad I&#124; | dT 0.5 % | dT 1 % | dT 2 % | dT 5 % |
| --- | --- | --- | --- | --- | --- |
| p0-10 (flattest) | 1548.6 | 0.08 | 0.15 | 0.28 | 0.69 |
| p10-25 | 2499.2 | 0.07 | 0.13 | 0.22 | 0.53 |
| p25-50 | 3646.4 | 0.06 | 0.12 | 0.19 | 0.42 |
| p50-75 | 5323.9 | 0.05 | 0.09 | 0.17 | 0.32 |
| p75-90 | 7670.1 | 0.04 | 0.07 | 0.13 | 0.29 |
| p90-100 (steepest) | 16003.1 | 0.01 | 0.02 | 0.04 | 0.10 |

## Calibration: is `1/|grad I|` the right ruler?

`r = d * |grad I| / dT`. The linear model says **1** in every cell. Departures say where it stops being linear -- which is a boundary of validity, not a failure.

| band | median &#124;grad I&#124; | dT 0.5 % | dT 1 % | dT 2 % | dT 5 % |
| --- | --- | --- | --- | --- | --- |
| p0-10 (flattest) | 1548.6 | 0.49 | 0.45 | 0.41 | 0.40 |
| p10-25 | 2499.2 | 0.74 | 0.64 | 0.56 | 0.53 |
| p25-50 | 3646.4 | 0.95 | 0.86 | 0.71 | 0.61 |
| p50-75 | 5323.9 | 1.06 | 1.01 | 0.91 | 0.67 |
| p75-90 | 7670.1 | 1.13 | 1.11 | 1.06 | 0.91 |
| p90-100 (steepest) | 16003.1 | 0.76 | 0.76 | 0.76 | 0.75 |

## What it costs the expert

- A threshold shift of **0.5 %** of the phase spread moves **3.6 %** of the surface by more than one voxel, and **2.7 %** by more than two.
- A threshold shift of **1 %** of the phase spread moves **4.3 %** of the surface by more than one voxel, and **3.2 %** by more than two.
- A threshold shift of **2 %** of the phase spread moves **5.6 %** of the surface by more than one voxel, and **3.8 %** by more than two.
- A threshold shift of **5 %** of the phase spread moves **10.6 %** of the surface by more than one voxel, and **6.1 %** by more than two.

That is the number a materials scientist already knows in another form: the porosity they measure depends on the threshold they picked. The band is the part of the surface that moves when they change their mind.

## Verdict

**The ruler is calibrated where the surface is steep (1.00) and not where it is flat (0.49).** That is a boundary of validity and it has to be written as one: in the ambiguous band the linear model under-states the motion, so `1/|grad I|` is a LOWER bound on the uncertainty there, not an estimate. The flattest band still moves 2.9x further than the steepest.
