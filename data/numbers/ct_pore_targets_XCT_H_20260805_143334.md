# CT pore targets: XCT_H -- 2026-08-05 14:33

**The question this answers before the figure is designed.** A defect figure has to be aimed at a defect, and nothing in the repo said where they are or how big they get. The band cannot do the aiming: it holds 85.7 % of the surface (ct_pore_band), which the run of 5 Aug 14:23 shows as a cut face painted uniformly red.

**Volume.** 630 slices, crop 219..411. Otsu iso = 17791.7. Material bounding box spans 957 x 957 x 191 voxels (x, y, z); the z span is measured on the crop and is a lower bound.

**1 enclosed components of at least 2,000 voxels.** That floor is the size control of `ct_pore_band`, where the enrichment still read 2.36x: below it a component is as plausibly threshold noise as a pore.

## The biggest pore is 1.688 % of the specimen's width

2,209 voxels, equivalent sphere diameter 16.2 voxels against a specimen 957 voxels across. **This is the number that decides what a defect figure can be**: a feature at that scale is not visible in a frame that contains the whole specimen, so the figure is necessarily a magnified view, and the magnification is ~59x if the pore is to fill it.

| # | voxels | eq. diameter (vox) | % of x span | fraction (x, y, z) |
| --- | --- | --- | --- | --- |
| 0 | 2,209 | 16.2 | 1.688 % | (0.2976, 0.1282, 0.4435) |

**Coordinates are fractions of the isosurface's bounding box, in mesh (x, y, z) order.** Not world units: the mesh is centred on its vertex mean and scaled to a 300 uu longest axis, and the actor carries a level scale on top. A bounding-box fraction survives all three, so the engine resolves it against bounds it measures itself.

⚠️ **Handedness is not assumed here.** glTF is right-handed, UE is left-handed, and the import may mirror an axis. The engine command shoots the axis-flip variants once and the convention is settled by an image rather than by an assumption.
