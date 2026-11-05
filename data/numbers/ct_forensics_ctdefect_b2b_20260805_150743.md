# Figure forensics: ctdefect_b2b -- 2026-08-05 15:07

**What this adds to the sweep's own table.** The sweep reports how MUCH of the picture a treatment changed. This reports what SHAPE the change had, which is the question a figure actually turns on: a band that paints one region and a band that paints the same number of pixels one at a time score the same `changed %`. On 5 Aug the second one happened and no number said so.

**Reference frame:** `ctdefect_b2b_d35_noband.png`. Difference taken **per channel** at a threshold of 8/255, over the union of the two frames' silhouettes. A pixel is specimen when any channel clears 8 -- geometric, not the engine's studio luma threshold, which on a dark interior view keeps only the brightest third of the specimen.

| cell | changed % | blobs | median px | max px | singletons | share in blobs >= 50 px | silhouette IoU | dark->bright | bright->dark |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `ctdefect_b2b_d35_b0005hi.png` | **18.03** | 22,278 | 2 | 89 | 49.5 % | **1.1 %** | 0.9976 | 2 | 1 |
| `ctdefect_b2b_d35_b0005iso.png` | **99.99** | 104 | 2 | 355,283 | 44.2 % | **99.9 %** | 0.1431 | 2 | 103,133 |
| `ctdefect_b2b_d35_noband_repeat.png` | **38.67** | 12,769 | 1 | 115,176 | 65.6 % | **83.9 %** | 0.9964 | 21,398 | 0 |
| `ctdefect_b2b_d50_b0005hi.png` | **72.33** | 1,998 | 1 | 252,283 | 67.9 % | **98.4 %** | 0.8444 | 3,947 | 21,018 |
| `ctdefect_b2b_d50_b0005iso.png` | **100.00** | 103 | 2 | 355,287 | 45.6 % | **99.9 %** | 0.0991 | 2 | 103,434 |
| `ctdefect_b2b_d50_noband.png` | **74.55** | 2,991 | 1 | 258,837 | 58.1 % | **97.6 %** | 0.8444 | 4,050 | 21,116 |
| `ctdefect_b2b_d65_b0005hi.png` | **87.40** | 1,638 | 2 | 306,046 | 49.3 % | **98.5 %** | 0.6683 | 4,808 | 41,301 |
| `ctdefect_b2b_d65_b0005iso.png` | **100.00** | 103 | 2 | 355,285 | 45.6 % | **99.9 %** | 0.0609 | 0 | 103,636 |
| `ctdefect_b2b_d65_noband.png` | **87.18** | 1,631 | 1 | 305,831 | 53.2 % | **98.6 %** | 0.6682 | 4,852 | 41,399 |

**How to read the two columns that matter.** *Singletons* is the share of the change that is one isolated pixel: high means the treatment is below the sampling rate and the image cannot carry it, whatever the volume statistics say. *Share in large blobs* is the share of changed pixels that live in marks big enough to see -- that is the number a figure caption depends on. A run where the change is real and legible has a low singleton share and most of its pixels in large blobs; the whole-specimen run of 5 Aug had the opposite (52 % singletons, 1.1 % of the change in large blobs).

**`dark->bright` against `bright->dark`.** Pixels that gained a lot of light against pixels that lost it. Roughly balanced means the surface was re-shaded; one-directional at a silhouette IoU near 1.0 means surface ARRIVED -- Nanite still becoming resident -- and the cell was measured before the mesh was all there. Measured that way once: 21,398 gained, 0 lost, IoU 0.9936.
