# Piano & Documentazione Tecnica (`plane.md`): OnePlus Pad 2 come Server OpenAI NPU-Only (Snapdragon 8 Gen 3)

> **Single Source of Truth — Stato Sessione:** Moduli 0, 1 e 2 completati; Modulo 3 operativo in LAN (streaming SSE/JSON, chat multi-turno lunga con workaround `longcontext`, `safe_limit = 3936`, supporto completo `tools`/`tool_choice` & `tool_calls` sync/SSE, suite API 1–6 verde, persistenza anti-Doze reversibile). Restano le verifiche finali di chiusura Modulo 3.3 (USB scollegato + schermo spento, test IDE VS Code, `stop_server.sh`).

---

## 0. Obiettivo Finale & Vincoli Architetturali

* **Obiettivo:** Trasformare il **OnePlus Pad 2** in un server locale in rete Wi-Fi (LAN) compatibile con le API **OpenAI** (`GET /health`, `GET /v1/models`, `POST /v1/chat/completions` con `stream: true/false`, `tools` / `tool_choice` / `tool_calls`, `OPTIONS` CORS), utilizzabile da assistenti di programmazione (**VS Code / Continue / Cursor / Cline**), client desktop (**Alpaca**) o agenti IA generici.
* **Hardware Target:** SoC Qualcomm **Snapdragon 8 Gen 3 (`SM8650`)**, **16 GB RAM LPDDR5X**, NPU **Hexagon Tensor Processor (HTP) Architettura V75** (`soc_model: 57`, `dsp_arch: "v75"`).
* **Modello Scelto:** `Qwen3-4B-Instruct-2507` (Quantizzazione `W4A16`, ~3.02 GB, 4 shard `.bin`, contesto `4096`).
* **Vincolo Rigido — NPU-ONLY:** L'inferenza deve girare esclusivamente sulla **NPU Hexagon V75** tramite stack nativo Qualcomm (**QAIRT: QNN HTP + Genie SDK**). È vietata l'esecuzione su CPU/GPU via Termux o `llama.cpp`, ed è esclusa al momento la creazione di app/APK Gradle Android (per evitare restrizioni SELinux `untrusted_app` su `/dev/fastrpc-cdsp` e kill in background).
* **Ambiente Host di Build & Workspace:**
  * **Moduli 1 & 2 (Python / AI Hub / Tool Host x86_64):** Container Distrobox (Ubuntu 24.04 x86_64) con cartella `~/Scaricati` condivisa dall'host.
  * **Modulo 3 (Cross-compilazione C++ & Deploy `adb`):** Eseguito **nativamente su host Fedora 44** dentro `/home/antoniopassaro/Scaricati/qnn_workspace/` utilizzando **QAIRT SDK `2.50.0.260828`** (Genie C API `1.20.0`) e **Android NDK r30 LTS** (`aarch64-linux-android28-clang++`).
* **Percorsi & Riferimenti Canonici del Progetto:**
  * Sorgente server C++: [`src/npu-openai-server.cpp`](../src/npu-openai-server.cpp) (dipendenze header-only in [`third_party/`](../third_party/))
  * Binario cross-compilato: [`build/npu-openai-server`](../build/npu-openai-server)
  * Configurazioni canoniche Genie/HTP: [`configs/genie_config.json`](../configs/genie_config.json) e [`configs/htp_backend_ext_config.json`](../configs/htp_backend_ext_config.json)
  * Profili/guide client IDE: [`configs/clients/`](../configs/clients/)
  * Automazione build/deploy/test: [`Makefile`](../Makefile), [`scripts/build.sh`](../scripts/build.sh), [`scripts/deploy.sh`](../scripts/deploy.sh), [`scripts/build_deploy.sh`](../scripts/build_deploy.sh), [`scripts/test_api.sh`](../scripts/test_api.sh)
  * Script demone sul tablet: [`scripts/device/`](../scripts/device/) (`start_server.sh`, `stop_server.sh`, `status_server.sh`)
  * Suite & fixture di test: [`tests/`](../tests/)
  * Regole agenti & checkpoint: [`AGENTS.md`](../AGENTS.md), [`.agents/`](../.agents/), [`checkpoints_ai_agent/`](../checkpoints_ai_agent/)
  * Runtime SDK & bundle locale (non committati): `qairt/2.50.0.260828`, `ndk/` (estratto evitando `/tmp` su `tmpfs`), `genie_bundle_qwen3/`
  * Directory deploy sul OnePlus Pad 2: `/data/local/tmp/npu_llm/`
  * Endpoint LAN: definito da `PAD_IP:PAD_PORT` in [`scripts/env.sh`](../scripts/env.sh) (attualmente `192.168.10.167:8080`; consigliata DHCP reservation sul router)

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
| **Configurazione** | Flag CLI + header GGUF | [`configs/genie_config.json`](../configs/genie_config.json) + [`configs/htp_backend_ext_config.json`](../configs/htp_backend_ext_config.json) |
| **Analogia C/C++** | Interprete / JIT | Cross-compilazione `gcc -c -march=hexagon-v75` + linker `ld` |

