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

The project website is deployed through GitHub (see docs folder).

## GitHub Pages

Repository name:

`oneplus-pad2-npu-server`

Configure GitHub Pages to use GitHub Actions.
Every push to main triggers the deployment workflow.

# Project Prerequisites and External Dependencies

## A. Android NDK r30 LTS (`ndk/android-ndk-r30/`)

### Why it cannot be uploaded to GitHub

It exceeds GitHub's repository size limits and individual file size limits due to the LLVM toolchain (>100 MB per file) [1].

### Why it is required

Provides:
- The `aarch64-linux-android28-clang++` cross-compiler.
- The Bionic ARM64 sysroot.

Required to compile:
- `src/npu-openai-server.cpp`
- `tests/smoke/test_genie_link.cpp`

Compilation takes place natively on Linux using `-static-libstdc++`, without depending on `libc++_shared.so`.

### What to download — Official links

1. **Official Android NDK download page:**  
   https://developer.android.com/ndk/downloads [1]

2. **Direct Linux x86_64 download:**  
   `android-ndk-r30-linux.zip` (~738 MB)  
   SHA1: `5107f898313790e449e87eee2183d9a20602dee9`  
   https://dl.google.com/android/repository/android-ndk-r30-linux.zip [1][2]

3. **Official GitHub releases mirror:**  
   https://github.com/android/ndk/releases [3]

### Installation location

Extract the archive inside `ndk/` so that the following exact path is available:

```text
<repo>/ndk/android-ndk-r30/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android28-clang++
```

**Note:** On Linux systems where `/tmp` is mounted as `tmpfs`, download and extract directly to a physical disk instead of using `/tmp`.

---

## B. Qualcomm AI Runtime SDK — QAIRT 2.50.0.260828 (`qairt/2.50.0.260828/`)

### Why it cannot be uploaded to GitHub

- It occupies several GB.
- It contains libraries larger than 100 MB.
- It is subject to Qualcomm's proprietary license (`LICENSE.pdf`).

Therefore, it cannot be redistributed in a public repository.

### Why it is required

It provides three essential components:

**1. Genie C headers**

```text
include/Genie/GenieDialog.h
include/Genie/GenieSampler.h
include/Genie/GenieTokenizer.h
include/Genie/GenieLog.h
include/Genie/GenieCommon.h
```

**2. ARM64 runtime libraries**

Required for linking and execution on the tablet:

```text
lib/aarch64-android/libGenie.so
lib/aarch64-android/libQnnHtp.so
lib/aarch64-android/libQnnSystem.so
lib/aarch64-android/libQnnHtpNetRunExtensions.so
lib/aarch64-android/libQnnHtpV75Stub.so
```

Also includes the Hexagon V75 skeleton:

```text
lib/hexagon-v75/unsigned/libQnnHtpV75Skel.so
```

**3. Reference source code**

```text
examples/Genie/Genie/src/
```

Used to verify:
- C function signatures.
- Internal `InferenceScheduler` behavior.
- Internal `KVManager` behavior.

### What to download — Official links

1. **Official Qualcomm QAIRT portal:**  
   https://www.qualcomm.com/developer/software/qualcomm-ai-runtime-sdk [4]

2. **Qualcomm Package Manager (QPM3):**  
   https://qpm.qualcomm.com/#/main/tools/details/Qualcomm_AI_Runtime_SDK [5][6]

   Requires a free Qualcomm ID.

3. **Qualcomm Software Center (Community Edition):**  
   https://softwarecenter.qualcomm.com/ [7][8]

   Select version `2.50.0.260828`, matching the Context Binaries.

   Direct download URL pattern:

   https://softwarecenter.qualcomm.com/api/download/software/sdks/Qualcomm_AI_Runtime_Community/All/2.50.0.260828/v2.50.0.260828.zip [7][8]

### Installation location

Extract the ZIP archive into the repository root, resulting in:

```text
<repo>/qairt/2.50.0.260828/
```

After extraction, delete the original `.zip` file.

---

## C. The 4 Model Context Binary Shards (`genie_bundle_qwen3/*.bin`)

### Why they cannot be uploaded directly to standard Git

