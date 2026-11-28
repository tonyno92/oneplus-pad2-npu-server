# Piano & Documentazione Tecnica (`plane_v2.md`): OnePlus Pad 2 come Server OpenAI NPU-Only (Snapdragon 8 Gen 3)

> **Single Source of Truth — Stato Sessione:** Moduli 1 e 2 completati; Modulo 3 operativo in LAN (streaming SSE/JSON e chat multi-turno lunga funzionanti con workaround `longcontext` su `genie_config.json`, persistenza anti-Doze attiva). **Unico problema aperto prima del Modulo 4:** blocco delle richieste successive dopo la pressione del tasto **Stop** in streaming (`GENIE_DIALOG_ACTION_ABORT`).

---

## 0. Obiettivo Finale & Vincoli Architetturali

* **Obiettivo:** Trasformare il **OnePlus Pad 2** in un server locale in rete Wi-Fi (LAN) compatibile con le API **OpenAI** (`GET /health`, `GET /v1/models`, `POST /v1/chat/completions` con `stream: true/false`, `OPTIONS` CORS), utilizzabile da assistenti di programmazione (**VS Code / Continue / Cursor / Cline**), client desktop (**Alpaca**) o agenti IA generici.
* **Hardware Target:** SoC Qualcomm **Snapdragon 8 Gen 3 (`SM8650`)**, **16 GB RAM LPDDR5X**, NPU **Hexagon Tensor Processor (HTP) Architettura V75** (`soc_model: 57`, `dsp_arch: "v75"`).
* **Modello Scelto:** `Qwen3-4B-Instruct-2507` (Quantizzazione `W4A16`, ~3.02 GB, 4 shard `.bin`, contesto `4096`).
* **Vincolo Rigido — NPU-ONLY:** L'inferenza deve girare esclusivamente sulla **NPU Hexagon V75** tramite stack nativo Qualcomm (**QAIRT: QNN HTP + Genie SDK**). È vietata l'esecuzione su CPU/GPU via Termux o `llama.cpp`, ed è esclusa al momento la creazione di app/APK Gradle Android (per evitare restrizioni SELinux `untrusted_app` su `/dev/fastrpc-cdsp` e kill in background).
* **Ambiente Host di Build & Workspace:**
  * **Moduli 1 & 2 (Python / AI Hub / Tool Host x86_64):** Container Distrobox (Ubuntu 24.04 x86_64) con cartella `~/Scaricati` condivisa dall'host.
  * **Modulo 3 (Cross-compilazione C++ & Deploy `adb`):** Eseguito **nativamente su host Fedora 44** dentro `/home/antoniopassaro/Scaricati/qnn_workspace/` utilizzando **QAIRT SDK `2.50.0.260828`** (Genie C API `1.20.0`) e **Android NDK r30 LTS** (`aarch64-linux-android28-clang++`).
* **Percorsi Chiave:**
  * Workspace host: `/home/antoniopassaro/Scaricati/qnn_workspace/`
  * QAIRT SDK: `/home/antoniopassaro/Scaricati/qnn_workspace/qairt/2.50.0.260828`
  * Android NDK r30: `/home/antoniopassaro/Scaricati/qnn_workspace/ndk` (estratto da `/home/antoniopassaro/Scaricati/android-ndk-r30-linux.zip`, evitando `/tmp` su `tmpfs`)
  * Bundle modello host: `/home/antoniopassaro/Scaricati/qnn_workspace/genie_bundle_qwen3/`
  * Sorgenti server host: `/home/antoniopassaro/Scaricati/qnn_workspace/npu-openai-server/` (`npu-openai-server.cpp`, `third_party/httplib.h`, `third_party/json.hpp`)
  * Directory deploy sul OnePlus Pad 2: `/data/local/tmp/npu_llm/`
  * IP LAN attuale del tablet: `192.168.10.166:8080`

---

## 1. Cambio di Paradigma: Perché la NPU non è `llama.cpp`

Chi proviene da `llama.cpp` (CPU/GPU) è abituato a un flusso dinamico: scarica un file `.gguf` ed esegue `llama-cli` che adatta i kernel di calcolo a qualsiasi lunghezza di input al volo (*runtime JIT/dinamico*).

Una **NPU mobile (Hexagon HTP)** segue un modello architetturale opposto:
1. **Non è una CPU né una GPU general-purpose:** è un acceleratore *dataflow* specializzato per algebra lineare quantizzata con una memoria SRAM interna minuscola (**VTCM**, pochi megabyte).
2. **Richiede compilazione Ahead-Of-Time (AOT):** non supporta tensori di dimensione variabile a runtime. Ogni operazione, dimensione di input e schema di *tiling* nella VTCM deve essere calcolato e congelato **prima** in binari specifici per quel chip (**Context Binary `.bin`**).

| Concetto | Mondo `llama.cpp` (CPU / GPU) | Mondo Qualcomm NPU (QAIRT / Genie) |
| :--- | :--- | :--- |
| **Formato Modello** | `.gguf` (pesi + metadati) | 4 file `.bin` (*Context Binaries*) + `tokenizer.json` |
| **Compilazione** | Kernel generici in `llama-cli` | Cross-compilazione AOT per singolo chip (`SM8650 / V75`) |
| **Runtime LLM** | `llama.cpp` | **Genie** (`libGenie.so`) sopra **QNN** (`libQnnHtp.so`) |
| **Server API** | `llama-server` | Demone C++ nativo (`cpp-httplib` + `libGenie.so`) |
| **Configurazione** | Flag CLI + header GGUF | `genie_config.json` + `htp_backend_ext_config.json` |
| **Analogia C/C++** | Interprete / JIT | Cross-compilazione `gcc -c -march=hexagon-v75` + linker `ld` |

---

## 2. Architettura Completa End-to-End (Dal Client LAN al Silicio)

```text
[ CLIENT IN LAN: PC / VS Code / Continue / Cursor / Cline / Alpaca ]
        |
        |  HTTP/1.1 JSON + SSE (Server-Sent Events)  [MODULO 3 - ATTIVO IN LAN]
        |  GET /health | GET /v1/models | POST /v1/chat/completions (stream: true/false)
        v
+-------------------------------------------------------------------------+
| ONEPLUS PAD 2 - ARM64 Kryo CPU (Android User-Space / setsid daemon)     |
|                                                                         |
|  [ 1. Server HTTP & OpenAI Adapter (Demone C++ NDK) ]    [MODULO 3 OK]  |
|      • Coda di inferenza single-slot (std::mutex npu_mutex)             |
|      • ChatML Template (<|im_start|>...<|im_end|>) + <tool_call>/<tool_response> |
|      • Sliding-window applicativo sui messages + guardrail token        |
|      • Token counting (GenieTokenizer_encode) + GenieDialog_setMaxNumTokens |
|      • Traduzione parametri OpenAI (temp, greedy, top_p, top_k, seed, stop) |
|      • Buffer UTF-8 chunk parziali + filtro stop-sequence SSE           |
|      • Diagnostica KV reale (GENIE_DIALOG_PARAM_CONTEXT_OCCUPANCY)      |
|      • Gestione persistente & Anti-Doze reversibile (start/stop scripts)|
|        |  Chiamate C API (GenieDialog_create / query / reset / signal)  |
|        v                                                                |
|  [ 2. libGenie.so (Generative AI Inference Engine 1.20.0) ] [MODULO 2 OK] |
|      • Tokenizer BPE (tokenizer.json), Sampler, InferenceScheduler      |
|      • longcontext (sliding-window) abilitato per workaround reset KV   |
|      • Switch automatico tra grafo Prefill (ar128) e Decode (ar1)       |
|        |  API QNN (esecuzione sequenziale dei 4 shard)                  |
|        v                                                                |
|  [ 3. QNN Runtime + HTP Stub ]                           [MODULO 2 OK]  |
|      • libQnnHtp.so + libQnnHtpNetRunExtensions.so (htp_backend_ext)    |
|      • Mappa i 4 .bin (3.02 GB) in RAM con mmap() (use-mmap: true)      |
|      • Alloca ~328 MB su 8 buffer DMA-BUF (343933440 bytes)             |
|      • libQnnHtpV75Stub.so  <-- LD_LIBRARY_PATH punta qui               |
+--------|------------------------------------^---------------------------+
         |                                    |
         | FastRPC (/dev/fastrpc-cdsp)        | Shared RAM (DMA-BUF / mmap)
         | Invio comandi Zero-Copy            | I tensori restano in RAM
         v                                    |
+--------|------------------------------------v---------------------------+
| SOTTOSISTEMA HEXAGON cDSP (NPU V75 - Unsigned Protection Domain)        |
|                                                                         |
|  [ 4. libQnnHtpV75Skel.so ]  <-- ADSP_LIBRARY_PATH punta qui            |
|      • Decodifica gli schedule dei .bin e pilota il silicio             |
|      v                                                                  |
|  [ 5. VTCM (SRAM interna ultra-veloce) ]                                |
|      ├── HMX (Hexagon Matrix eXtensions) -> MatMul / Attention / Linear |
|      └── HVX (Hexagon Vector eXtensions) -> RMSNorm / RoPE / SiLU       |
+-------------------------------------------------------------------------+
```

---

## 3. Glossario Tecnico Ragionato (Acronimi & Componenti)