---

## 2. Architettura Completa End-to-End (Dal Client LAN al Silicio)

```text
[ CLIENT IN LAN: PC / VS Code / Continue / Cursor / Cline / Alpaca ]
        |
        |  HTTP/1.1 JSON + SSE (Server-Sent Events)  [MODULO 3 - ATTIVO IN LAN]
        |  GET /health | GET /v1/models | POST /v1/chat/completions (tools, SSE)
        v
+-------------------------------------------------------------------------+
| ONEPLUS PAD 2 - ARM64 Kryo CPU (Android User-Space / setsid daemon)     |
|                                                                         |
|  [ 1. Server HTTP & OpenAI Adapter (src/npu-openai-server.cpp) ]        |
|      • Coda di inferenza single-slot (std::mutex npu_mutex)             |
|      • ChatML Qwen3 (<|im_start|>...<|im_end|> + # Tools)               |
|      • tools & tool_choice (auto/none/required/named) + <tool_response> |
|      • Parser <tool_call> sync + state-machine SSE delta.tool_calls     |
|      • Sliding-window (priorità ai tools) + safe_limit = 3936 (ar128)   |
|      • GenieTokenizer_encode + GenieDialog_setMaxNumTokens              |
|      • Buffer UTF-8 chunk parziali + filtro stop-sequence SSE           |
|      • Diagnostica KV reale (GENIE_DIALOG_PARAM_CONTEXT_OCCUPANCY)      |
|      • Gestione persistente & Anti-Doze reversibile (scripts/device/)   |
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
* **SSE (Server-Sent Events):** Protocollo HTTP (`Content-Type: text/event-stream`) usato dalle API OpenAI per inviare i token o i delta `tool_calls` in tempo reale al client.

---

## 4. Modulo 1 `[COMPLETATO]` — Scelta, Compilazione e Linking del Modello

### 4.1 Scelta del Modello e Dimensionamento
* **`Qwen3-4B-Instruct-2507` (`DEFAULT_W4A16`)**: ~3.02 GB totali. Pre-quantizzato da Qualcomm (nessuna calibrazione AIMET locale necessaria), ottimizzato per codice/JSON/agenti senza blocchi `<think>` superflui.
* **Token speciali verificati (`genie_bundle_qwen3/tokenizer_config.json` & `tokenizer.json`):**
  * `<|endoftext|>`: `151643` (`bos-token` in Genie / `pad_token`)
  * `<|im_start|>`: `151644`
  * `<|im_end|>`: `151645` (`eos-token`)
  * `<tool_call>`: `151657`, `</tool_call>`: `151658`
  * `<tool_response>`: `151665`, `</tool_response>`: `151666`
  * `<think>`: `151667`, `</think>`: `151668`

### 4.2 Fix Ambiente Distrobox (Ubuntu 24.04 — Usato per Modulo 1)
Per evitare esaurimento spazio su `/tmp` (`tmpfs`), tutte le variabili `TMPDIR`, `TEMP`, `TMP`, `HF_HOME`, `XDG_CACHE_HOME` e `TORCH_HOME` vanno indirizzate su filesystem reale (`ext4`/`btrfs`).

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
[ OUTPUT FINALE MODULO 1: genie_bundle_qwen3/ ]
  ├── qwen3_4b_instruct_2507_part1_of_4.bin  ( 743 MB ) -> Embedding + primi layer
  ├── qwen3_4b_instruct_2507_part2_of_4.bin  ( 632 MB ) -> Layer intermedi
  ├── qwen3_4b_instruct_2507_part3_of_4.bin  ( 632 MB ) -> Layer intermedi
  ├── qwen3_4b_instruct_2507_part4_of_4.bin  (1011 MB ) -> Ultimi layer + LM Head (151.936 token)
  └── tokenizer.json                         (  ~11 MB )
```

