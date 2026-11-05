# A/B: ctplane_inside -- 2026-08-05 16:47

60 frames per window, settle-until-stable, frame cap removed, baseline measured before AND after.

| Window | Command | Frame | min | max | GPU | Render | Game | RHI | settled |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| A (before) | `unrealvis.CtPlane off` | **24.03** | 21.18 | 26.66 | 23.35 | 9.84 | 2.73 | 10.73 | yes |
| B | `unrealvis.CtPlane 5900` | **21.63** | 20.00 | 22.84 | 20.95 | 9.86 | 2.76 | 11.01 | yes |
| A (after) | `unrealvis.CtPlane off` | **23.02** | 21.14 | 25.12 | 22.28 | 9.71 | 2.54 | 10.45 | yes |

*(ms, medians over the sampled window.)*

**What the commands reported**

- `unrealvis.CtPlane off` -> [UnrealVis] CtPlane: parked: nothing discarded -- X -1000000.0 -> -10000000.0 (moved 9000000.0 uu) on 1 slot(s).
- `unrealvis.CtPlane 5900` -> [UnrealVis] CtPlane: moved -- X -10000000.0 -> 5900.0 (moved 10005900.0 uu) on 1 slot(s).
- `unrealvis.CtPlane off` -> [UnrealVis] CtPlane: parked: nothing discarded -- X 5900.0 -> -10000000.0 (moved 10005900.0 uu) on 1 slot(s).

**Result.** 23.52 -> 21.63 ms, **-8.1 %** (1.09x). Baseline drift between the two A windows: **4.3 %**.

**Inside the 8.4 % run-to-run threshold of §C.2**, so this configuration costs nothing that this method can resolve. That is a usable result and it is what licenses reporting the two configurations as interchangeable -- but write the number, not the adjective: the sentence is "-8.1 %, below a 8.4 % floor", never "negligible".