### Hardware & Memoria
* **SoC (System on Chip):** L'intero chip `SM8650` (Snapdragon 8 Gen 3) che integra CPU, GPU e cDSP.
* **UMA (Unified Memory Architecture):** Architettura in cui CPU e NPU accedono alla stessa RAM LPDDR5X fisica senza VRAM separata.
* **cDSP (Compute Digital Signal Processor):** Il processore dedicato al calcolo parallelo dentro il SoC, basato su architettura **Hexagon V75**.
* **HTP (Hexagon Tensor Processor):** Il motore neurale vero e proprio ("la NPU") dentro il cDSP.
* **HMX / HVX:** Unità di esecuzione dell'HTP rispettivamente per operazioni **matriciali** (pesanti) e **vettoriali** (normalizzazioni, attivazioni).
* **VTCM (Vector Tightly Coupled Memory):** Piccola SRAM interna al silicio HTP usata per il *tiling* ad altissima banda senza colpire continuamente la RAM esterna.
* **DCVS (Dynamic Clock and Voltage Scaling):** Governatore energetico del SoC che regola frequenze e voltaggi di NPU e bus RAM.

### Ponte Android ↔ cDSP & Permessi
* **FastRPC (`/dev/fastrpc-cdsp`):** Meccanismo kernel Android per invocazioni remote tra CPU ARM64 e cDSP passando puntatori di memoria condivisa (*DMA-BUF zero-copy*).
* **Stub & Skel:** La coppia proxy di FastRPC. Lo **Stub** (`libQnnHtpV75Stub.so`) gira su CPU e serializza le chiamate; lo **Skel** (`libQnnHtpV75Skel.so`) gira dentro il cDSP e guida l'hardware.
* **Unsigned PD (Unsigned Protection Domain):** Sandbox isolata dentro il cDSP che permette l'esecuzione di codice compute (`Skel`) senza firme crittografiche proprietarie di produzione OEM.
* **`LD_LIBRARY_PATH`:** Variabile d'ambiente Linux/Android che indica dove cercare le librerie ARM64 (`.so` per la CPU).
* **`ADSP_LIBRARY_PATH`:** Variabile letta dal daemon `adsprpc` per trovare lo **`Skel`** (`libQnnHtpV75Skel.so`) da iniettare nel cDSP.

### Stack Software & Modello
* **QAIRT (Qualcomm AI Runtime):** L'SDK completo di Qualcomm (`2.50.0.260828`) che unifica QNN e Genie.
* **QNN (Qualcomm AI Engine Direct):** Runtime di basso livello (analogo a CUDA/Vulkan) per eseguire grafi compilati su `QnnCpu`, `QnnGpu` o **`QnnHtp`** (NPU).
* **Genie (Generative AI Inference Engine):** Motore LLM sopra QNN (C API `1.20.0`, wrapper interno `qualla` + `InferenceScheduler` + `KVManager`).
* **AIMET:** Toolkit Qualcomm usato per calibrare e quantizzare i pesi prima della compilazione.
* **`W4A16`:** Pesi quantizzati a **4 bit interi (`INT4`)**, attivazioni a **16 bit (`FP16`/`INT16`)**. Riduce di 4× la banda richiesta dalla LPDDR5X mantenendo alta la qualità su codice e JSON.
* **RoPE (Rotary Position Embedding):** Codifica matematica delle posizioni dei token nell'Attention.
* **TTFT (Time To First Token):** Latenza dall'invio del prompt alla generazione del primo token di risposta.
* **SSE (Server-Sent Events):** Protocollo HTTP (`Content-Type: text/event-stream`) usato dalle API OpenAI per inviare i token uno alla volta in tempo reale al client.

---

## 4. Modulo 1 `[COMPLETATO]` — Scelta, Compilazione e Linking del Modello

### 4.1 Scelta del Modello e Dimensionamento
* **`Qwen3-4B-Instruct-2507` (`DEFAULT_W4A16`)**: ~3.02 GB totali. Pre-quantizzato da Qualcomm (nessuna calibrazione AIMET locale necessaria), ottimizzato per codice/JSON/agenti senza blocchi `<think>` superflui.
* **Token speciali verificati (`added_tokens.json` / `tokenizer.json`):**
  * `<|endoftext|>`: `151643` (`bos-token`)
  * `<|im_start|>`: `151644`
  * `<|im_end|>`: `151645` (`eos-token`)
  * `<tool_call>`: `151657`, `</tool_call>`: `151658`
  * `<tool_response>`: `151665`, `</tool_response>`: `151666`
  * `<think>`: `151667`, `</think>`: `151668`

### 4.2 Fix Ambiente Distrobox (Ubuntu 24.04 — Usato per Modulo 1)
```bash
df -hT   # Verifica di puntare a un filesystem reale (ext4/btrfs/xfs), NON tmpfs

export WORK_DIR="$HOME/qai_work"
mkdir -p "$WORK_DIR"/{tmp,hf_cache,xdg_cache}

export TMPDIR="$WORK_DIR/tmp"
export TEMP="$WORK_DIR/tmp"
export TMP="$WORK_DIR/tmp"
export HF_HOME="$WORK_DIR/hf_cache"
export HUGGINGFACE_HUB_CACHE="$WORK_DIR/hf_cache/hub"
export XDG_CACHE_HOME="$WORK_DIR/xdg_cache"
export TORCH_HOME="$WORK_DIR/xdg_cache/torch"
```

### 4.3 Pipeline di Build: 4 Shard × 10 Grafi (`CompileJob` → `LinkJob`)
```text
[ Sorgente: ONNX + model.data + model.encodings (36 Layer Transformer) ]
        |
        +---> Taglio orizzontale in 4 SHARD (part1_of_4 ... part4_of_4)
        |
        +---> Per OGNI shard, 10 shape statiche (CompileJob):
              ├── Prefill: prompt_ar128_cl{512, 1024, 2048, 3072, 4096}
              └── Decode:  token_ar1_cl{512, 1024, 2048, 3072, 4096}
                    (4 shard x 10 varianti = 40 CompileJob)
        |
        v
[ FASE A: 40 CompileJob Cloud (Target: "Samsung Galaxy S24 (Family)" == SM8650 V75) ]
        |
        v
[ FASE B: 4 LinkJob Cloud (1 per shard, Weight Sharing + Buffer Sharing) ]
        |
        v
[ OUTPUT FINALE MODULO 1: $WS/genie_bundle_qwen3/ ]
  ├── qwen3_4b_instruct_2507_part1_of_4.bin  ( 743 MB ) -> Embedding + primi layer
  ├── qwen3_4b_instruct_2507_part2_of_4.bin  ( 632 MB ) -> Layer intermedi
  ├── qwen3_4b_instruct_2507_part3_of_4.bin  ( 632 MB ) -> Layer intermedi
  ├── qwen3_4b_instruct_2507_part4_of_4.bin  (1011 MB ) -> Ultimi layer + LM Head (151.936 token)
  └── tokenizer.json                         (  ~11 MB )
```

---

## 5. Modulo 2 `[COMPLETATO]` — Runtime Nativo Android, Configurazioni Definitivi & Benchmark

### 5.1 Configurazioni Hardware & Genie Attuali (Definitive)

#### 1. `htp_backend_ext_config.json`
```json
{
    "devices": [
        {
            "soc_model": 57,
            "dsp_arch": "v75",
            "cores": [
                {
                    "core_id": 0,
                    "perf_profile": "burst",
                    "rpc_control_latency": 100
                }
            ]
        }
    ]
}
```

#### 2. `genie_config.json` (Aggiornato con workaround `longcontext` verificato)
```json
{
    "dialog": {
        "version": 1,
        "type": "basic",
        "context": {
            "version": 1,
            "size": 4096,
            "n-vocab": 151936,
            "bos-token": 151643,
            "eos-token": 151645
        },
        "sampler": {
            "version": 1,
            "seed": -1,
            "temp": 0.7,
            "top-k": 40,
            "top-p": 0.9
        },
        "tokenizer": {
            "version": 1,
            "path": "tokenizer.json"
        },
        "engine": {
            "version": 1,
            "n-threads": 3,
            "longcontext": {
                "version": 1,
                "type": "sliding-window",
                "sliding-window": {
                    "version": 1,
                    "window-size": 4096
                }
            },
            "backend": {
                "version": 1,
                "type": "QnnHtp",
                "QnnHtp": {
                    "version": 1,
                    "use-mmap": true,
                    "spill-fill-bufsize": 0,
                    "mmap-budget": 0,
                    "poll": true,
                    "cpu-mask": "0xe0",
                    "kv-dim": 128,
                    "allow-async-init": false,
                    "pos-id-dim": 64,
                    "rope-theta": 5000000
                },
                "extensions": "htp_backend_ext_config.json"
            },
            "model": {
                "version": 1,
                "type": "binary",
                "binary": {
                    "version": 1,
                    "ctx-bins": [
                        "qwen3_4b_instruct_2507_part1_of_4.bin",
                        "qwen3_4b_instruct_2507_part2_of_4.bin",
                        "qwen3_4b_instruct_2507_part3_of_4.bin",
                        "qwen3_4b_instruct_2507_part4_of_4.bin"
                    ]
                }
            }
        }
    }
}
```
*Nota sul blocco `"longcontext"` aggiunto in sessione:* In `Dialog.cpp:1528`, `"longcontext"` va dentro `"dialog" -> "engine"`, e `validateSlidingWindowConfig` (`Dialog.cpp:1244-1265`) accetta solo `"version": 1` e `"window-size"`. Questo aggira un bug interno di `libGenie.so` (vedi Sezione 7) senza cambiare comportamento sulle conversazioni sotto i `3968` token.

