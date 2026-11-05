# GPU frame by pass: molecular-140k -- 2026-08-05 12:10

**Capture.** `gpupasses_mol140k_20260805_121008`, 282 frames after dropping 20 warm-up frames, medians over the window. Frame cap removed and the scene settled before the capture opened (`unrealvis.GpuPasses`).

**Frame time** 75.74 ms median. **GPU total** 75.66 ms, from `GPU/Total`.

| pass | median ms | share of GPU | min | max |
| --- | --- | --- | --- | --- |
| RenderDeferredLighting | **30.388** | 40.2 % | 7.105 | 124.770 |
| **LumenScreenProbeGather** | **22.830** | 30.2 % | 22.659 | 24.872 |
| **LumenReflections** | **8.442** | 11.2 % | 1.130 | 80.834 |
| **TranslucentLighting** | **7.637** | 10.1 % | 0.141 | 97.754 |
| TemporalSuperResolution | **1.099** | 1.5 % | 1.046 | 1.608 |
| VolumetricFog | **0.649** | 0.9 % | 0.499 | 1.182 |
| **Basepass** | **0.532** | 0.7 % | 0.524 | 0.998 |
| RenderVelocities | **0.333** | 0.4 % | 0.329 | 1.149 |
| **Postprocessing** | **0.268** | 0.4 % | 0.261 | 0.284 |
| Unaccounted | **0.230** | 0.3 % | 0.212 | 1.283 |
| GPUSceneUpdate | **0.171** | 0.2 % | 0.168 | 0.527 |
| DistanceFields | **0.163** | 0.2 % | 0.153 | 0.450 |
| PostRenderOpsFX | **0.072** | 0.1 % | 0.050 | 0.098 |
| **ShadowDepths** | **0.045** | 0.1 % | 0.038 | 0.391 |
| Fog | **0.035** | 0.0 % | 0.029 | 0.053 |
| MotionBlur | **0.034** | 0.0 % | 0.031 | 0.038 |
| SlateUI | **0.032** | 0.0 % | 0.030 | 0.042 |
| FrameRenderFinish | **0.030** | 0.0 % | 0.028 | 0.038 |
| **HZB** | **0.026** | 0.0 % | 0.024 | 0.391 |
| BeginOcclusionTests | **0.014** | 0.0 % | 0.013 | 0.375 |
| **Prepass** | **0.011** | 0.0 % | 0.005 | 0.015 |
| *10 passes below 0.01 ms* | 0.037 | 0.0 % | -- | -- |
