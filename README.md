# OnePlus Pad 2 — NPU Server

<p align="center">
  <strong>Local AI. Powered by Hexagon V75.</strong>
</p>

Open-source technical project documenting the transformation of the **OnePlus Pad 2** into a local OpenAI-compatible inference server (`GET /health`, `GET /v1/models`, `POST /v1/chat/completions`), running **exclusively on the Qualcomm Hexagon V75 NPU**.

## Hardware & Stack

| Component | Specification |
|---|---|
| Device | OnePlus Pad 2 |
| SoC | Snapdragon 8 Gen 3 (`SM8650`, `soc_model: 57`) |
| NPU | Hexagon V75 HTP (HMX + HVX + VTCM) |
| RAM | 16 GB LPDDR5X |
| Model | `Qwen3-4B-Instruct-2507` (`W4A16`, 4 shards, 3.02 GB) |
| Runtime | QAIRT `2.50.0.260828` + QNN HTP + Genie C API `1.20.0` |
| Host Build | Fedora 44 native + Android NDK r30 (`-static-libstdc++`) |

## Reported Benchmarks

| Metric | Result | Notes |
|---|---:|---|
| Prefill | 356.51 tok/s | `prompt_ar128` (HMX) |
| Decode | 18.27 tok/s | `token_ar1` (LPDDR5X) |
| TTFT | 75.75 ms | Time To First Token |
| Daemon Init | 3.88 s | `npu-openai-server` (`3875 ms`, ~328 MB DMA-BUF) |
| CLI Init | 5.20 s | `genie-t2t-run` |

These are project-reported measurements on the target device, not independently verified benchmark results.

## Project Progress

- [x] Architecture & NPU-only design
- [x] Model quantization & AOT compilation (40 CompileJob + 4 LinkJob)
- [x] Native Android NPU runtime & `profile.json` benchmarks
- [x] Native OpenAI-compatible HTTP/SSE C++ server (`src/npu-openai-server.cpp`)
- [x] Multi-turn KV stability workaround (`longcontext` `sliding-window` in `configs/genie_config.json`)
- [ ] Fix streaming Stop/Abort recovery (`GENIE_DIALOG_ACTION_ABORT`) & IDE LAN validation (Continue / Cline / Cursor)
- [ ] Native `tool_calls` response parsing for coding agents

## Architecture

```text
LAN Client (VS Code / Continue / Cursor / Cline / Alpaca)
   │  HTTP/1.1 JSON + SSE (:8080)
   ▼
npu-openai-server (Android ARM64 native daemon, NDK r30, std::mutex)
   │  Genie C API 1.20.0
   ▼
libGenie.so (Tokenizer + Sampler + InferenceScheduler + longcontext)
   │  QNN HTP API
   ▼
QNN HTP Runtime + FastRPC (/dev/fastrpc-cdsp)
   ▼
Hexagon V75 NPU (HMX / HVX / VTCM, Unsigned PD — NPU-only, zero CPU/GPU fallback)
```

## Quickstart (Build, Deploy & Test)

```bash
# 1. Bootstrap missing large external dependencies (NDK r30, QAIRT, 4 .bin shards)
./scripts/setup_env.sh --qairt-zip /path/to/v2.50.0.260828.zip --release-tag <TAG>

# 2. Read-only environment verification
make check     # or ./scripts/check_deploy.sh

# 3. Cross-compile, deploy to /data/local/tmp/npu_llm/, and restart daemon
make all       # or ./scripts/build_deploy.sh -y --restart

# 4. Run end-to-end API & regression tests
make test      # or ./scripts/test_api.sh
```

## AI-Agent Ready ("Plug & Play")

This repository is structured for direct collaboration with AI coding agents (**Codex, Claude Code, Cursor, Cline, GitHub Copilot**):
- **`AGENTS.md`** (plus `CLAUDE.md`, `.clinerules`, `.cursor/rules/`, `.github/copilot-instructions.md`): universal entrypoints with architecture, constraints, and canonical commands.
- **`.agents/rules/`**: hard constraints (NPU-only, QAIRT `2.50.0.260828` verified quirks, docs synchronization).
- **`.agents/skills/`**: step-by-step workflows (`build-deploy-npu`, `inspect-qairt-sdk`, `test-openai-api`, `sync-project-docs`).
- **`checkpoints_ai_agent/`**: session checkpoints (`checkpoint_v2.0.md` is current).

## Documentation & Website

- [Project Website (GitHub Pages)](docs/index.html)
- [Full Technical Plan (`plane_v2.md`)](docs/plane_v2.md)
- [Client Config Templates](configs/clients/)
- [AI Agent Entrypoint](AGENTS.md)

Repository: `oneplus-pad2-npu-server` (GitHub Pages served from `docs/`).

---

# Project Prerequisites and External Dependencies

## A. Android NDK r30 LTS (`ndk/android-ndk-r30/`)

### Why it cannot be uploaded to GitHub

It exceeds GitHub's repository size limits and individual file size limits due to the LLVM toolchain (>100 MB per file).

### Why it is required

