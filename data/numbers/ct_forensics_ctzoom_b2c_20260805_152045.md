# Figure forensics: ctzoom_b2c -- 2026-08-05 15:20

**What this adds to the sweep's own table.** The sweep reports how MUCH of the picture a treatment changed. This reports what SHAPE the change had, which is the question a figure actually turns on: a band that paints one region and a band that paints the same number of pixels one at a time score the same `changed %`. On 5 Aug the second one happened and no number said so.

**Reference frame:** `ctzoom_b2c_noband.png`. Difference taken **per channel** at a threshold of 8/255, over the union of the two frames' silhouettes. A pixel is specimen when any channel clears 8 -- geometric, not the engine's studio luma threshold, which on a dark interior view keeps only the brightest third of the specimen.

| cell | changed % | blobs | median px | max px | singletons | share in blobs >= 50 px | silhouette IoU | dark->bright | bright->dark |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `ctzoom_b2c_highhi.png` | **4.11** | 17,968 | 1 | 1,015 | 75.4 % | **28.1 %** | 0.9999 | 43 | 178 |
| `ctzoom_b2c_highiso.png` | **100.00** | 14 | 24 | 1,154,837 | 14.3 % | **100.0 %** | 0.3708 | 7,489 | 487,834 |
| `ctzoom_b2c_lowhi.png` | **3.23** | 20,551 | 1 | 57 | 71.7 % | **0.6 %** | 0.9999 | 83 | 0 |
| `ctzoom_b2c_lowiso.png` | **99.99** | 14 | 24 | 1,154,791 | 14.3 % | **100.0 %** | 0.0857 | 628 | 598,287 |
| `ctzoom_b2c_noband_repeat.png` | **2.90** | 20,378 | 1 | 597 | 75.9 % | **6.5 %** | 0.9999 | 324 | 62 |
| `ctzoom_b2c_warmup.png` | **2.27** | 20,285 | 1 | 13 | 80.3 % | **0.0 %** | 0.9999 | 0 | 0 |

**How to read the two columns that matter.** *Singletons* is the share of the change that is one isolated pixel: high means the treatment is below the sampling rate and the image cannot carry it, whatever the volume statistics say. *Share in large blobs* is the share of changed pixels that live in marks big enough to see -- that is the number a figure caption depends on. A run where the change is real and legible has a low singleton share and most of its pixels in large blobs; the whole-specimen run of 5 Aug had the opposite (52 % singletons, 1.1 % of the change in large blobs).

## What is left on screen, measured on each frame by itself

**Why a second table.** Differencing against a reference answers what a treatment CHANGED, and isolating makes that question useless: every unbanded pixel goes black, so the change is one blob covering the frame and scores perfect contiguity whatever survives. Both isolated cells of 5 Aug read 14 blobs and 100 % legible above, while one of the two images is coherent fibre architecture and the other is speckle. The lit surface has to be measured on its own terms.

| frame | covers % of frame | blobs | median px | max px | singletons | share in blobs >= 50 px |
| --- | --- | --- | --- | --- | --- | --- |
| `ctzoom_b2c_highhi.png` | 91.37 | 14 | 32 | 1,154,848 | 7.1 % | **100.0 %** |
| `ctzoom_b2c_highiso.png` | 33.88 | 455 | 33 | 70,959 | 10.3 % | **99.3 %** |
| `ctzoom_b2c_lowhi.png` | 91.37 | 14 | 24 | 1,154,914 | 14.3 % | **100.0 %** |
| `ctzoom_b2c_lowiso.png` | 7.83 | 16,619 | 3 | 235 | 26.0 % | **9.8 %** |
| `ctzoom_b2c_noband.png` | 91.36 | 14 | 24 | 1,154,850 | 14.3 % | **100.0 %** |
| `ctzoom_b2c_noband_repeat.png` | 91.37 | 14 | 31 | 1,154,817 | 7.1 % | **100.0 %** |
| `ctzoom_b2c_warmup.png` | 91.36 | 13 | 29 | 1,154,794 | 7.7 % | **100.0 %** |

**This is the table that says whether a band produced a picture.** Coverage is the budget; the blob columns are what the budget bought. Two bands can hold the same share of a frame with one drawn as connected structure and the other as dust, and only these columns tell them apart.

**`dark->bright` against `bright->dark`.** Pixels that gained a lot of light against pixels that lost it. Roughly balanced means the surface was re-shaded; one-directional at a silhouette IoU near 1.0 means surface ARRIVED -- Nanite still becoming resident -- and the cell was measured before the mesh was all there. Measured that way once: 21,398 gained, 0 lost, IoU 0.9936.
