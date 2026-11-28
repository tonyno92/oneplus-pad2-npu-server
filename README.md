# OnePlus Pad 2 — NPU Server

<p align="center">
  <strong>Local AI. Powered by Hexagon V75.</strong>
</p>

Open-source technical project documenting the transformation of
the OnePlus Pad 2 into a local OpenAI-compatible inference server.

## Hardware

| Component | Specification |
|---|---|
| Device | OnePlus Pad 2 |
| SoC | Snapdragon 8 Gen 3 |
| SoC model | 57 |
| NPU | Hexagon V75 HTP |
| RAM | 16 GB LPDDR5X |
| Model | Qwen3-4B-Instruct-2507 |
| Quantization | W4A16 |
| Runtime | QAIRT + QNN HTP + Genie |

## Reported benchmarks

| Metric | Result |
|---|---:|
| Prefill | 356.51 tok/s |
| Decode | 18.27 tok/s |
| TTFT | 75.75 ms |
| Initialization | 5.20 s |

These are project-reported measurements, not independently
verified benchmark results.

## Project progress

- [x] Architecture
- [x] Model compilation
- [x] Native Android NPU runtime
- [ ] Native OpenAI-compatible HTTP server
- [ ] LAN integration testing

## Architecture

LAN client → C++ HTTP daemon → Genie → QNN HTP → Hexagon V75.

The design requirement is NPU-only inference, without CPU/GPU
inference fallback.

## Documentation

- [Architecture](docs/ARCHITECTURE.md)
- [Build guide](docs/BUILD_GUIDE.md)
- [Android deployment](docs/ANDROID_DEPLOYMENT.md)
- [OpenAI API](docs/OPENAI_API.md)
- [Troubleshooting](docs/TROUBLESHOOTING.md)

## Website

The project website is deployed through GitHub Pages.

## Build website

Requirements: Node.js 22 and npm.

```bash
npm install
npm run build
npm run preview
```

## GitHub Pages

Repository name:

`oneplus-pad2-npu-server`

Configure GitHub Pages to use GitHub Actions.
Every push to main triggers the deployment workflow.

## Disclaimer

Independent community project. Not officially affiliated with
OnePlus or Qualcomm.

Qualcomm SDKs and model artifacts are not included.
Check their licenses before downloading or redistributing.
