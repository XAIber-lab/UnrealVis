# Image fidelity of the measured cells

SSIM and PSNR of the optimized frame against the baseline frame at the same viewpoint; *floor* compares two baseline frames of one configuration. Produced by `scripts/fidelity_ssim.py` from `data/numbers/fidelity_spec_lidar_unlit_20261130.json`.

| Cell | SSIM | floor | PSNR (dB) | floor | moved px | floor | SSIM in ROI | floor | PSNR in ROI | floor | moved in ROI | floor | ROI px |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| unlit: local p90-p100 | 0.4740 | 1.0000 | 5.79 | inf | 48.3% | 0.0% | 0.5450 | 1.0000 | 8.37 | inf | 34.0% | 0.0% | 2.7% |
| unlit: local p90-p100 + context 1/10 | 0.5134 | 1.0000 | 8.32 | inf | 39.6% | 0.0% | 0.6189 | 1.0000 | 10.83 | inf | 26.1% | 0.0% | 2.7% |
| unlit: uniform budget = context points | 0.5824 | 1.0000 | 13.06 | inf | 34.2% | 0.0% | 0.1827 | 1.0000 | 11.83 | inf | 73.5% | 0.0% | 2.7% |
| unlit: uniform budget = band points | 0.5693 | 1.0000 | 12.17 | inf | 38.2% | 0.0% | 0.1712 | 1.0000 | 9.35 | inf | 77.1% | 0.0% | 2.7% |
| unlit: full again (drift) | 1.0000 | 1.0000 | inf | inf | 0.0% | 0.0% | 1.0000 | 1.0000 | inf | inf | 0.0% | 0.0% | 2.7% |
