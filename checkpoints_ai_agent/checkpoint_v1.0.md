# Checkpoint di Progetto — Server OpenAI Locale su NPU Hexagon V75 (OnePlus Pad 2)

---

## 1. Obiettivo Generale

Trasformare un **OnePlus Pad 2** in un server locale in LAN compatibile con le API OpenAI (`GET /v1/models`, `POST /v1/chat/completions` con `stream: true/false`, `GET /health`, `OPTIONS` CORS) per l'utilizzo da IDE, estensioni e client AI (**VS Code, Continue, Cursor, Cline, Alpaca, agenti IA**).

Il progetto è articolato in moduli:
- **Moduli 1 e 2 (Completati):** preparazione, quantizzazione, sharding, configurazione NPU e validazione benchmark del modello `Qwen3-4B-Instruct-2507` con stack Qualcomm QAIRT / Genie SDK sul tablet.
- **Modulo 3 (In fase finale di stabilizzazione):** sviluppo, cross-compilazione NDK su host Fedora 44 e deploy di `npu-openai-server.cpp` in `/data/local/tmp/npu_llm/`.
- **Modulo 4 (Successivo):** validazione end-to-end in LAN con client target (Alpaca, Continue, Cursor, Cline) e rifiniture (supporto `tool_calls` lato server, eventuale `GENIE_DIALOG_SENTENCE_REWIND`, avvio persistente).

---

## 2. Regole e Vincoli

### Vincoli Hardware & Runtime
- **Target:** OnePlus Pad 2 con SoC **Qualcomm Snapdragon 8 Gen 3 (`SM8650`)**, 16 GB RAM LPDDR5X, **NPU Hexagon V75** (`soc_model: 57`, `dsp_arch: "v75"`).
- **Vincolo NPU-ONLY (ferreo):** inferenza esclusivamente su NPU Hexagon V75 tramite stack Qualcomm (**QAIRT: QNN HTP + Genie SDK**).
- **Vietato:** inferenza CPU/GPU tramite Termux o `llama.cpp`.
- **Vietato (per ora):** app/APK Gradle Android (per evitare blocchi SELinux `untrusted_app` su `/dev/fastrpc-cdsp` e kill in background).

### Ambiente Host & Toolchain
- **OS Host:** **Fedora 44 nativo** (non più Distrobox).
- **Workspace host:** `/home/antoniopassaro/Scaricati/qnn_workspace/`
- **QAIRT SDK:** `/home/antoniopassaro/Scaricati/qnn_workspace/qairt/2.50.0.260828` (Genie C API `1.20.0`, già validata con `test_genie_link`).
- **Android NDK r30:** estratto da `/home/antoniopassaro/Scaricati/android-ndk-r30-linux.zip` in `/home/antoniopassaro/Scaricati/qnn_workspace/ndk` (evitando `/tmp` su `tmpfs`).
- **Bundle modello su host:** `/home/antoniopassaro/Scaricati/qnn_workspace/genie_bundle_qwen3/`
- **Cartella sorgenti server:** `/home/antoniopassaro/Scaricati/qnn_workspace/npu-openai-server/`
- **Dipendenze header-only:** `third_party/httplib.h` (`cpp-httplib`) e `third_party/json.hpp` (`nlohmann/json`).
- **Compilatore e flag:** `aarch64-linux-android28-clang++ -std=c++17 -O2 -Wall -Wextra -static-libstdc++` (`libGenie.so` linka solo `libc.so`, `libm.so`, `libdl.so`, `liblog.so`, niente `libc++_shared.so`).

### Regole di Collaborazione / Tono
- Lingua: **Italiano**, tono tecnico, diretto e pragmatico.
- Verificare sempre firme C, enum e schemi JSON direttamente sugli header/sorgenti dell'SDK QAIRT `2.50.0.260828` presenti in `$QAIRT_SDK/examples/Genie/Genie/src/` prima di assumere comportamenti della libreria.

---

## 3. Decisioni Prese e Stato Attuale

### A. Modello e Configurazione NPU (Moduli 1 & 2 Completati)
- **Percorso su tablet:** `/data/local/tmp/npu_llm/`
- **Modello:** `Qwen3-4B-Instruct-2507` quantizzato **W4A16** (~3.02 GB), 4 shard `.bin`:
  - `qwen3_4b_instruct_2507_part1_of_4.bin` .. `qwen3_4b_instruct_2507_part4_of_4.bin`
  - 4 shard × 10 shape statiche (`prompt_ar128` e `token_ar1` su bucket `cl512..cl4096`).