### 5.2 Deploy su Tablet (`/data/local/tmp/npu_llm/`) & Benchmark (`profile.json`)
File su tablet: `libGenie.so`, `libQnnHtp.so`, `libQnnSystem.so`, `libQnnHtpNetRunExtensions.so`, `libQnnHtpV75Stub.so`, `libQnnHtpV75CalculatorStub.so`, `libQnnHtpV75Skel.so`, `libCalculator_skel.so`, `qnn-platform-validator`, `genie-t2t-run`, `npu-openai-server`, `start_server.sh`, `stop_server.sh`, `status_server.sh`, i 4 `.bin`, `tokenizer.json`, `genie_config.json`, `htp_backend_ext_config.json`.

Comando benchmark originale:
```bash
LD_LIBRARY_PATH=/data/local/tmp/npu_llm \
ADSP_LIBRARY_PATH=/data/local/tmp/npu_llm \
./genie-t2t-run -c genie_config.json \
  -p "<|im_start|>user\n...<|im_end|>\n<|im_start|>assistant\n" \
  --profile profile.json
```

| Metrica (`profile.json` / Server Log) | Valore Misurato | Note |
| :--- | :--- | :--- |
| `GenieDialog_create` (`init-time`) | **5.20 s** (`genie-t2t-run`) / **3875 ms** (`npu-openai-server`) | Una tantum all'avvio |
| `prompt-processing-rate` (Prefill) | **356.51 tok/s** | Unità HMX (`prompt_ar128`) |
| `time-to-first-token` (TTFT) | **75.75 ms** | — |
| `token-generation-rate` (Decode) | **18.27 tok/s** | `token_ar1` su LPDDR5X |
| Buffer DMA-BUF allocati | **343.933.440 byte (~328 MB)** su 8 buffer | Oltre ai 3.02 GB `mmap` |
| `GenieDialog_free` | **0.31 s** | Rilascio pulito cDSP |

---

## 6. Modulo 3 `[IN CORSO]` — Server HTTP OpenAI, Toolchain, Codice Definitivo & Script

### 6.1 Toolchain & Smoke Test ELF
* **OS Host:** Fedora 44 nativo.
* **QAIRT SDK:** `2.50.0.260828` (Genie C API `1.20.0`, verificata con `test_genie_link` su tablet).
* **Analisi `readelf -d libGenie.so`:** Linka solo `libc.so`, `libm.so`, `libdl.so`, `liblog.so` (niente `libc++_shared.so`). Compilazione con `-static-libstdc++`.
* **Comando di compilazione & deploy completo su Fedora 44:**
```bash
export WS="/home/antoniopassaro/Scaricati/qnn_workspace"
export QAIRT_SDK="$WS/qairt/2.50.0.260828"
export NDK_CLANG=$(find "$WS/ndk" -name "aarch64-linux-android28-clang++" | head -n1)
export GENIE_INC=$(dirname "$(find "$QAIRT_SDK" -name "GenieDialog.h" | head -n1)")
export GENIE_LIB=$(dirname "$(find "$QAIRT_SDK/lib" -path "*aarch64-android*" -name "libGenie.so" | head -n1)")

"$NDK_CLANG" -std=c++17 -O2 -Wall -Wextra -static-libstdc++ \
  -I"$WS/npu-openai-server/third_party" \
  -I"$GENIE_INC" \
  "$WS/npu-openai-server/npu-openai-server.cpp" \
  -L"$GENIE_LIB" -lGenie -llog -pthread \
  -Wl,-rpath,/data/local/tmp/npu_llm \
  -o "$WS/npu-openai-server/npu-openai-server"

adb push "$WS/npu-openai-server/npu-openai-server" /data/local/tmp/npu_llm/
adb push "$WS/genie_bundle_qwen3/genie_config.json" /data/local/tmp/npu_llm/
adb shell "chmod +x /data/local/tmp/npu_llm/npu-openai-server"
```

### 6.2 Firme Verificate dell'SDK QAIRT `2.50.0.260828`
* `GenieDialog_QueryCallback_t`: `void (*)(const char* response, const GenieDialog_SentenceCode_t sentenceCode, const void* userData)` (`GENIE_DIALOG_SENTENCE_ABORT = 4`).
* `GenieDialog_setStopSequence`: accetta JSON `{"stop-sequence": [...]}` (`Dialog.cpp`).
* `GenieDialog_setMaxNumTokens`: imposta `m_tokenLimit` (`Dialog.cpp:4009`, limite massimo token generati).
* `GenieDialog_getValue(dialog, GENIE_DIALOG_PARAM_CONTEXT_OCCUPANCY, nullptr, &dt, &val)` → `GENIE_DATATYPE_UINT_32`, `val.uint32Value` (`GenieDialog.cpp:708-712`).
* `GenieSamplerConfig_createFromJson` + `GenieSampler_applyConfig` (`GenieSampler.h:189`) + `GenieSamplerConfig_free`: accetta `{"sampler": {"version": 1, "seed": ..., "temp": ..., "top-k": ..., "top-p": ...}}`. Chiavi valide in `Sampler.cpp:204`: `seed`, `top-p`, `top-k`, `temp`, `type`, `callback-name`, `penalize-last-n`, `repetition-penalty`, `presence-penalty`, `frequency-penalty`.
* `GenieTokenizer_encode`: richiede `Genie_AllocCallback_t` e liberazione con `std::free(const_cast<int32_t*>(token_ids))`.

### 6.3 Codice Sorgente Integrale Attuale: `/home/antoniopassaro/Scaricati/qnn_workspace/npu-openai-server/npu-openai-server.cpp`