Provides the `aarch64-linux-android28-clang++` cross-compiler and the Bionic ARM64 sysroot required to compile `src/npu-openai-server.cpp` and `tests/smoke/test_genie_link.cpp` natively on Linux using `-static-libstdc++`, without depending on `libc++_shared.so`.

### What to download — Official links

1. **Official Android NDK download page:** https://developer.android.com/ndk/downloads
2. **Direct Linux x86_64 download (`android-ndk-r30-linux.zip`, ~738 MB, SHA1 `5107f898313790e449e87eee2183d9a20602dee9`):** https://dl.google.com/android/repository/android-ndk-r30-linux.zip
3. **Official GitHub releases mirror:** https://github.com/android/ndk/releases

### Installation location

Run `./scripts/setup_env.sh` (downloads & verifies SHA1 automatically) or extract into `ndk/` so that the following exact path is available:

```text
<repo>/ndk/android-ndk-r30/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android28-clang++
```

**Note:** On Linux systems where `/tmp` is mounted as `tmpfs`, download and extract directly to a physical disk instead of using `/tmp`.

---

## B. Qualcomm AI Runtime SDK — QAIRT 2.50.0.260828 (`qairt/2.50.0.260828/`)

### Why it cannot be uploaded to GitHub

- It occupies several GB and contains libraries larger than 100 MB.
- It is subject to Qualcomm's proprietary license (`LICENSE.pdf`) and cannot be redistributed in a public repository.

### Why it is required

1. **Genie C headers (`include/Genie/`):** `GenieDialog.h`, `GenieSampler.h`, `GenieTokenizer.h`, `GenieLog.h`, `GenieCommon.h`.
2. **ARM64 & Hexagon V75 runtime libraries:** `lib/aarch64-android/{libGenie.so,libQnnHtp.so,libQnnSystem.so,libQnnHtpNetRunExtensions.so,libQnnHtpV75Stub.so}` and `lib/hexagon-v75/unsigned/libQnnHtpV75Skel.so`.
3. **Reference source code (`examples/Genie/Genie/src/`):** used to verify C function signatures and internal `InferenceScheduler` / `KVManager` behavior.

### What to download — Official links

1. **Official Qualcomm QAIRT portal:** https://www.qualcomm.com/developer/software/qualcomm-ai-runtime-sdk
2. **Qualcomm Package Manager (QPM3, free Qualcomm ID):** https://qpm.qualcomm.com/#/main/tools/details/Qualcomm_AI_Runtime_SDK
3. **Qualcomm Software Center (Community Edition, version `2.50.0.260828`):** https://softwarecenter.qualcomm.com/
   *(Direct URL pattern: `https://softwarecenter.qualcomm.com/api/download/software/sdks/Qualcomm_AI_Runtime_Community/All/2.50.0.260828/v2.50.0.260828.zip`)*

### Installation location

Extract via `./scripts/setup_env.sh --qairt-zip /path/to/v2.50.0.260828.zip` (or manually) so the directory exists at:

```text
<repo>/qairt/2.50.0.260828/
```

---

## C. The 4 Model Context Binary Shards (`genie_bundle_qwen3/*.bin`)

### Why they cannot be uploaded directly to standard Git

Their combined size is **3.02 GB** (`part1`: 743 MB, `part2`: 632 MB, `part3`: 632 MB, `part4`: 1,011 MB) — each file exceeds GitHub's 100 MB limit (`GH001`).

### Why they are required

AOT-compiled, `W4A16`-quantized computation graphs for Snapdragon 8 Gen 3 (`SM8650` / Hexagon V75), 10 static shapes each (`prompt_ar128`, `token_ar1`, buckets `cl512..cl4096`).

### How to obtain them

1. **Option 1 — GitHub Releases (recommended):** download from Releases of `https://github.com/tonyno92/oneplus-pad2-npu-server` via `./scripts/setup_env.sh --release-tag <TAG>`.
2. **Option 2 — Regenerate via Qualcomm AI Hub:**
   - Model page: https://aihub.qualcomm.com/models/qwen3_4b_instruct_2507
   - Workbench: https://workbench.aihub.qualcomm.com/
   - Hugging Face reference: https://huggingface.co/qualcomm/Qwen3-4B-Instruct-2507
   - Run `python3 scripts/model/link_and_download.py` targeting **Samsung Galaxy S24 (Family)** (`SM8650 / V75`) and QAIRT `2.50.0.260828`.

### Installation location

Place the four `.bin` files in `genie_bundle_qwen3/` alongside the tracked tokenizer files (`tokenizer.json`, `vocab.json`, `merges.txt`, `added_tokens.json`, `special_tokens_map.json`, `tokenizer_config.json`), then deploy to a new tablet with `./scripts/deploy.sh --with-model`.

---

## D. Android SDK Platform-Tools (`adb`) — Fedora System Prerequisite

- **Option 1 (recommended on Fedora):** `sudo dnf install android-tools`
- **Option 2 (Android SDK):** install into `$HOME/Android/Sdk/platform-tools/adb` (auto-detected by `scripts/env.sh`).

## Disclaimer

Independent community project. Not officially affiliated with OnePlus or Qualcomm.
Qualcomm SDKs and model artifacts are not included; check their licenses before downloading or redistributing.