Their combined size is **3.02 GB**:

| File | Size |
|---|---:|
| `part1` | 743 MB |
| `part2` | 632 MB |
| `part3` | 632 MB |
| `part4` | 1,011 MB |
| **Total** | **3.02 GB** |

Each file exceeds GitHub's strict 100 MB individual file limit (`GH001`).

### Why they are required

These are AOT-compiled, W4A16-quantized computation graphs specifically designed for:

- Snapdragon 8 Gen 3.
- SM8650.
- Hexagon V75.

They contain 10 static shapes each:

- `prompt_ar128`
- `token_ar1`
- Buckets `cl512` through `cl4096`.

They are essential for running the model on the NPU without CPU/GPU fallback.

### How to obtain them

There are two available options.

#### Option 1 — Recommended: GitHub Releases

For users cloning the repository:

1. Create a GitHub Release in the repository:

   https://github.com/tonyno92/oneplus-pad2-npu-server

2. Attach all four `.bin` files.

The maximum individual GitHub Release asset size is 2 GiB, so all four files fit within the limit.

#### Option 2 — Regenerate using Qualcomm AI Hub

Official resources:

1. **Qualcomm AI Hub model page:**  
   https://aihub.qualcomm.com/models/qwen3_4b_instruct_2507 [9]

2. **Qualcomm AI Hub Workbench:**  
   https://workbench.aihub.qualcomm.com/ [10]

3. **Qualcomm pre-exported repository on Hugging Face:**  
   https://huggingface.co/qualcomm/Qwen3-4B-Instruct-2507 [11][12]

Run:

```bash
python3 scripts/model/link_and_download.py
```

Configure the following:
- Target: Samsung Galaxy S24 (Family).
- Hardware: SM8650 / V75.
- QAIRT: `2.50.0.260828`.

### Installation location

Copy all four `.bin` files into `genie_bundle_qwen3/`, alongside the already tracked files:

```text
tokenizer.json
vocab.json
merges.txt
added_tokens.json
special_tokens_map.json
tokenizer_config.json
```

Final directory structure:

```text
<repo>/genie_bundle_qwen3/
├── tokenizer.json
├── vocab.json
├── merges.txt
├── added_tokens.json
├── special_tokens_map.json
├── tokenizer_config.json
├── qwen3_4b_instruct_2507_part1_of_4.bin
├── qwen3_4b_instruct_2507_part2_of_4.bin
├── qwen3_4b_instruct_2507_part3_of_4.bin
└── qwen3_4b_instruct_2507_part4_of_4.bin
```

To deploy to a new tablet, simply run:

```bash
./scripts/deploy.sh --with-model
```

---

## D. Android SDK Platform-Tools (`adb`) — Fedora System Prerequisite

### Why it is not included in the repository

It is a host system utility, not a project dependency that belongs in the repository.

### Why it is required

It allows you to:
- Transfer binaries and model files to the OnePlus Pad 2.
- Manage `start_server.sh`.
- Manage `stop_server.sh`.

### Installation

Two installation methods are available.

**Option 1 — Fedora system package (recommended):**

```bash
sudo dnf install android-tools
```

**Option 2 — Android SDK Command-line Tools / Android Studio:**

Install Platform-Tools in:

```text
$HOME/Android/Sdk/platform-tools/adb
```

This location is already searched automatically by:

```bash
scripts/env.sh
```

---

## General Summary

| Component | Approximate size | Installation location |
|---|---:|---|
| Android NDK r30 | 738 MB | `ndk/android-ndk-r30/` |
| Qualcomm QAIRT 2.50.0 | Several GB | `qairt/2.50.0.260828/` |
| 4 Context Binary shards | 3.02 GB | `genie_bundle_qwen3/` |
| Android Platform-Tools | Variable | Fedora system installation |

**Important:** The NDK, QAIRT SDK, and Context Binary files must be obtained separately and placed in their respective directories. `adb`, on the other hand, must be installed directly on the Fedora host system.

## Disclaimer

Independent community project. Not officially affiliated with
OnePlus or Qualcomm.

Qualcomm SDKs and model artifacts are not included.
Check their licenses before downloading or redistributing.
