# Isosurface positional stability: XCT_H -- 2026-08-04 16:21

**The question.** The whisker bands `|grad I|` and spends rendering fidelity inside the band. That is only meaningful if the gradient measures something: the first-order model says a threshold shift `dT` moves the surface by `dT / |grad I|`. This walks the **actual** displacement out of the volume -- from each vertex, along its own gradient, until the trilinearly-sampled intensity reaches `T + dT` -- and checks the calibration ratio `r = d * |grad I| / dT`, which the model says is 1.

**Volume.** `XCT_H`, 630 slices, central crop 219..411, shape (192, 1013, 988). Otsu iso **17791.7**, phase spread (p1-p99) **49625.0** grey levels.

**Surface.** marching_cubes `step_size=3` -> 615,315 vertices; **40,000 sampled**. The gradient is read from the FULL-resolution volume at those positions, so thinning the surface does not blur the measurement.

## Displacement per gradient band

Median surface displacement in voxels, by band of `|grad I|` (percentiles of the sampled surface -- the same normalisation the material's `.G` channel uses).

| band | median &#124;grad I&#124; | dT 0.5 % | dT 1 % | dT 2 % | dT 5 % |
| --- | --- | --- | --- | --- | --- |
| p0-10 (flattest) | 1471.4 | 0.58 | 0.50 | 0.55 | 0.95 |
| p10-25 | 2413.6 | 0.59 | 0.49 | 0.43 | 0.70 |
| p25-50 | 3546.9 | 0.66 | 0.53 | 0.35 | 0.53 |
| p50-75 | 5248.9 | 0.66 | 0.48 | 0.26 | 0.39 |
| p75-90 | 7890.9 | 0.47 | 0.29 | 0.21 | 0.32 |
| p90-100 (steepest) | 16952.3 | 0.45 | 0.46 | 0.48 | 0.58 |

## Calibration: is `1/|grad I|` the right ruler?

`r = d * |grad I| / dT`. The linear model says **1** in every cell. Departures say where it stops being linear -- which is a boundary of validity, not a failure.

| band | median &#124;grad I&#124; | dT 0.5 % | dT 1 % | dT 2 % | dT 5 % |
| --- | --- | --- | --- | --- | --- |
| p0-10 (flattest) | 1471.4 | 2.92 | 1.31 | 0.72 | 0.52 |
| p10-25 | 2413.6 | 5.70 | 2.34 | 1.03 | 0.67 |
| p25-50 | 3546.9 | 9.27 | 3.69 | 1.24 | 0.75 |
| p50-75 | 5248.9 | 13.72 | 5.08 | 1.37 | 0.83 |
| p75-90 | 7890.9 | 15.45 | 4.67 | 1.70 | 1.05 |
| p90-100 (steepest) | 16952.3 | 29.33 | 14.92 | 7.79 | 3.73 |

## What it costs the expert

- A threshold shift of **0.5 %** of the phase spread moves **27.0 %** of the surface by more than one voxel, and **10.0 %** by more than two.
- A threshold shift of **1 %** of the phase spread moves **25.0 %** of the surface by more than one voxel, and **9.7 %** by more than two.
- A threshold shift of **2 %** of the phase spread moves **22.6 %** of the surface by more than one voxel, and **9.6 %** by more than two.
- A threshold shift of **5 %** of the phase spread moves **21.9 %** of the surface by more than one voxel, and **10.4 %** by more than two.

That is the number a materials scientist already knows in another form: the porosity they measure depends on the threshold they picked. The band is the part of the surface that moves when they change their mind.

## Verdict

**The linear model does not hold on this specimen** (r = 2.92 flat, 21.82 steep). The gradient channel is then a feature/salience selector, not an uncertainty ruler, and every sentence in the paper that calls it 'confidence' has to be rewritten as 'where the material changes'. Measured displacement contrast between the extreme bands: 1.3x.