---

## 5. Modulo 2 `[COMPLETATO]` — Runtime Nativo Android, Configurazioni Canoniche & Benchmark

### 5.1 Configurazioni Hardware & Genie Canoniche
Le uniche fonti canoniche delle configurazioni sono nel repository:
* [`configs/htp_backend_ext_config.json`](../configs/htp_backend_ext_config.json): target `soc_model: 57`, `dsp_arch: "v75"`, `perf_profile: "burst"`, `rpc_control_latency: 100`.
* [`configs/genie_config.json`](../configs/genie_config.json): contesto `4096` (`n-vocab: 151936`, `bos-token: 151643`, `eos-token: 151645`), `QnnHtp` (`use-mmap: true`, `kv-dim: 128`, `rope-theta: 5000000`) e blocco `dialog.engine.longcontext` (`"type": "sliding-window"`, `"window-size": 4096`) necessario per aggirare il bug di reset KV in QAIRT `2.50.0.260828` (vedi Sezione 7).

### 5.2 Deploy su Tablet (`/data/local/tmp/npu_llm/`) & Benchmark (`profile.json`)
File su tablet: librerie runtime QAIRT (`libGenie.so`, `libQnnHtp.so`, `libQnnSystem.so`, `libQnnHtpNetRunExtensions.so`, `libQnnHtpV75Stub.so`, `libQnnHtpV75CalculatorStub.so`, `libQnnHtpV75Skel.so`, `libCalculator_skel.so`), utility (`qnn-platform-validator`, `genie-t2t-run`), binario `npu-openai-server`, script `start_server.sh` / `stop_server.sh` / `status_server.sh`, 4 `.bin`, `tokenizer.json`, `genie_config.json`, `htp_backend_ext_config.json`.

| Metrica (`profile.json` / Server Log) | Valore Misurato | Note |
| :--- | :--- | :--- |
| `GenieDialog_create` (`init-time`) | **5.20 s** (`genie-t2t-run`) / **3875 ms** (`npu-openai-server`) | Una tantum all'avvio |
| `prompt-processing-rate` (Prefill) | **356.51 tok/s** | Unità HMX (`prompt_ar128`) |
| `time-to-first-token` (TTFT) | **75.75 ms** | — |
| `token-generation-rate` (Decode) | **18.27 tok/s** | `token_ar1` su LPDDR5X |
| Buffer DMA-BUF allocati | **343.933.440 byte (~328 MB)** su 8 buffer | Oltre ai 3.02 GB `mmap` |
| `GenieDialog_free` | **0.31 s** | Rilascio pulito cDSP |

---

## 6. Modulo 3 `[OPERATIVO IN LAN]` — Server HTTP OpenAI, Toolchain, Architettura Codice & Script

### 6.1 Toolchain, Build & Suite di Verifica
* **OS Host:** Fedora 44 nativo.
* **QAIRT SDK:** `2.50.0.260828` (Genie C API `1.20.0`, verificata con [`tests/smoke/test_genie_link.cpp`](../tests/smoke/test_genie_link.cpp) su tablet).
* **Analisi `readelf -d libGenie.so`:** Linka solo `libc.so`, `libm.so`, `libdl.so`, `liblog.so` (niente `libc++_shared.so`). Compilazione con `aarch64-linux-android28-clang++ -std=c++17 -O2 -Wall -Wextra -static-libstdc++`.
* **Workflow automatizzato (sostituisce i comandi manuali):**
  * Setup & verifiche ambiente/device: [`scripts/setup_env.sh`](../scripts/setup_env.sh), [`scripts/check_deploy.sh`](../scripts/check_deploy.sh)
  * Compilazione + push + restart su tablet: [`scripts/build_deploy.sh`](../scripts/build_deploy.sh) (`./scripts/build_deploy.sh -y --restart`), oppure [`Makefile`](../Makefile), [`scripts/build.sh`](../scripts/build.sh), [`scripts/deploy.sh`](../scripts/deploy.sh)
  * Suite API & regressione (sezioni 1–6): [`scripts/test_api.sh`](../scripts/test_api.sh) (`./scripts/test_api.sh`)

