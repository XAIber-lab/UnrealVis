# Isosurface positional stability: XCT_H -- 2026-08-04 16:20

**The question.** The whisker bands `|grad I|` and spends rendering fidelity inside the band. That is only meaningful if the gradient measures something: the first-order model says a threshold shift `dT` moves the surface by `dT / |grad I|`. This walks the **actual** displacement out of the volume -- from each vertex, along its own gradient, until the trilinearly-sampled intensity reaches `T + dT` -- and checks the calibration ratio `r = d * |grad I| / dT`, which the model says is 1.

**Volume.** `XCT_H`, 630 slices, central crop 219..411, shape (192, 1013, 988). Otsu iso **17791.7**, phase spread (p1-p99) **49625.0** grey levels.

**Surface.** marching_cubes `step_size=3` -> 615,315 vertices; **40,000 sampled**. The gradient is read from the FULL-resolution volume at those positions, so thinning the surface does not blur the measurement.

## Displacement per gradient band

Median surface displacement in voxels, by band of `|grad I|` (percentiles of the sampled surface -- the same normalisation the material's `.G` channel uses).

| band | median &#124;grad I&#124; | dT 0.5 % | dT 1 % | dT 2 % | dT 5 % |
| --- | --- | --- | --- | --- | --- |
| p0-10 (flattest) | 1471.4 | 0.55 | 0.46 | 0.52 | 1.04 |
| p10-25 | 2413.6 | 0.60 | 0.40 | 0.39 | 0.73 |
| p25-50 | 3546.9 | 0.71 | 0.44 | 0.29 | 0.54 |
| p50-75 | 5248.9 | 0.75 | 0.42 | 0.19 | 0.36 |
| p75-90 | 7890.9 | 0.80 | 0.43 | 0.13 | 0.24 |
| p90-100 (steepest) | 16952.3 | 0.45 | 0.46 | 0.47 | 0.54 |

## Calibration: is `1/|grad I|` the right ruler?

`r = d * |grad I| / dT`. The linear model says **1** in every cell. Departures say where it stops being linear -- which is a boundary of validity, not a failure.

| band | median &#124;grad I&#124; | dT 0.5 % | dT 1 % | dT 2 % | dT 5 % |
| --- | --- | --- | --- | --- | --- |
| p0-10 (flattest) | 1471.4 | 2.78 | 1.22 | 0.69 | 0.58 |
| p10-25 | 2413.6 | 5.75 | 1.91 | 0.94 | 0.72 |
| p25-50 | 3546.9 | 9.94 | 3.05 | 1.03 | 0.77 |
| p50-75 | 5248.9 | 15.88 | 4.24 | 1.02 | 0.76 |
| p75-90 | 7890.9 | 25.67 | 7.24 | 1.03 | 0.75 |
| p90-100 (steepest) | 16952.3 | 30.26 | 15.21 | 7.71 | 3.54 |

## What it costs the expert

- A threshold shift of **0.5 %** of the phase spread moves **24.1 %** of the surface by more than one voxel, and **9.6 %** by more than two.
- A threshold shift of **1 %** of the phase spread moves **22.3 %** of the surface by more than one voxel, and **9.5 %** by more than two.
- A threshold shift of **2 %** of the phase spread moves **20.2 %** of the surface by more than one voxel, and **9.8 %** by more than two.
- A threshold shift of **5 %** of the phase spread moves **22.4 %** of the surface by more than one voxel, and **13.4 %** by more than two.

That is the number a materials scientist already knows in another form: the porosity they measure depends on the threshold they picked. The band is the part of the surface that moves when they change their mind.

## Verdict

**The linear model does not hold on this specimen** (r = 2.78 flat, 27.25 steep). The gradient channel is then a feature/salience selector, not an uncertainty ruler, and every sentence in the paper that calls it 'confidence' has to be rewritten as 'where the material changes'. Measured displacement contrast between the extreme bands: 0.9x.