```cpp
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "httplib.h"
#include "json.hpp"

#include "GenieCommon.h"
#include "GenieDialog.h"
#include "GenieLog.h"
#include "GenieSampler.h"
#include "GenieTokenizer.h"

using json = nlohmann::json;
namespace fs = std::filesystem;

namespace {

httplib::Server* g_server = nullptr;
std::mutex g_log_mutex;

void signal_handler(int sig) {
    std::cerr << "\n[Server] Segnale ricevuto (" << sig << "), arresto in corso..." << std::endl;
    if (g_server) {
        g_server->stop();
    }
}

void genie_log_callback(const GenieLog_Handle_t /*handle*/,
                        const char* fmt,
                        GenieLog_Level_t level,
                        uint64_t /*timestamp*/,
                        va_list args) {
    if (!fmt) return;
    std::lock_guard<std::mutex> lock(g_log_mutex);
    const char* lvl = "LOG";
    switch (level) {
        case GENIE_LOG_LEVEL_ERROR: lvl = "ERR"; break;
        case GENIE_LOG_LEVEL_WARN: lvl = "WRN"; break;
        case GENIE_LOG_LEVEL_INFO: lvl = "INF"; break;
        case GENIE_LOG_LEVEL_VERBOSE: lvl = "VRB"; break;
    }
    std::fprintf(stderr, "[Genie/%s] ", lvl);
    std::vfprintf(stderr, fmt, args);
    std::size_t len = std::strlen(fmt);
    if (len == 0 || fmt[len - 1] != '\n') {
        std::fputc('\n', stderr);
    }
    std::fflush(stderr);
}

template <typename T>
T json_opt(const json& obj, const char* key, const T& def_val) {
    if (!obj.is_object() || !obj.contains(key) || obj[key].is_null()) {
        return def_val;
    }
    try {
        return obj[key].get<T>();
    } catch (...) {
        return def_val;
    }
}

int64_t unix_timestamp_now() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string make_chat_id() {
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::steady_clock::now().time_since_epoch())
                  .count();
    return "chatcmpl-npu-" + std::to_string(ms);
}

void tokenizer_alloc_cb(const size_t size, const char** allocatedData) {
    if (!allocatedData) return;
    *allocatedData = static_cast<const char*>(std::malloc(size > 0 ? size : 1));
}

struct GenieContext {
    GenieLog_Handle_t logger = nullptr;
    GenieDialog_Handle_t dialog = nullptr;
    GenieTokenizer_Handle_t tokenizer = nullptr;
    GenieSampler_Handle_t sampler = nullptr;
    std::mutex npu_mutex;

    std::string model_id = "qwen3-4b-instruct-2507-npu";
    uint32_t context_size = 4096;

    double default_temp = 0.7;
    double default_top_p = 0.9;
    int32_t default_top_k = 40;
    int32_t default_seed = -1;
};

uint32_t get_kv_occupancy(GenieDialog_Handle_t dialog) {
    if (!dialog) return 0;
    Genie_DataType_t dt = GENIE_DATATYPE_UINT_32;
    Genie_Value_t val{};
    Genie_Status_t st = GenieDialog_getValue(
        dialog, GENIE_DIALOG_PARAM_CONTEXT_OCCUPANCY, nullptr, &dt, &val);
    if (st != GENIE_STATUS_SUCCESS) {
        return 0;
    }
    return val.uint32Value;
}

bool ensure_dialog_reset(GenieContext& ctx, const char* phase) {
    if (!ctx.dialog) return false;
    uint32_t before = get_kv_occupancy(ctx.dialog);
    Genie_Status_t st = GenieDialog_reset(ctx.dialog);
    if (st != GENIE_STATUS_SUCCESS) {
        std::cerr << "[KV/" << phase << "] ERRORE GenieDialog_reset fallito (status=" << st
                  << ", occ_before=" << before << ")" << std::endl;
        return false;
    }
    uint32_t after = get_kv_occupancy(ctx.dialog);
    if (after != 0) {
        std::cerr << "[KV/" << phase << "] Warning: occupancy post-reset=" << after
                  << " (before=" << before << "), ritento reset..." << std::endl;
        st = GenieDialog_reset(ctx.dialog);
        after = get_kv_occupancy(ctx.dialog);
        if (st != GENIE_STATUS_SUCCESS || after != 0) {
            std::cerr << "[KV/" << phase << "] ERRORE reset persistente (status=" << st
                      << ", occ=" << after << ")" << std::endl;
            return false;
        }
    }
    return true;
}

uint32_t count_tokens(GenieTokenizer_Handle_t tokenizer, const std::string& text) {
    if (!tokenizer || text.empty()) return 0;
    const int32_t* token_ids = nullptr;
    uint32_t num_tokens = 0;
    Genie_Status_t st = GenieTokenizer_encode(
        tokenizer, text.c_str(), tokenizer_alloc_cb, &token_ids, &num_tokens);
    if (token_ids) {
        std::free(const_cast<int32_t*>(token_ids));
    }
    if (st != GENIE_STATUS_SUCCESS) {
        std::cerr << "[Tokenizer] GenieTokenizer_encode fallito (status=" << st
                  << ", len=" << text.size() << ")" << std::endl;
        return 0;
    }
    return num_tokens;
}

std::string extract_message_content(const json& msg) {
    std::string out;
    if (msg.contains("content") && !msg["content"].is_null()) {
        const auto& content = msg["content"];
        if (content.is_string()) {
            out = content.get<std::string>();
        } else if (content.is_array()) {
            for (const auto& part : content) {
                if (part.is_object() &&
                    json_opt<std::string>(part, "type", "") == "text" &&
                    part.contains("text") && part["text"].is_string()) {
                    if (!out.empty()) out += "\n";
                    out += part["text"].get<std::string>();
                }
            }
        } else {
            out = content.dump(-1, ' ', false, json::error_handler_t::replace);
        }
    }

    if (msg.contains("tool_calls") && msg["tool_calls"].is_array() && !msg["tool_calls"].empty()) {
        for (const auto& tc : msg["tool_calls"]) {
            if (!out.empty()) out += "\n";
            if (tc.contains("function") && tc["function"].is_object()) {
                const auto& fn = tc["function"];
                json call_obj = {
                    {"name", json_opt<std::string>(fn, "name", "")},
                    {"arguments", fn.contains("arguments") ? fn["arguments"] : json::object()}
                };
                if (call_obj["arguments"].is_string()) {
                    try {
                        call_obj["arguments"] = json::parse(call_obj["arguments"].get<std::string>());
                    } catch (...) {
                    }
                }
                out += "<tool_call>\n" +
                       call_obj.dump(-1, ' ', false, json::error_handler_t::replace) +
                       "\n</tool_call>";
            } else {
                out += "<tool_call>\n" +
                       tc.dump(-1, ' ', false, json::error_handler_t::replace) +
                       "\n</tool_call>";
            }
        }
    }
    return out;
}

std::string build_chatml_prompt_from_messages(const std::vector<json>& messages,
                                              const std::string& tools_instruction) {
    std::ostringstream oss;
    std::string pending_tools = tools_instruction;
    bool has_system = false;

    for (const auto& m : messages) {
        std::string role = json_opt<std::string>(m, "role", "user");
        if (role == "developer") role = "system";

        std::string content = extract_message_content(m);
        if (role == "tool") {
            role = "user";
            content = "<tool_response>\n" + content + "\n</tool_response>";
        }

        if (role == "system") {
            has_system = true;
            if (!pending_tools.empty()) {
                content += pending_tools;
                pending_tools.clear();
            }
        }
        oss << "<|im_start|>" << role << "\n" << content << "<|im_end|>\n";
    }

    if (!has_system && !pending_tools.empty()) {
        std::string sys_block = "<|im_start|>system\nYou are a helpful assistant." +
                                pending_tools + "<|im_end|>\n";
        return sys_block + oss.str() + "<|im_start|>assistant\n";
    }

    oss << "<|im_start|>assistant\n";
    return oss.str();
}

void strip_stop_sequences(std::string& text, const std::vector<std::string>& stops) {
    for (const auto& s : stops) {
        if (s.empty()) continue;
        size_t pos = text.find(s);
        if (pos != std::string::npos) {
            text.erase(pos);
        }
    }
}

void apply_sampler(GenieContext& ctx, double temp, double top_p, int32_t top_k, int32_t seed) {
    if (!ctx.sampler) return;

    if (temp <= 0.001) {
        temp = 0.01;
        top_k = 1;
        top_p = 1.0;
    } else {
        if (temp > 2.0) temp = 2.0;
        if (top_p < 0.01) top_p = 0.01;
        if (top_p > 1.0) top_p = 1.0;
        if (top_k < 0) top_k = 40;
    }

    json sampler_cfg = {
        {"sampler", {
            {"version", 1},
            {"seed", seed},
            {"temp", temp},
            {"top-k", top_k},
            {"top-p", top_p}
        }}
    };

    GenieSamplerConfig_Handle_t sc_handle = nullptr;
    Genie_Status_t st = GenieSamplerConfig_createFromJson(sampler_cfg.dump().c_str(), &sc_handle);
    if (st != GENIE_STATUS_SUCCESS || !sc_handle) {
        std::cerr << "[Sampler] Warning: GenieSamplerConfig_createFromJson fallito (status=" << st << ")" << std::endl;
        return;
    }

    st = GenieSampler_applyConfig(ctx.sampler, sc_handle);
    if (st != GENIE_STATUS_SUCCESS) {
        std::cerr << "[Sampler] Warning: GenieSampler_applyConfig fallito (status=" << st << ")" << std::endl;
    }
    GenieSamplerConfig_free(sc_handle);
}

void apply_stop_sequences(GenieContext& ctx, const std::vector<std::string>& stops) {
    json stop_cfg = {{"stop-sequence", stops}};
    Genie_Status_t st = GenieDialog_setStopSequence(ctx.dialog, stop_cfg.dump().c_str());
    if (st != GENIE_STATUS_SUCCESS) {
        std::cerr << "[StopSeq] Warning: GenieDialog_setStopSequence fallito (status=" << st << ")" << std::endl;
    }
}

void prepare_dialog(GenieContext& ctx,
                    double temp,
                    double top_p,
                    int32_t top_k,
                    int32_t seed,
                    const std::vector<std::string>& stops,
                    uint32_t max_gen_tokens) {
    uint32_t occ = get_kv_occupancy(ctx.dialog);
    if (occ != 0) {
        std::cerr << "[KV/Pre] Occupancy residua trovata (" << occ << "), eseguo reset..." << std::endl;
        ensure_dialog_reset(ctx, "pre");
    }
    apply_sampler(ctx, temp, top_p, top_k, seed);
    apply_stop_sequences(ctx, stops);
    Genie_Status_t max_st = GenieDialog_setMaxNumTokens(ctx.dialog, max_gen_tokens);
    if (max_st != GENIE_STATUS_SUCCESS) {
        std::cerr << "[Dialog] Warning: GenieDialog_setMaxNumTokens(" << max_gen_tokens
                  << ") fallito (status=" << max_st << ")" << std::endl;
    }
}

size_t trailing_incomplete_utf8_len(const std::string& s) {
    if (s.empty()) return 0;
    size_t n = s.size();
    size_t i = n;
    size_t back = 0;
    while (i > 0 && back < 4) {
        --i;
        ++back;
        unsigned char c = static_cast<unsigned char>(s[i]);
        if ((c & 0x80) == 0) {
            return 0;  // ASCII completo
        }
        if ((c & 0xC0) != 0x80) {
            size_t expected = 1;
            if ((c & 0xE0) == 0xC0) expected = 2;
            else if ((c & 0xF0) == 0xE0) expected = 3;
            else if ((c & 0xF8) == 0xF0) expected = 4;
            else return 0;
            return (back < expected) ? back : 0;
        }
    }
    return 0;
}

size_t matching_stop_prefix_len(const std::string& buf, const std::vector<std::string>& stops) {
    size_t max_keep = 0;
    for (const auto& s : stops) {
        if (s.empty()) continue;
        size_t max_check = std::min(buf.size(), s.size() - 1);
        for (size_t k = max_check; k > 0; --k) {
            if (buf.compare(buf.size() - k, k, s, 0, k) == 0) {
                if (k > max_keep) max_keep = k;
                break;
            }
        }
    }
    return max_keep;
}

struct QueryStreamState {
    httplib::DataSink* sink = nullptr;
    std::string full_text;
    std::string utf8_carry;
    std::string pending_sse;
    std::vector<std::string> stops;
    std::string finish_reason = "stop";
    std::string chat_id;
    std::string model_id;
    int64_t created_ts = 0;

    uint32_t max_tokens = 4096;
    std::atomic<uint32_t> chunk_count{0};
    std::atomic<bool> abort_requested{false};
    bool stop_hit = false;

    std::mutex cv_mutex;
    std::condition_variable cv;
    bool query_finished = false;
};

bool emit_sse_chunk(httplib::DataSink& sink, const json& payload) {
    std::string line = "data: " + payload.dump(-1, ' ', false, json::error_handler_t::replace) + "\n\n";
    return sink.write(line.data(), line.size());
}

bool emit_sse_delta_text(QueryStreamState& state, const std::string& text) {
    if (text.empty() || !state.sink) return true;
    if (!state.sink->is_writable()) {
        state.abort_requested.store(true, std::memory_order_release);
        return false;
    }
    json delta_chunk = {
        {"id", state.chat_id},
        {"object", "chat.completion.chunk"},
        {"created", state.created_ts},
        {"model", state.model_id},
        {"choices", json::array({
            {
                {"index", 0},
                {"delta", {{"content", text}}},
                {"finish_reason", nullptr}
            }
        })}
    };
    if (!emit_sse_chunk(*state.sink, delta_chunk)) {
        state.abort_requested.store(true, std::memory_order_release);
        return false;
    }
    return true;
}

void genie_query_callback(const char* response,
                          const GenieDialog_SentenceCode_t sentenceCode,
                          const void* userData) {
    auto* state = const_cast<QueryStreamState*>(static_cast<const QueryStreamState*>(userData));
    if (!state) return;

    if (sentenceCode == GENIE_DIALOG_SENTENCE_ABORT) {
        state->abort_requested.store(true, std::memory_order_release);
        return;
    }

    if (state->stop_hit || state->abort_requested.load(std::memory_order_acquire)) {
        return;
    }

    if (response != nullptr && response[0] != '\0') {
        std::string chunk(response);
        state->chunk_count.fetch_add(1, std::memory_order_relaxed);

        if (state->sink != nullptr) {
            std::string combined = std::move(state->utf8_carry);
            combined += chunk;
            state->utf8_carry.clear();

            size_t incomplete = trailing_incomplete_utf8_len(combined);
            if (incomplete > 0) {
                state->utf8_carry = combined.substr(combined.size() - incomplete);
                combined.erase(combined.size() - incomplete);
            }

            state->pending_sse += combined;

            size_t earliest_stop = std::string::npos;
            for (const auto& s : state->stops) {
                if (s.empty()) continue;
                size_t pos = state->pending_sse.find(s);
                if (pos != std::string::npos && pos < earliest_stop) {
                    earliest_stop = pos;
                }
            }

            if (earliest_stop != std::string::npos) {
                std::string to_send = state->pending_sse.substr(0, earliest_stop);
                state->pending_sse.clear();
                state->utf8_carry.clear();
                state->full_text += to_send;
                state->stop_hit = true;
                emit_sse_delta_text(*state, to_send);
                return;
            }

            size_t keep = matching_stop_prefix_len(state->pending_sse, state->stops);
            if (state->pending_sse.size() > keep) {
                size_t send_len = state->pending_sse.size() - keep;
                std::string to_send = state->pending_sse.substr(0, send_len);
                state->pending_sse.erase(0, send_len);
                state->full_text += to_send;
                if (!emit_sse_delta_text(*state, to_send)) {
                    return;
                }
            }
        } else {
            state->full_text += chunk;
        }
    }

    if (sentenceCode == GENIE_DIALOG_SENTENCE_END && state->sink != nullptr && !state->stop_hit) {
        if (!state->utf8_carry.empty()) {
            state->pending_sse += state->utf8_carry;
            state->utf8_carry.clear();
        }
        if (!state->pending_sse.empty()) {
            strip_stop_sequences(state->pending_sse, state->stops);
            if (!state->pending_sse.empty()) {
                state->full_text += state->pending_sse;
                emit_sse_delta_text(*state, state->pending_sse);
            }
            state->pending_sse.clear();
        }
    }
}

void set_cors_headers(httplib::Response& res) {
    res.set_header("Access-Control-Allow-Origin", "*");
    res.set_header("Access-Control-Allow-Headers", "Content-Type, Authorization, X-Requested-With");
    res.set_header("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
}

json make_openai_error(const std::string& message, const std::string& type, const std::string& code) {
    return {
        {"error", {
            {"message", message},
            {"type", type},
            {"param", nullptr},
            {"code", code}
        }}
    };
}

}  // namespace

int main(int argc, char* argv[]) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::setvbuf(stderr, nullptr, _IONBF, 0);

    std::string config_arg = (argc > 1) ? argv[1] : "genie_config.json";
    int port = (argc > 2) ? std::stoi(argv[2]) : 8080;
    std::string model_id = (argc > 3) ? argv[3] : "qwen3-4b-instruct-2507-npu";

    fs::path cfg_path(config_arg);
    if (cfg_path.has_parent_path()) {
        std::error_code ec;
        fs::current_path(cfg_path.parent_path(), ec);
        if (ec) {
            std::cerr << "[Init] Impossibile spostarsi in " << cfg_path.parent_path() << ": "
                      << ec.message() << std::endl;
            return 1;
        }
        cfg_path = cfg_path.filename();
    }

    std::ifstream cfg_file(cfg_path);
    if (!cfg_file.is_open()) {
        std::cerr << "[Init] File di configurazione non trovato: " << cfg_path << std::endl;
        return 1;
    }

    std::stringstream cfg_buf;
    cfg_buf << cfg_file.rdbuf();
    std::string config_json_str = cfg_buf.str();

    GenieContext ctx;
    ctx.model_id = model_id;

    try {
        json cfg_json = json::parse(config_json_str);
        if (cfg_json.contains("dialog")) {
            const auto& d = cfg_json["dialog"];
            if (d.contains("context")) {
                ctx.context_size = json_opt<uint32_t>(d["context"], "size", 4096);
            }
            if (d.contains("sampler")) {
                const auto& s = d["sampler"];
                ctx.default_temp = json_opt<double>(s, "temp", 0.7);
                ctx.default_top_p = json_opt<double>(s, "top-p", 0.9);
                ctx.default_top_k = json_opt<int32_t>(s, "top-k", 40);
                ctx.default_seed = json_opt<int32_t>(s, "seed", -1);
            }
        }
    } catch (const std::exception& e) {
        std::cerr << "[Init] JSON config non valido: " << e.what() << std::endl;
        return 1;
    }

    std::cout << "[Init] Genie C API Version: "
              << Genie_getApiMajorVersion() << "."
              << Genie_getApiMinorVersion() << "."
              << Genie_getApiPatchVersion() << std::endl;
    std::cout << "[Init] Caricamento modello NPU da " << fs::current_path() << "/" << cfg_path
              << " (context=" << ctx.context_size << ")..." << std::endl;

    auto t0 = std::chrono::steady_clock::now();

    Genie_Status_t log_st = GenieLog_create(nullptr, genie_log_callback, GENIE_LOG_LEVEL_WARN, &ctx.logger);
    if (log_st != GENIE_STATUS_SUCCESS) {
        std::cerr << "[Init] Note: GenieLog_create non attivato (status=" << log_st << ")" << std::endl;
        ctx.logger = nullptr;
    }

    GenieDialogConfig_Handle_t dialog_cfg = nullptr;
    Genie_Status_t st = GenieDialogConfig_createFromJson(config_json_str.c_str(), &dialog_cfg);
    if (st != GENIE_STATUS_SUCCESS || !dialog_cfg) {
        std::cerr << "[Init] GenieDialogConfig_createFromJson fallito: " << st << std::endl;
        return 1;
    }

    if (ctx.logger) {
        Genie_Status_t bl_st = GenieDialogConfig_bindLogger(dialog_cfg, ctx.logger);
        if (bl_st != GENIE_STATUS_SUCCESS) {
            std::cerr << "[Init] Warning: bindLogger fallito: " << bl_st << std::endl;
        }
    }

    st = GenieDialog_create(dialog_cfg, &ctx.dialog);
    GenieDialogConfig_free(dialog_cfg);
    if (st != GENIE_STATUS_SUCCESS || !ctx.dialog) {
        std::cerr << "[Init] GenieDialog_create fallito: " << st << std::endl;
        return 1;
    }

    st = GenieDialog_getTokenizer(ctx.dialog, &ctx.tokenizer);
    if (st != GENIE_STATUS_SUCCESS || !ctx.tokenizer) {
        std::cerr << "[Init] Warning: GenieDialog_getTokenizer fallito: " << st << std::endl;
    }

    st = GenieDialog_getSampler(ctx.dialog, &ctx.sampler);
    if (st != GENIE_STATUS_SUCCESS || !ctx.sampler) {
        std::cerr << "[Init] Warning: GenieDialog_getSampler fallito: " << st << std::endl;
    }

    auto t1 = std::chrono::steady_clock::now();
    auto init_ms = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
    std::cout << "[Init] Modello NPU residente pronto in " << init_ms << " ms!" << std::endl;

    httplib::Server svr;
    g_server = &svr;

    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    svr.new_task_queue = [] { return new httplib::ThreadPool(4); };
    svr.set_read_timeout(300, 0);
    svr.set_write_timeout(300, 0);

    svr.set_logger([](const httplib::Request& req, const httplib::Response& res) {
        std::cout << "[HTTP] " << req.remote_addr << " \"" << req.method << " " << req.path
                  << "\" -> " << res.status << std::endl;
    });

    svr.set_exception_handler([](const httplib::Request& req, httplib::Response& res, std::exception_ptr ep) {
        std::string err = "unknown";
        try {
            if (ep) std::rethrow_exception(ep);
        } catch (const std::exception& e) {
            err = e.what();
        } catch (...) {
        }
        std::cerr << "[HTTP Exception] " << req.method << " " << req.path << ": " << err << std::endl;
        set_cors_headers(res);
        res.status = 500;
        res.set_content(make_openai_error(err, "server_error", "internal_error").dump(), "application/json");
    });

    svr.Options(".*", [](const httplib::Request&, httplib::Response& res) {
        set_cors_headers(res);
        res.status = 204;
    });

    svr.Get("/health", [&ctx](const httplib::Request&, httplib::Response& res) {
        set_cors_headers(res);
        uint32_t occ = 0;
        {
            std::lock_guard<std::mutex> lock(ctx.npu_mutex);
            occ = get_kv_occupancy(ctx.dialog);
        }
        json out = {
            {"status", "ok"},
            {"model", ctx.model_id},
            {"context_size", ctx.context_size},
            {"kv_occupancy", occ}
        };
        res.set_content(out.dump(), "application/json");
    });

    svr.Get("/v1/models", [&ctx](const httplib::Request&, httplib::Response& res) {
        set_cors_headers(res);
        json out = {
            {"object", "list"},
            {"data", json::array({
                {
                    {"id", ctx.model_id},
                    {"object", "model"},
                    {"created", 1700000000},
                    {"owned_by", "qualcomm-hexagon-v75"}
                }
            })}
        };
        res.set_content(out.dump(), "application/json");
    });

    svr.Post("/v1/chat/completions", [&ctx](const httplib::Request& req, httplib::Response& res) {
        set_cors_headers(res);

        json req_json;
        try {
            req_json = json::parse(req.body);
        } catch (const std::exception& e) {
            std::cerr << "[400] JSON parse error: " << e.what() << std::endl;
            res.status = 400;
            res.set_content(
                make_openai_error(std::string("JSON non valido: ") + e.what(), "invalid_request_error", "invalid_json").dump(),
                "application/json");
            return;
        }

        if (!req_json.contains("messages") || !req_json["messages"].is_array() ||
            req_json["messages"].empty()) {
            std::cerr << "[400] 'messages' mancante o vuoto" << std::endl;
            res.status = 400;
            res.set_content(
                make_openai_error("Il campo 'messages' deve essere un array non vuoto.", "invalid_request_error", "invalid_messages").dump(),
                "application/json");
            return;
        }

        bool stream = json_opt<bool>(req_json, "stream", false);
        bool include_usage = false;
        if (req_json.contains("stream_options") && req_json["stream_options"].is_object()) {
            include_usage = json_opt<bool>(req_json["stream_options"], "include_usage", false);
        }

        double temp = json_opt<double>(req_json, "temperature", ctx.default_temp);
        double top_p = json_opt<double>(req_json, "top_p", ctx.default_top_p);
        int32_t top_k = json_opt<int32_t>(req_json, "top_k", ctx.default_top_k);
        int32_t seed = json_opt<int32_t>(req_json, "seed", ctx.default_seed);

        std::vector<std::string> stops = {"<|im_end|>", "<|endoftext|>"};
        if (req_json.contains("stop") && !req_json["stop"].is_null()) {
            if (req_json["stop"].is_string()) {
                std::string s = req_json["stop"].get<std::string>();
                if (!s.empty()) stops.push_back(s);
            } else if (req_json["stop"].is_array()) {
                for (const auto& item : req_json["stop"]) {
                    if (item.is_string()) {
                        std::string s = item.get<std::string>();
                        if (!s.empty()) stops.push_back(s);
                    }
                }
            }
        }

        // NOTA: Da aggiornare da 64 a 160 (safe_limit = 3936) per allinearsi al cache_budget reale 4096 - 128 = 3968
        const uint32_t safe_limit = (ctx.context_size > 64) ? (ctx.context_size - 64) : ctx.context_size;

        uint32_t requested_max = safe_limit;
        bool explicit_max = false;
        if (req_json.contains("max_tokens") && req_json["max_tokens"].is_number_integer()) {
            int64_t v = req_json["max_tokens"].get<int64_t>();
            if (v > 0) {
                requested_max = static_cast<uint32_t>(v);
                explicit_max = true;
            }
        } else if (req_json.contains("max_completion_tokens") &&
                   req_json["max_completion_tokens"].is_number_integer()) {
            int64_t v = req_json["max_completion_tokens"].get<int64_t>();
            if (v > 0) {
                requested_max = static_cast<uint32_t>(v);
                explicit_max = true;
            }
        }

        const uint32_t target_reply_reserve = explicit_max
            ? std::min<uint32_t>(requested_max, std::min<uint32_t>(1024, safe_limit / 2))
            : std::min<uint32_t>(512, safe_limit / 2);
        const uint32_t max_prompt_budget = (safe_limit > target_reply_reserve)
            ? (safe_limit - target_reply_reserve)
            : (safe_limit - 64);

        bool has_tools = req_json.contains("tools") && req_json["tools"].is_array() &&
                         !req_json["tools"].empty();
        std::string tools_instruction;
        if (has_tools) {
            tools_instruction =
                "\n\n# Available Tools\nYou may call tools when needed using JSON inside <tool_call></tool_call>:\n" +
                req_json["tools"].dump(-1, ' ', false, json::error_handler_t::replace);
        }

        std::vector<json> system_msgs;
        std::vector<json> conv_msgs;
        for (const auto& m : req_json["messages"]) {
            std::string role = json_opt<std::string>(m, "role", "user");
            if (role == "system" || role == "developer") {
                system_msgs.push_back(m);
            } else {
                conv_msgs.push_back(m);
            }
        }

        auto measure_prompt = [&ctx](const std::string& p) -> uint32_t {
            uint32_t t = count_tokens(ctx.tokenizer, p);
            if (t == 0 && !p.empty()) {
                t = static_cast<uint32_t>(p.size() / 3);
                std::cerr << "[Tokenizer] Fallback stima token=" << t << std::endl;
            }
            return t;
        };

        auto assemble_msgs = [&](size_t drop_conv_count) {
            std::vector<json> out = system_msgs;
            if (drop_conv_count < conv_msgs.size()) {
                out.insert(out.end(), conv_msgs.begin() + drop_conv_count, conv_msgs.end());
            } else if (!conv_msgs.empty()) {
                out.push_back(conv_msgs.back());
            }
            return out;
        };

        std::string prompt;
        uint32_t prompt_tokens = 0;
        size_t dropped_turns = 0;

        {
            std::lock_guard<std::mutex> lock(ctx.npu_mutex);

            prompt = build_chatml_prompt_from_messages(assemble_msgs(0), tools_instruction);
            prompt_tokens = measure_prompt(prompt);

            if (has_tools && prompt_tokens > max_prompt_budget) {
                std::string no_tools_prompt = build_chatml_prompt_from_messages(assemble_msgs(0), "");
                uint32_t no_tools_tok = measure_prompt(no_tools_prompt);
                std::cout << "[Chat] Prompt con tools (" << prompt_tokens
                          << " tok > budget " << max_prompt_budget
                          << "); escludo tools -> " << no_tools_tok << " tok." << std::endl;
                tools_instruction.clear();
                prompt = std::move(no_tools_prompt);
                prompt_tokens = no_tools_tok;
            }

            if (prompt_tokens > max_prompt_budget && conv_msgs.size() > 1) {
                size_t max_drop = conv_msgs.size() - 1;
                for (size_t drop = 1; drop <= max_drop; ++drop) {
                    std::string candidate = build_chatml_prompt_from_messages(assemble_msgs(drop), tools_instruction);
                    uint32_t cand_tok = measure_prompt(candidate);
                    dropped_turns = drop;
                    prompt = std::move(candidate);
                    prompt_tokens = cand_tok;
                    if (prompt_tokens <= max_prompt_budget) {
                        break;
                    }
                }
                std::cout << "[Chat/Window] Rimossi " << dropped_turns
                          << " vecchi messaggi per restare nel contesto (" << prompt_tokens
                          << " / " << max_prompt_budget << " tok)." << std::endl;
            }
        }

        if (prompt_tokens >= safe_limit - 16) {
            std::cerr << "[400] context_length_exceeded: prompt_tokens=" << prompt_tokens
                      << " >= " << (safe_limit - 16) << std::endl;
            res.status = 400;
            res.set_content(
                make_openai_error(
                    "Singolo messaggio/system prompt troppo lungo (" + std::to_string(prompt_tokens) +
                        " token su finestra " + std::to_string(ctx.context_size) + ").",
                    "invalid_request_error",
                    "context_length_exceeded")
                    .dump(),
                "application/json");
            return;
        }

        uint32_t remaining_ctx = safe_limit - prompt_tokens;
        uint32_t effective_max_tokens = std::max<uint32_t>(1, std::min(requested_max, remaining_ctx));

        std::cout << "[Chat] stream=" << (stream ? "true" : "false")
                  << " prompt_tokens=" << prompt_tokens
                  << " max_gen=" << effective_max_tokens
                  << " dropped=" << dropped_turns
                  << " body_bytes=" << req.body.size() << std::endl;

        std::string chat_id = make_chat_id();
        int64_t created_ts = unix_timestamp_now();

        if (stream) {
            res.set_header("Cache-Control", "no-cache");
            res.set_header("Connection", "keep-alive");

            res.set_chunked_content_provider(
                "text/event-stream",
                [&ctx, prompt, stops, temp, top_p, top_k, seed, prompt_tokens, effective_max_tokens,
                 chat_id, created_ts, include_usage](size_t /*offset*/, httplib::DataSink& sink) {
                    std::lock_guard<std::mutex> lock(ctx.npu_mutex);

                    prepare_dialog(ctx, temp, top_p, top_k, seed, stops, effective_max_tokens);

                    json role_chunk = {
                        {"id", chat_id},
                        {"object", "chat.completion.chunk"},
                        {"created", created_ts},
                        {"model", ctx.model_id},
                        {"choices", json::array({
                            {
                                {"index", 0},
                                {"delta", {{"role", "assistant"}, {"content", ""}}},
                                {"finish_reason", nullptr}
                            }
                        })}
                    };
                    if (!emit_sse_chunk(sink, role_chunk)) {
                        return false;
                    }

                    QueryStreamState state;
                    state.sink = &sink;
                    state.stops = stops;
                    state.chat_id = chat_id;
                    state.model_id = ctx.model_id;
                    state.created_ts = created_ts;
                    state.max_tokens = effective_max_tokens;

                    std::thread watcher([&]() {
                        bool abort_sent = false;
                        std::unique_lock<std::mutex> lk(state.cv_mutex);
                        while (!state.query_finished) {
                            bool client_gone = !sink.is_writable();
                            if (!abort_sent &&
                                (client_gone || state.abort_requested.load(std::memory_order_acquire))) {
                                GenieDialog_signal(ctx.dialog, GENIE_DIALOG_ACTION_ABORT);
                                abort_sent = true;
                            }
                            state.cv.wait_for(lk, std::chrono::milliseconds(20));
                        }
                    });

                    Genie_Status_t q_st = GenieDialog_query(
                        ctx.dialog,
                        prompt.c_str(),
                        GENIE_DIALOG_SENTENCE_COMPLETE,
                        genie_query_callback,
                        &state);

                    {
                        std::lock_guard<std::mutex> lk(state.cv_mutex);
                        state.query_finished = true;
                    }
                    state.cv.notify_all();
                    watcher.join();

                    if (!state.stop_hit && sink.is_writable()) {
                        if (!state.utf8_carry.empty()) {
                            state.pending_sse += state.utf8_carry;
                            state.utf8_carry.clear();
                        }
                        if (!state.pending_sse.empty()) {
                            strip_stop_sequences(state.pending_sse, state.stops);
                            if (!state.pending_sse.empty()) {
                                state.full_text += state.pending_sse;
                                emit_sse_delta_text(state, state.pending_sse);
                            }
                            state.pending_sse.clear();
                        }
                    }

                    uint32_t occ_post_query = get_kv_occupancy(ctx.dialog);
                    if (q_st != GENIE_STATUS_SUCCESS && q_st != GENIE_STATUS_WARNING_ABORTED) {
                        std::cerr << "[Query/SSE] Errore status=" << q_st
                                  << " kv_occ=" << occ_post_query
                                  << " prompt_tok=" << prompt_tokens
                                  << " max_gen=" << effective_max_tokens << std::endl;
                    }

                    strip_stop_sequences(state.full_text, state.stops);
                    uint32_t completion_tokens = count_tokens(ctx.tokenizer, state.full_text);
                    if (completion_tokens == 0) {
                        completion_tokens = state.chunk_count.load();
                    }
                    if (completion_tokens >= effective_max_tokens && !state.stop_hit) {
                        state.finish_reason = "length";
                    }

                    ensure_dialog_reset(ctx, "post-sse");

                    std::cout << "[KV/SSE] occ_post_query=" << occ_post_query
                              << " completion_tok=" << completion_tokens
                              << " occ_post_reset=" << get_kv_occupancy(ctx.dialog) << std::endl;

                    if (!sink.is_writable()) {
                        return false;
                    }

                    json end_chunk = {
                        {"id", chat_id},
                        {"object", "chat.completion.chunk"},
                        {"created", created_ts},
                        {"model", ctx.model_id},
                        {"choices", json::array({
                            {
                                {"index", 0},
                                {"delta", json::object()},
                                {"finish_reason", state.finish_reason}
                            }
                        })}
                    };
                    emit_sse_chunk(sink, end_chunk);

                    if (include_usage) {
                        json usage_chunk = {
                            {"id", chat_id},
                            {"object", "chat.completion.chunk"},
                            {"created", created_ts},
                            {"model", ctx.model_id},
                            {"choices", json::array()},
                            {"usage", {
                                {"prompt_tokens", prompt_tokens},
                                {"completion_tokens", completion_tokens},
                                {"total_tokens", prompt_tokens + completion_tokens}
                            }}
                        };
                        emit_sse_chunk(sink, usage_chunk);
                    }

                    const char done_msg[] = "data: [DONE]\n\n";
                    sink.write(done_msg, sizeof(done_msg) - 1);
                    sink.done();
                    return true;
                });
            return;
        }

        QueryStreamState state;
        state.sink = nullptr;
        state.stops = stops;
        state.chat_id = chat_id;
        state.model_id = ctx.model_id;
        state.created_ts = created_ts;
        state.max_tokens = effective_max_tokens;

        uint32_t completion_tokens = 0;
        uint32_t occ_post_query = 0;
        Genie_Status_t q_st = GENIE_STATUS_SUCCESS;

        {
            std::lock_guard<std::mutex> lock(ctx.npu_mutex);

            prepare_dialog(ctx, temp, top_p, top_k, seed, stops, effective_max_tokens);

            std::thread watcher([&]() {
                bool abort_sent = false;
                std::unique_lock<std::mutex> lk(state.cv_mutex);
                while (!state.query_finished) {
                    if (!abort_sent && state.abort_requested.load(std::memory_order_acquire)) {
                        GenieDialog_signal(ctx.dialog, GENIE_DIALOG_ACTION_ABORT);
                        abort_sent = true;
                    }
                    state.cv.wait_for(lk, std::chrono::milliseconds(20));
                }
            });

            q_st = GenieDialog_query(
                ctx.dialog,
                prompt.c_str(),
                GENIE_DIALOG_SENTENCE_COMPLETE,
                genie_query_callback,
                &state);

            {
                std::lock_guard<std::mutex> lk(state.cv_mutex);
                state.query_finished = true;
            }
            state.cv.notify_all();
            watcher.join();

            occ_post_query = get_kv_occupancy(ctx.dialog);
            strip_stop_sequences(state.full_text, state.stops);
            completion_tokens = count_tokens(ctx.tokenizer, state.full_text);
            if (completion_tokens == 0) {
                completion_tokens = state.chunk_count.load();
            }
            if (completion_tokens >= effective_max_tokens && !state.stop_hit) {
                state.finish_reason = "length";
            }

            ensure_dialog_reset(ctx, "post-sync");

            std::cout << "[KV/Sync] occ_post_query=" << occ_post_query
                      << " completion_tok=" << completion_tokens
                      << " occ_post_reset=" << get_kv_occupancy(ctx.dialog) << std::endl;
        }

        if (q_st != GENIE_STATUS_SUCCESS && q_st != GENIE_STATUS_WARNING_ABORTED) {
            std::cerr << "[Query/Sync] Errore status=" << q_st
                      << " kv_occ=" << occ_post_query << std::endl;
            res.status = 500;
            res.set_content(
                make_openai_error("Errore inferenza Genie (status=" + std::to_string(q_st) + ").",
                                  "server_error", "genie_inference_error")
                    .dump(),
                "application/json");
            return;
        }

        json response_json = {
            {"id", chat_id},
            {"object", "chat.completion"},
            {"created", created_ts},
            {"model", ctx.model_id},
            {"choices", json::array({
                {
                    {"index", 0},
                    {"message", {
                        {"role", "assistant"},
                        {"content", state.full_text}
                    }},
                    {"finish_reason", state.finish_reason}
                }
            })},
            {"usage", {
                {"prompt_tokens", prompt_tokens},
                {"completion_tokens", completion_tokens},
                {"total_tokens", prompt_tokens + completion_tokens}
            }}
        };

        res.set_content(response_json.dump(-1, ' ', false, json::error_handler_t::replace), "application/json");
    });

    std::cout << "[HTTP] Server OpenAI NPU in ascolto su http://0.0.0.0:" << port << std::endl;
    if (!svr.listen("0.0.0.0", port)) {
        std::cerr << "[HTTP] Errore bind sulla porta " << port << std::endl;
        GenieDialog_free(ctx.dialog);
        if (ctx.logger) GenieLog_free(ctx.logger);
        return 1;
    }

    std::cout << "[Shutdown] Rilascio risorse NPU..." << std::endl;
    GenieDialog_free(ctx.dialog);
    if (ctx.logger) GenieLog_free(ctx.logger);
    return 0;
}
```

