# Image fidelity of the measured cells

SSIM and PSNR of the optimized frame against the baseline frame at the same viewpoint; *floor* compares two baseline frames of one configuration. Produced by `scripts/fidelity_ssim.py` from `data/numbers/fidelity_spec_lidar_fixedEV_20261130.json`.

| Cell | SSIM | floor | PSNR (dB) | floor | moved px | floor | SSIM in ROI | floor | PSNR in ROI | floor | moved in ROI | floor | ROI px |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| LiDAR street: local p90-p100 | 0.6688 | 0.9969 | 13.51 | 51.68 | 49.6% | 0.0% | 0.6401 | 0.9975 | 16.62 | 43.66 | 43.9% | 0.3% | 3.0% |
| LiDAR street: local p90-p100 + context 1/10 | 0.6317 | 0.9969 | 16.11 | 51.68 | 41.2% | 0.0% | 0.6891 | 0.9975 | 18.44 | 43.66 | 37.5% | 0.3% | 3.0% |
| LiDAR street: uniform budget = context points | 0.6775 | 0.9969 | 20.33 | 51.68 | 33.0% | 0.0% | 0.2909 | 0.9975 | 17.27 | 43.66 | 73.7% | 0.3% | 3.0% |
| LiDAR street: uniform budget = band points | 0.6646 | 0.9969 | 19.44 | 51.68 | 37.6% | 0.0% | 0.2689 | 0.9975 | 16.16 | 43.66 | 78.4% | 0.3% | 3.0% |
| LiDAR street: LOD depth cap 0 | 0.6023 | 0.9952 | 12.40 | 50.98 | 80.2% | 0.0% |  |  |  |  |  |  |  |
| LiDAR street: GI off | 0.8152 | 0.9942 | 15.21 | 49.25 | 98.3% | 0.0% |  |  |  |  |  |  |  |