### 6.2 Firme Verificate dell'SDK QAIRT `2.50.0.260828`
* `GenieDialog_QueryCallback_t`: `void (*)(const char* response, const GenieDialog_SentenceCode_t sentenceCode, const void* userData)` (`GENIE_DIALOG_SENTENCE_ABORT = 4`).
* `GenieDialog_setStopSequence`: accetta JSON `{"stop-sequence": [...]}` (`Dialog.cpp`).
* `GenieDialog_setMaxNumTokens`: imposta `m_tokenLimit` (`Dialog.cpp:4009`, limite massimo token generati).
* `GenieDialog_getValue(dialog, GENIE_DIALOG_PARAM_CONTEXT_OCCUPANCY, nullptr, &dt, &val)` → `GENIE_DATATYPE_UINT_32`, `val.uint32Value` (`GenieDialog.cpp:708-712`).
* `GenieSamplerConfig_createFromJson` + `GenieSampler_applyConfig` (`GenieSampler.h:189`) + `GenieSamplerConfig_free`: chiavi valide in `Sampler.cpp:204` (`seed`, `top-p`, `top-k`, `temp`, `type`, `callback-name`, `penalize-last-n`, `repetition-penalty`, `presence-penalty`, `frequency-penalty`).
* `GenieTokenizer_encode`: richiede `Genie_AllocCallback_t` e liberazione con `std::free(const_cast<int32_t*>(token_ids))`.

### 6.3 Architettura del Sorgente Server: [`src/npu-openai-server.cpp`](../src/npu-openai-server.cpp)
Per evitare duplicazioni nel piano, l'implementazione completa risiede in [`src/npu-openai-server.cpp`](../src/npu-openai-server.cpp) ed è organizzata in quattro moduli logici:

1. **Endpoint HTTP & CORS (`cpp-httplib`):**
   * Espone `GET /health` (con `kv_occupancy`), `GET /v1/models`, `OPTIONS .*` CORS e `POST /v1/chat/completions` (`stream: true/false`, `stream_options.include_usage`).
   * Serializza l'accesso al runtime NPU tramite `ctx.npu_mutex`.
2. **Prompt Builder Qwen3 & `tool_calls`:**
   * `build_qwen3_tools_block` + `build_chatml_prompt_from_messages` allineati al template Jinja in `genie_bundle_qwen3/tokenizer_config.json` (`# Tools`, `<tools>...</tools>`, `<tool_call>`, raggruppamento dei messaggi `role: "tool"` consecutivi in un singolo turno `<|im_start|>user` con `<tool_response>` multipli).
   * Supporta `tool_choice` (`"auto"`, `"none"`, `"required"`, oppure oggetto `function.name` con filtro sul tool richiesto).
   * `extract_tool_calls_from_text` (sync) e `process_sse_buffer` (state-machine SSE `delta.tool_calls`): emettono `id: call_<hex>`, `arguments` serializzato come stringa JSON e `finish_reason: "tool_calls"`, gestendo anche l'eventuale omissione di `</tool_call>` da parte di `Qwen3-4B` W4A16 nelle chiamate parallele e facendo fallback sicuro su `content` se il JSON è troncato o malformato.
3. **Budget Contesto & Sliding-Window (`safe_limit = 3936`):**
   * `safe_limit = ctx.context_size - 160` (`3936`, sotto il `cache_budget = 3968` di `ar128`).
   * Conteggio reale tramite `GenieTokenizer_encode`; lo sliding-window scarta prima i vecchi turni di conversazione (evitando `role: "tool"` orfani in testa) preservando i `tools`, e rimuove i `tools` solo come ultima risorsa in modalità `"auto"` oltre `safe_limit - 16`.