### 6.4 Persistenza su Tablet, Gestione Power & Configurazione Client IDE
* **Script in `/data/local/tmp/npu_llm/`:**
  * `start_server.sh`: salva stato originale in `.orig_power_state` (`wifi=2, doze=1`), disabilita Doze (`dumpsys deviceidle disable`), imposta `wifi_sleep_policy = 2`, avvia `npu-openai-server` con `setsid </dev/null >server.log 2>&1` e salva PID in `server.pid`.
  * `stop_server.sh`: invia `SIGTERM` (attesa fino a 10s per `GenieDialog_free`, fallback `SIGKILL`), ripristina `Doze` e `wifi_sleep_policy` da `.orig_power_state` (o `settings delete` se `null`) e rimuove `.orig_power_state`.
  * `status_server.sh`: verifica processo, `Doze`, `wifi_sleep_policy` e ultime 10 righe di `server.log`.
* **Configurazione Client IDE (VS Code / Continue / Cline / Cursor / Alpaca):**
  * **Base URL:** `http://192.168.10.166:8080/v1` *(consigliato DHCP reservation / IP statico sul router)*
  * **Model ID:** `qwen3-4b-instruct-2507-npu`
  * **API Key:** stringa fittizia (es. `npu-local`)
  * **Context Length:** `4096`

