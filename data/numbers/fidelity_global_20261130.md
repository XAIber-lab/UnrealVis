# Image fidelity of the measured cells

SSIM and PSNR of the optimized frame against the baseline frame at the same viewpoint; *floor* compares two baseline frames of one configuration. Produced by `scripts/fidelity_ssim.py` from `data/numbers/fidelity_spec_global_20261130.json`.

| Cell | SSIM | floor | PSNR (dB) | floor | moved px | floor | SSIM in ROI | floor | PSNR in ROI | floor | moved in ROI | floor | ROI px |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Micro-CT framing: GI off | 0.9830 | 0.9947 | 26.41 | 50.73 | 96.7% | 0.1% |  |  |  |  |  |  |  |
| Micro-CT inspection: GI off | 0.9164 | 0.9939 | 16.38 | 46.16 | 98.6% | 0.6% |  |  |  |  |  |  |  |
| 8B0X framing: GI off | 0.7446 | 0.9947 | 15.35 | 51.29 | 100.0% | 0.1% |  |  |  |  |  |  |  |
| LiDAR street: LOD depth 4 | 0.6734 | 0.9948 | 20.37 | 50.01 | 34.6% | 0.0% |  |  |  |  |  |  |  |
| LiDAR overview: LOD depth 4 | 0.9453 | 0.9923 | 28.87 | 46.12 | 5.7% | 0.5% |  |  |  |  |  |  |  |
| LiDAR street: LOD depth 0 | 0.6023 | 0.9952 | 12.40 | 50.98 | 80.2% | 0.0% |  |  |  |  |  |  |  |
| LiDAR street: GI off | 0.8152 | 0.9942 | 15.21 | 49.25 | 98.3% | 0.0% |  |  |  |  |  |  |  |
