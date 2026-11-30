# Regola 01 — Vincoli Hardware, NPU-Only & Toolchain

1. **Target unico:** OnePlus Pad 2, Qualcomm Snapdragon 8 Gen 3 (`SM8650`, `soc_model: 57`), NPU **Hexagon V75**, 16 GB LPDDR5X, contesto max `4096`, modello `Qwen3-4B-Instruct-2507` (`W4A16`, 4 shard `.bin`).
2. **Divieto assoluto di fallback CPU/GPU:** non introdurre `llama.cpp`, `QnnCpu`, `QnnGpu` o esecuzioni in Termux. Il backend deve restare `"type": "QnnHtp"`.
3. **Nessun progetto Android Gradle / APK:** il demone gira come binario nativo ARM64 in `/data/local/tmp/npu_llm/` lanciato via `adb shell` (`setsid`) per evitare restrizioni SELinux `untrusted_app` su `/dev/fastrpc-cdsp` e kill in background.
4. **Compilazione fissa:** usare `aarch64-linux-android28-clang++` (Android NDK r30) con `-std=c++17 -O2 -Wall -Wextra -static-libstdc++` linkato a `-lGenie -llog -pthread` e `-Wl,-rpath,/data/local/tmp/npu_llm`. Non introdurre dipendenze da `libc++_shared.so` o librerie dinamiche non presenti in `/data/local/tmp/npu_llm/`.
5. **Gestione disco / tmpfs:** su host Fedora, `/tmp` può essere in `tmpfs`. Non scaricare né estrarre mai SDK o archivi grandi in `/tmp`.
6. **Lingua:** rispondere e commentare in **italiano** (salvo commit message esplicitamente richiesti in inglese).