---

## 7. Scartati / Da Evitare (Decisioni & Bug Risolti)

1. **Inferenza CPU/GPU (`llama.cpp`, Termux), app APK Gradle (`untrusted_app`), QAIRT OpenAI Service precompilato (`aarch64-oe-linux`):** scartati per vincolo NPU-only, SELinux `/dev/fastrpc-cdsp` e incompatibilità ABI con Android.
2. **Container Distrobox per la fase C++/NDK:** scartato; compilazione e `adb` girano nativamente su Fedora 44.
3. **Nome API errato `GenieDialogSampler_applyConfig`:** inesistente nell'header; usare **`GenieSampler_applyConfig`** (`GenieSampler.h:189`).
4. **Cattura `[&]` di variabili locali di `svr.Post` dentro `res.set_chunked_content_provider` (Bug #1 risolto):** causava dangling reference / `SIGSEGV` immediato in `stream: true` (`curl: (18)` / `incomplete chunked read`). Usare `prepare_dialog` come funzione libera e catturare i parametri per valore.
5. **`nlohmann::json::dump()` senza gestione UTF-8 su chunk SSE (Bug #1b risolto):** evitare `dump()` nudo sui token BPE che possono spezzare caratteri multi-byte (`✅`, accenti); mantenere `utf8_carry` + `json::error_handler_t::replace`.
6. **Affidarsi a `GenieDialog_reset` senza `"longcontext"` in `genie_config.json` su QAIRT `2.50.0.260828` (Bug #2 risolto):**
   * *Causa esatta nei sorgenti `libGenie.so` (non ri-indagare da zero):* `engine.cpp:663-671` crea sempre `InferenceScheduler` (`max_logit_ar = 128 > 1`); `NspEngine::reset()` (`qnn-htp.cpp:1059`) chiama `updateKV(0)`, che a `qnn-htp.cpp:395` fa `return true` immediato come no-op quando `getKVNPast() == getKVNValidKV()`. Al turno dopo, `nsp-model.cpp:7586` chiama `setActiveVariant(128, 512)` (`cache_budget = 512 - 128 = 384`) **23 righe prima** di `dispatchUpdate(0)` (`nsp-model.cpp:7609`), causando `KV$ exceeded budget, but longcontext is not enabled for CacheGroup past_` / `batch dispatch failed` dopo ogni turno > 384 token.
   * *Fix confermato:* mantenere `"longcontext"` (`sliding-window`) in `genie_config.json` (con cui Alpaca sostiene conversazioni continue senza errori).
7. **Conteggio token basato solo su `chunk_count` senza `GenieDialog_setMaxNumTokens`, o `return true` dal provider `cpp-httplib` quando `!sink.is_writable()`:** evitare entrambi; usare sempre `GenieDialog_setMaxNumTokens` e ritornare `false` su disconnessione client.
8. **`safe_limit = 4032` con `ar128`:** `kvmanager.hpp:123` calcola `cache_budget = 4096 - 128 = 3968`; evitare `safe_limit > 3968` (da portare a `3936`, vedi checklist).

---

## 8. Checklist di Avanzamento & Prossimi Passi Esatti

### Completato
- [x] **Modulo 0:** Architettura NPU-only, analisi hardware `SM8650 / Hexagon V75`.
- [x] **Modulo 1:** Scelta `Qwen3-4B-Instruct-2507` (`W4A16`), fix `tmpfs`, 40 `CompileJob` + 4 `LinkJob`, download 4 `.bin` (3.02 GB) + `tokenizer.json`.
- [x] **Modulo 2:** Setup QAIRT `2.50.0.260828`, `htp_backend_ext_config.json`, `genie_config.json`, deploy `/data/local/tmp/npu_llm/`, benchmark reali `genie-t2t-run` (`356.51 tok/s` prefill, `75.75 ms` TTFT, `18.27 tok/s` decode).
- [x] **Modulo 3.1:** Android NDK r30 LTS su Fedora 44, `cpp-httplib` + `nlohmann/json`, verifica ELF `libGenie.so` (`-static-libstdc++`), smoke test `Genie C API Version: 1.20.0`.
- [x] **Modulo 3.2:** Server `npu-openai-server.cpp` compilato e validato in LAN (`stream: false` e `stream: true`), sliding-window messaggi, `GenieDialog_setMaxNumTokens`, diagnostica KV occupancy, greedy `temp=0`, ChatML tools.
- [x] **Modulo 3.2b:** Risolto crash `SIGSEGV` in `stream: true` (`prepare_dialog` libera + UTF-8 carry).
- [x] **Modulo 3.2c:** Diagnosticato bug `qnn-htp.cpp:395` / `nsp-model.cpp:7586` in `libGenie.so` e risolto con `"longcontext": {"type": "sliding-window"}` in `genie_config.json` (chat multi-turno lunga validata con successo su Alpaca).
- [x] **Modulo 3.3 (parziale):** Script `start_server.sh`, `stop_server.sh`, `status_server.sh` con anti-Doze reversibile (`init 3875 ms`, `GET /health` e `GET /v1/models` OK).

### Prossimi Passi Esatti (Da Eseguire Subito)
- [ ] **1. Risolvere Bug #3 (Blocco post-Stop in streaming):** Quando si preme **Stop** su Alpaca durante `stream: true`, le richieste successive non ricevono più risposta e richiedono il riavvio del server.
  - **Azione immediata A — Raccogliere log dal tablet:** riprodurre lo Stop durante lo streaming su Alpaca + inviare una seconda richiesta e incollare `tail -n 50 /data/local/tmp/npu_llm/server.log` (per verificare se resta appeso `npu_mutex` dentro `GenieDialog_query` o se la seconda query fallisce in `Genie`).
  - **Azione immediata B — Ispezionare `GENIE_DIALOG_ACTION_ABORT` nei sorgenti QAIRT `2.50.0.260828` su Fedora:**
    ```bash
    export QAIRT_SDK="/home/antoniopassaro/Scaricati/qnn_workspace/qairt/2.50.0.260828"
    GENIE_SRC="$QAIRT_SDK/examples/Genie/Genie/src"

    grep -rn -C 12 "ACTION_ABORT\|signalAction\|m_abort\|abortQuery\|Dialog::abort" \
      "$GENIE_SRC/GenieDialog.cpp" \
      "$GENIE_SRC/Dialog.cpp" \
      "$GENIE_SRC/qualla/dialog.cpp" \
      "$GENIE_SRC/qualla/dialogs/basic.cpp" | head -n 95
    ```
- [ ] **2. Allineare `safe_limit` al `cache_budget` reale (`3968`):** aggiornare in `npu-openai-server.cpp` la riga `safe_limit` da `ctx.context_size - 64` (`4032`) a `ctx.context_size - 160` (`3936`) e ricompilare/deployare insieme al fix del Bug #3.
- [ ] **3. Completare Modulo 3.3 (Test Persistenza & IDE):**
  - Test `GET /health` con **cavo USB scollegato e schermo spento** dopo 1–2 minuti.
  - Test end-to-end da **VS Code (Continue / Cline / Cursor)** con contesti codice e pulsante Stop.
  - Verifica ciclo completo `stop_server.sh` (ripristino `Doze=1` e `wifi_sleep_policy` originali).
- [ ] **4. Modulo 4 (Estensioni Opzionali post-stabilità):**
  - Parsing strutturato `<tool_call>...</tool_call>` in risposta OpenAI nativa `tool_calls` per Cline/agenti.
  - Valutazione riuso prefisso KV cache tramite `GENIE_DIALOG_SENTENCE_REWIND` (solo se compatibile senza ricadere nel bug di `updateKV`).