- **Parametri contesto & tokenizer:**
  - `size: 4096`, `n-vocab: 151936`, `bos-token: 151643` (`<|endoftext|>`), `eos-token: 151645` (`<|im_end|>`)
  - Special token Qwen3 (`added_tokens.json`): `<|im_start|>=151644`, `<|im_end|>=151645`, `<|endoftext|>=151643`, `<tool_call>=151657`, `</tool_call>=151658`, `<tool_response>=151665`, `</tool_response>=151666`, `<think>=151667`, `</think>=151668`.
- **Backend HTP (`htp_backend_ext_config.json` / `genie_config.json`):**
  - `soc_model: 57`, `dsp_arch: "v75"`, `perf_profile: "burst"`, `rpc_control_latency: 100`
  - `use-mmap: true`, `spill-fill-bufsize: 0`, `mmap-budget: 0`, `poll: true`, `cpu-mask: "0xe0"`, `n-threads: 3`, `kv-dim: 128`, `allow-async-init: false`, `pos-id-dim: 64`, `rope-theta: 5000000`.
- **Benchmark reali (`profile.json`):**
  - `GenieDialog_create`: `5.20 s` (una sola volta all'avvio)
  - Prefill: `356.51 tok/s` | TTFT: `75.75 ms` | Decode: `18.27 tok/s` | `GenieDialog_free`: `0.31 s`

### B. `genie_config.json` Attuale (Fix KV Cache Applicato e Funzionante)
È stato aggiunto il blocco `"longcontext"` (`sliding-window`) dentro `"dialog" -> "engine"` per aggirare un bug di `libGenie.so` (dettagliato in Sezione 4):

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

### C. Firme C Verificate su QAIRT `2.50.0.260828`
- **Dialog & Token/KV:**
  - `GenieDialog_create`, `GenieDialog_free`, `GenieDialog_reset`, `GenieDialog_query(..., GENIE_DIALOG_SENTENCE_COMPLETE, callback, userData)`, `GenieDialog_signal(dialog, GENIE_DIALOG_ACTION_ABORT)`
  - `GenieDialog_setMaxNumTokens(dialog, maxNumTokens)` → imposta `m_tokenLimit` (max token generati)
  - `GenieDialog_setStopSequence(dialog, jsonStr)` → JSON `{"stop-sequence": ["<|im_end|>", "<|endoftext|>", ...]}`
  - `GenieDialog_getValue(dialog, GENIE_DIALOG_PARAM_CONTEXT_OCCUPANCY, nullptr, &dt, &val)` → `GENIE_DATATYPE_UINT_32`, `val.uint32Value`
  - `GenieDialog_QueryCallback_t` ha ritorno `void`; `GENIE_DIALOG_SENTENCE_ABORT = 4`
- **Tokenizer:** `GenieTokenizer_encode` con `Genie_AllocCallback_t` + `std::free(const_cast<int32_t*>(tokenIds))` per evitare memory leak.
- **Sampler:** `GenieSamplerConfig_createFromJson` + `GenieSampler_applyConfig` + `GenieSamplerConfig_free` con JSON:
  `{"sampler": {"version": 1, "seed": seed, "temp": temp, "top-k": top_k, "top-p": top_p}}`.
  Chiavi valide in `Sampler.cpp`: `seed`, `top-p`, `top-k`, `temp`, `type`, `callback-name`, `penalize-last-n`, `repetition-penalty`, `presence-penalty`, `frequency-penalty`.

### D. Stato Attuale di `npu-openai-server.cpp`
Il file `/home/antoniopassaro/Scaricati/qnn_workspace/npu-openai-server/npu-openai-server.cpp` è compilato, deployato sul tablet e **funzionante sia con `stream: false` che con `stream: true` su conversazioni multi-turno lunghe**.
Architettura implementata:
- Modello residente in memoria (`GenieDialog_create` all'avvio), accesso serializzato con `std::mutex npu_mutex`.
- Endpoint `GET /health` (con `kv_occupancy`), `GET /v1/models`, `OPTIONS .*` (CORS), `POST /v1/chat/completions`.
- **Sliding window applicativo sui `messages`:** conserva `system`/`developer` + turni più recenti; se supera il budget rimuove prima `tools` e poi i messaggi più vecchi (lasciando margine di risposta).
- **Chiamata `prepare_dialog(...)`** (funzione libera): verifica `get_kv_occupancy`, chiama `ensure_dialog_reset` se residuo != 0, applica sampler (con `temp <= 0.001` mappato a greedy: `temp=0.01, top-k=1, top-p=1.0`), stop sequences e `GenieDialog_setMaxNumTokens`.
- **Formattazione ChatML Qwen3** per input `assistant.tool_calls` (`<tool_call>`) e `role: "tool"` (`<tool_response>`).
- **Streaming SSE sicuro:**
  - Bufferizzazione UTF-8 per sequenze multi-byte spezzate tra token (`trailing_incomplete_utf8_len` + `utf8_carry`) + `json::error_handler_t::replace`.
  - Bufferizzazione prefissi stop-sequence (`pending_sse` + `matching_stop_prefix_len`) per non emettere `<|im_end|>`/`<|endoftext|>` nei chunk SSE.
  - Thread `watcher` ogni 20 ms che invoca `GenieDialog_signal(ctx.dialog, GENIE_DIALOG_ACTION_ABORT)` se `!sink.is_writable()` o `abort_requested`.
- **Nota pendente su `safe_limit`:** nel codice attuale `safe_limit = ctx.context_size - 64` (`4032`), ma dai calcoli reali in `kvmanager.hpp:123` / `native-kv.cpp:35` (`ctx_size - variant`) con `prompt_ar128` su `cl4096` il `cache_budget` effettivo è `4096 - 128 = 3968`. Va aggiornato a `ctx.context_size - 160` (`3936`) per evitare che `sliding-window` di Genie si attivi a fine contesto.

### E. Comando di Build & Deploy di Riferimento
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

---

## 4. Tentativi Falliti / Cosa Evitare

1. **Non usare nomi API errati o vecchi:**
   - L'API corretta in Genie `1.20.0` è `GenieSampler_applyConfig` (`GenieSampler.h:189`), **non** `GenieDialogSampler_applyConfig`.
2. **Non lasciare `GenieDialog_setMaxNumTokens` disattivato contando solo i `chunk_count` in callback:**
   - Un callback chunk non equivale sempre a 1 token e il thread `watcher` da 20 ms interviene in ritardo, rischiando sforamento KV cache.
3. **Bug #1 risolto — Mai catturare per riferimento (`[&]`) variabili locali di `svr.Post` dentro `res.set_chunked_content_provider`:**
   - Una lambda `prepare_dialog = [&](...)` catturava `stops`, `temp`, `top_p`, `top_k`, `seed` dallo stack di `svr.Post`; dopo il `return` di `svr.Post`, la callback SSE leggeva riferimenti dangling causando `SIGSEGV` immediato (`curl: (18) transfer closed with outstanding read data remaining` / Alpaca `incomplete chunked read`). Tutti i parametri per-request vanno catturati **per valore** e `prepare_dialog` va tenuta come funzione libera.
4. **Bug #1b risolto — Mai chiamare `nlohmann::json::dump()` senza gestire UTF-8 incompleto nei token SSE:**
   - Emoji (es. `✅`) o lettere accentate spezzate tra due token BPE fanno lanciare `nlohmann::json::type_error` in streaming; mantenere sempre `utf8_carry` + `json::error_handler_t::replace`.
5. **Bug #2 diagnosticato e aggirato — Bug interno di ordinamento in `libGenie.so` (`QAIRT 2.50.0.260828`) sul reset KV dopo turni > 384 token:**
   - **Sintomo precedente:** dopo un turno con `occ_post_query=1463` e `occ_post_reset=0`, il turno successivo da `prompt_tokens=1443` falliva al prefill con:
     `[Genie/ERR] KV$ exceeded budget, but longcontext is not enabled for CacheGroup past_` → `batch dispatch failed` (`status=-1`).
   - **Causa reale nei sorgenti QAIRT (da non diagnosticare di nuovo da zero!):**
     1. `engine.cpp:663-671` crea obbligatoriamente `InferenceScheduler` perché `prompt_ar128` produce logits (`max_logit_ar = 128 > 1`); non esiste chiave JSON per disabilitarlo.
     2. `NspEngine::reset()` (`qnn-htp.cpp:1059`) chiama `updateKV(0)`, che alla riga `qnn-htp.cpp:395` fa `return true` immediato se `hasScheduler() && m_active_slot_owner >= 0 && getKVNPast() == getKVNValidKV()` (`1463 == 1463`), saltando `_model->setKVCacheNPast(0, {})`.
     3. Al turno successivo, `InferenceScheduler` vede `n_past=0` e sceglie `cl512` (`cache_budget = 512 - 128 = 384`), ma `KVManager` ha ancora `m_n_valid_kv = 1463`.
     4. `nsp-model.cpp:7586` chiama `setActiveVariant(128, 512)` **23 righe prima** di `nsp-model.cpp:7609` (`dispatchUpdate(0)`), scatenando `UpdateStrategy::ERROR` in `ContextManager::processMove` (`1463 > 384`).
   - **Soluzione adottata:** tenere `"longcontext": {"version": 1, "type": "sliding-window", "sliding-window": {"version": 1, "window-size": 4096}}` in `genie_config.json`. Non rimuoverlo a meno di non cambiare versione QAIRT/ricompilare `libGenie.so`.
6. **Non restituire `true` dal chunked provider di `cpp-httplib` se `!sink.is_writable()`** senza chiamare `sink.done()`: in caso di client disconnesso, restituire `false`.

---

## 5. Prossimo Passo Immediato

### Obiettivo Attuale: Aggiungere il supporto delle `tool_calls` al server
Attualmente il server gestisce solo in **input** la serializzazione dei messaggi storici con `assistant.tool_calls` e `role: "tool"` nel formato ChatML Qwen3, ma non accetta ancora le definizioni `tools` / `tool_choice` nella request né parsa e restituisce strutturalmente i blocchi `<tool_call>...</tool_call>` generati dal modello (necessari per agenti e client IDE come Cline, Continue e Cursor).

### Requisiti Tecnici da Implementare
1. **Gestione `tools` e `tool_choice` nella request (`POST /v1/chat/completions`):**
   - Estrarre `tools` (array di definizioni funzione OpenAI) e `tool_choice` (`"auto"`, `"none"`, `"required"`, o oggetto `{"type": "function", "function": {"name": "..."}}`).
   - Iniettare le definizioni degli strumenti nel prompt di sistema secondo il template ChatML nativo di **Qwen3** (`# Tools` / `<tools>...</tools>` e istruzioni per emettere `<tool_call>{"name": ..., "arguments": ...}</tool_call>`), tenendo conto di `tool_choice` (es. se `"none"`, non iniettare `tools`).
   - Integrare il conteggio dei token della sezione `tools` nello **sliding window applicativo** (mantenendo la regola esistente: se il prompt supera il budget, rimuovere prima `tools` e poi i messaggi più vecchi) e aggiornare `safe_limit` a `ctx.context_size - 160` (`3936`).
2. **Parsing dell'output del modello (`stream: false`):**
   - Intercettare i blocchi `<tool_call>...</tool_call>` (token speciale `<tool_call>=151657`, `</tool_call>=151658`) nell'output generato, separandoli dall'eventuale testo naturale (`content`) o blocco `<think>...</think>`.
   - Parsare il JSON interno (`name` + `arguments`), serializzare `arguments` come stringa JSON valida secondo la specifica OpenAI, generare un `id` univoco (es. `call_<random_hex>`), popolare `message.tool_calls` (`[{"id": "...", "type": "function", "function": {"name": "...", "arguments": "..."}}]`), impostare `message.content = null` (se vuoto) e `finish_reason = "tool_calls"`.
3. **Supporto streaming SSE per `tool_calls` (`stream: true`):**
   - Gestire una macchina a stati durante lo streaming SSE per rilevare l'apertura `<tool_call>` senza inviarla come testo in `delta.content` (mantenendo la bufferizzazione dei prefissi parziali come già fatto per le stop-sequence).
   - Al completamento di `</tool_call>`, parsare il JSON ed emettere i chunk delta OpenAI conformi su `delta.tool_calls` (`index`, `id`, `type: "function"`, `function.name`, `function.arguments`), chiudendo lo stream con `finish_reason = "tool_calls"`.
   - Gestire eventuali JSON malformati generati dal modello con fallback sicuro su `content` senza far crashare la risposta.

### Azioni Immediate per Ripartire
1. **Ispezionare `npu-openai-server.cpp` e il chat template nativo di Qwen3** nel bundle (`tokenizer_config.json` / `chat_template` in `/home/antoniopassaro/Scaricati/qnn_workspace/genie_bundle_qwen3/`) per allineare al 100% la formattazione `<tools>` / `<tool_call>` attesa dai pesi del modello:
   ```bash
   export WS="/home/antoniopassaro/Scaricati/qnn_workspace"
   grep -n -C 25 "tool_call\|tools\|render_chatml" "$WS/npu-openai-server/npu-openai-server.cpp"
   cat "$WS/genie_bundle_qwen3/tokenizer_config.json" 2>/dev/null | head -n 60
   ```
2. **Implementare in `npu-openai-server.cpp`:**
   - Iniezione `tools` / `tool_choice` nel builder ChatML + aggiornamento `safe_limit = ctx.context_size - 160` (`3936`).
   - Parser `<tool_call>...</tool_call>` per `stream: false` e state-machine bufferizzata per `stream: true`.
3. **Compilare, deployare e validare** con test `curl` (sia `stream: false` che `stream: true` con singolo e multiplo `tool_call`, più round-trip con `role: "tool"`) prima di passare ai test su **VS Code (Continue / Cursor / Cline)**.