4. **Streaming SSE & Gestione KV/Abort:**
   * `prepare_dialog` è una funzione libera; `set_chunked_content_provider` cattura solo `&ctx` e parametri per valore (nessun riferimento allo stack di `svr.Post`).
   * `trailing_incomplete_utf8_len` (`utf8_carry`) + `json::error_handler_t::replace`, filtro prefissi per `stops` + `<tool_call>`, watcher `GENIE_DIALOG_ACTION_ABORT` su disconnessione client (`!sink.is_writable()` → `return false`) ed `ensure_dialog_reset` pre/post inferenza.

### 6.4 Persistenza su Tablet, Gestione Power & Configurazione Client IDE
* **Script device ([`scripts/device/`](../scripts/device/)):**
  * [`start_server.sh`](../scripts/device/start_server.sh): salva stato originale in `.orig_power_state`, disabilita Doze (`dumpsys deviceidle disable`), imposta `wifi_sleep_policy = 2`, avvia `npu-openai-server` con `setsid </dev/null >server.log 2>&1` e salva il PID in `server.pid`.
  * [`stop_server.sh`](../scripts/device/stop_server.sh): invia `SIGTERM` (attesa fino a 10s per `GenieDialog_free`, fallback `SIGKILL`), ripristina `Doze` e `wifi_sleep_policy` da `.orig_power_state` e rimuove il file di stato.
  * [`status_server.sh`](../scripts/device/status_server.sh): verifica processo, `Doze`, `wifi_sleep_policy` e ultime righe di `server.log`.
* **Configurazione Client IDE ([`configs/clients/`](../configs/clients/)):**
  * **Base URL:** `http://<PAD_IP>:8080/v1` (es. `http://192.168.10.167:8080/v1`, definito in [`scripts/env.sh`](../scripts/env.sh))
  * **Model ID:** `qwen3-4b-instruct-2507-npu` | **API Key:** stringa arbitraria (es. `npu-local`) | **Context Length:** `4096`

---

## 7. Scartati / Da Evitare (Decisioni & Bug Risolti)

1. **Inferenza CPU/GPU (`llama.cpp`, Termux), app APK Gradle (`untrusted_app`), QAIRT OpenAI Service precompilato (`aarch64-oe-linux`):** scartati per vincolo NPU-only, SELinux `/dev/fastrpc-cdsp` e incompatibilità ABI con Android.
2. **Container Distrobox per la fase C++/NDK:** scartato; compilazione e `adb` girano nativamente su Fedora 44.
3. **Nome API errato `GenieDialogSampler_applyConfig`:** inesistente nell'header; usare **`GenieSampler_applyConfig`** (`GenieSampler.h:189`).
4. **Cattura `[&]` di variabili locali di `svr.Post` dentro `res.set_chunked_content_provider` (Bug #1 risolto):** causava dangling reference / `SIGSEGV` immediato in `stream: true`. Usare `prepare_dialog` come funzione libera e catturare i parametri per valore.
5. **`nlohmann::json::dump()` senza gestione UTF-8 su chunk SSE (Bug #1b risolto):** evitare `dump()` nudo sui token BPE multi-byte; mantenere `utf8_carry` + `json::error_handler_t::replace`.
6. **Affidarsi a `GenieDialog_reset` senza `"longcontext"` in `genie_config.json` su QAIRT `2.50.0.260828` (Bug #2 risolto):**
   * *Causa esatta nei sorgenti `libGenie.so`:* `engine.cpp:663-671` crea `InferenceScheduler` (`max_logit_ar = 128 > 1`); `NspEngine::reset()` (`qnn-htp.cpp:1059`) chiama `updateKV(0)`, che a `qnn-htp.cpp:395` fa `return true` no-op quando `getKVNPast() == getKVNValidKV()`. Al turno dopo, `nsp-model.cpp:7586` chiama `setActiveVariant(128, 512)` (`cache_budget = 384`) **23 righe prima** di `dispatchUpdate(0)` (`nsp-model.cpp:7609`), causando `KV$ exceeded budget` dopo turni > 384 token.
   * *Fix confermato:* mantenere `"longcontext"` (`sliding-window`) in [`configs/genie_config.json`](../configs/genie_config.json).
7. **Conteggio token basato solo su `chunk_count` senza `GenieDialog_setMaxNumTokens`, o `return true` dal provider `cpp-httplib` quando `!sink.is_writable()`:** evitare entrambi; usare sempre `GenieDialog_setMaxNumTokens` e ritornare `false` su disconnessione client (Bug #3 risolto).
8. **`safe_limit = 4032` con `ar128` (risolto):** `kvmanager.hpp:123` calcola `cache_budget = 4096 - 128 = 3968`; aggiornato in [`src/npu-openai-server.cpp`](../src/npu-openai-server.cpp) a `ctx.context_size - 160` (`3936`).
9. **Assumere `</tool_call>` sempre presente nelle chiamate parallele di `Qwen3-4B W4A16`:** osservato in test reali che il modello quantizzato talvolta emette `<tool_call>\n{...}\n<tool_call>\n{...}` senza `</tool_call>` intermedio o finale; il parser in [`src/npu-openai-server.cpp`](../src/npu-openai-server.cpp) gestisce entrambi i casi con validazione JSON rigorosa e fallback sicuro su `content`.

---

## 8. Checklist di Avanzamento & Prossimi Passi Esatti

### Completato
- [x] **Modulo 0:** Architettura NPU-only, analisi hardware `SM8650 / Hexagon V75`.
- [x] **Modulo 1:** Scelta `Qwen3-4B-Instruct-2507` (`W4A16`), fix `tmpfs`, 40 `CompileJob` + 4 `LinkJob`, download 4 `.bin` (3.02 GB) + `tokenizer.json`.
- [x] **Modulo 2:** Setup QAIRT `2.50.0.260828`, `htp_backend_ext_config.json`, `genie_config.json`, deploy `/data/local/tmp/npu_llm/`, benchmark reali `genie-t2t-run` (`356.51 tok/s` prefill, `75.75 ms` TTFT, `18.27 tok/s` decode).
- [x] **Modulo 3.1:** Android NDK r30 LTS su Fedora 44, `cpp-httplib` + `nlohmann/json`, verifica ELF `libGenie.so` (`-static-libstdc++`), smoke test `Genie C API Version: 1.20.0`.
- [x] **Modulo 3.2:** Server `npu-openai-server.cpp` compilato e validato in LAN (`stream: false` e `stream: true`), sliding-window messaggi, `GenieDialog_setMaxNumTokens`, diagnostica KV occupancy, greedy `temp=0`.
- [x] **Modulo 3.2b–c:** Risolti `SIGSEGV` in `stream: true`, `utf8_carry`, bug reset KV con `"longcontext"` e Stop/Abort SSE (Bug #3).
- [x] **Modulo 3.3 (avanzato) & Tool Calling:**
  - Allineato `safe_limit` a `3936` (`ctx.context_size - 160`).
  - Implementato supporto completo `tools`, `tool_choice` (`auto`/`none`/`required`/funzione nominativa), chat template Qwen3 nativo e parsing `tool_calls` sync/SSE + round-trip `role: "tool"`.
  - Integrati i test `tool_calls` in [`scripts/test_api.sh`](../scripts/test_api.sh) (sezioni 1–6 tutte verdi in LAN).

### Prossimi Passi Esatti (Chiusura Modulo 3.3 & Modulo 4)
- [ ] **1. Completare verifiche finali Modulo 3.3:**
  - Test `GET /health` e `./scripts/test_api.sh --skip-stop-test` con **cavo USB scollegato e schermo spento** dopo 1–2 minuti (verifica persistenza anti-Doze).
  - Test end-to-end da **VS Code (`Continue` / `Cline` / `Cursor`)** con invocazione tool, contesti codice e pulsante Stop.
  - Verifica ciclo completo `stop_server.sh` (ripristino `Doze=1` e `wifi_sleep_policy` originali).
- [ ] **2. Modulo 4 (Estensioni Opzionali post-stabilità):**
  - Valutazione riuso prefisso KV cache tramite `GENIE_DIALOG_SENTENCE_REWIND` (solo se compatibile senza ricadere nel bug di `updateKV`).