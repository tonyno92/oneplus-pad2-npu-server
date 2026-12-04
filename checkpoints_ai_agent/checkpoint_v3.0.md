# Checkpoint v2.1 — OnePlus Pad 2 NPU-Only OpenAI Server (`wip/tool-calls`)

> **Data:** 2026-12-04  
> **Branch:** `wip/tool-calls`  
> **Stato:** Moduli 0, 1 e 2 completati; Modulo 3 operativo in LAN con `safe_limit = 3936`, supporto completo OpenAI `tools` / `tool_choice` / `tool_calls` (sync + SSE) e suite `scripts/test_api.sh` (sezioni 1–6) verde.  
> **Documentazione canonica:** [`docs/plane_v2.md`](../docs/plane_v2.md) | **Regole agenti:** [`AGENTS.md`](../AGENTS.md), [`.agents/`](../.agents/)

---

## 1. Contesto Hardware & Vincoli Ferrei (Non Negozabili)

* **Target:** OnePlus Pad 2 — Snapdragon 8 Gen 3 (`SM8650`, `soc_model: 57`, `dsp_arch: "v75"`), 16 GB RAM LPDDR5X, NPU Hexagon V75.
* **Vincolo NPU-ONLY:** inferenza esclusivamente su NPU Hexagon V75 tramite stack nativo Qualcomm (`QAIRT 2.50.0.260828`: `QnnHtp` + `libGenie.so` C API `1.20.0`). Vietati `llama.cpp`, inferenza CPU/GPU via Termux e app/APK Gradle (`untrusted_app` / SELinux `/dev/fastrpc-cdsp`).
* **Build Host:** Fedora 44 nativo, Android NDK r30 (`aarch64-linux-android28-clang++ -std=c++17 -O2 -Wall -Wextra -static-libstdc++`, niente `libc++_shared.so`). Mai usare `/tmp` (`tmpfs`) per file o estrazioni grandi.
* **Modello:** `Qwen3-4B-Instruct-2507` quantizzato `W4A16` (~3.02 GB, 4 shard `.bin`, 10 shape statiche `ar128`/`ar1` su bucket `cl512..cl4096`, contesto `4096`, `n-vocab: 151936`, `bos-token: 151643`, `eos-token: 151645`).
* **Percorsi:**
  * Workspace host: `/home/antoniopassaro/Scaricati/qnn_workspace/`
  * Deploy tablet: `/data/local/tmp/npu_llm/`
  * Endpoint LAN corrente (`scripts/env.sh`): `192.168.10.167:8080`

---

## 2. Modifiche Completate in Questa Sessione

### 2.1 `src/npu-openai-server.cpp` & `build/npu-openai-server`
* **Allineamento `safe_limit`:** portato da `ctx.context_size - 64` (`4032`) a `ctx.context_size - 160` (`3936`), sotto il `cache_budget` reale di `ar128` (`4096 - 128 = 3968`). Rimossi gli appunti temporanei in testa al file.
* **Chat Template Qwen3 nativo (allineato a `genie_bundle_qwen3/tokenizer_config.json`):**
  * Sezione `# Tools` con `<tools>...</tools>` e istruzione `<tool_call>` dentro il primo turno `<|im_start|>system`.
  * Raggruppamento dei messaggi consecutivi `role: "tool"` in un singolo blocco `<|im_start|>user` con più `<tool_response>\n...\n</tool_response>`.
  * Serializzazione `assistant.tool_calls` con chiavi `"name"` e `"arguments"` (gestione sicura di `arguments == ""` -> `{}`).
* **Supporto `tool_choice`:**
  * `"auto"`, `"none"` (esclude `<tools>` + istruzione a non invocare tool), `"required"`, oppure oggetto `{"type": "function", "function": {"name": "..."}}` (filtra `tools` alla funzione richiesta; ritorna `400` se assente).
* **Sliding-window integrato con `tools`:**
  * Taglia prima i vecchi turni di conversazione mantenendo i `tools` (saltando ove possibile messaggi `role: "tool"` orfani in testa), ed esclude i `tools` solo come ultima risorsa in modalità `"auto"` se il prompt supera `safe_limit - 16`.
* **Parsing & Streaming `tool_calls`:**
  * `stream: false` (`extract_tool_calls_from_text`): estrae uno o più `<tool_call>`, genera `id: call_<hex>`, serializza `function.arguments` come stringa JSON, imposta `content: null` se vuoto e `finish_reason: "tool_calls"`.
  * `stream: true` (`process_sse_buffer` state-machine): bufferizza i tag `<tool_call>` / `</tool_call>` senza far trapelare tag o whitespace spurio in `delta.content`, emette chunk OpenAI `delta.tool_calls` (`head` + `arguments`) e `finish_reason: "tool_calls"`.
  * **Resilienza `Qwen3-4B W4A16`:** gestisce anche i casi osservati in chiamate parallele in cui il modello omette `</tool_call>` prima del successivo `<tool_call>` o di `<|im_end|>`, mantenendo fallback sicuro su `content` se il JSON è troncato o malformato.
* **Compilazione & Deploy:** eseguito `./scripts/build_deploy.sh -y --restart` con zero errori.

### 2.2 Suite di Test & Documentazione
* **`scripts/test_api.sh`:** aggiunta Sezione `6. TEST TOOL CALLS` (`6a` sync singolo, `6b` SSE parallelo con `tool_choice: "required"`, `6c` round-trip `assistant.tool_calls` + `role: "tool"` multipli, `6d` `tool_choice: "none"`).
* **Esito test su tablet (`192.168.10.167:8080`):** tutte e 6 le sezioni passate (`/health`, `/v1/models`, sync greedy, SSE UTF-8 `✅`, KV multi-turno `1909` tok, Stop/Abort SSE recovery #3, tool calling `6a`–`6d`).
* **`docs/plane_v2.md`:** aggiornato con lo stato corrente, rimosso il dump integrale di `npu-openai-server.cpp` sostituendolo con link relativi ai file canonici del progetto.

---

## 3. Fix Critici da Preservere (Anti-Regressione)

1. **Bug #1 (`SIGSEGV` in `stream: true`):** `prepare_dialog` deve restare funzione libera; `set_chunked_content_provider` non deve catturare `[&]` variabili locali dello stack di `svr.Post`; mantenere `utf8_carry` + `json::error_handler_t::replace`, filtro prefissi stop/tag e `return false` su `!sink.is_writable()`.
2. **Bug #2 (KV reset QAIRT `2.50.0.260828`):** mantenere `dialog.engine.longcontext` (`"type": "sliding-window"`, `"window-size": 4096`) in `configs/genie_config.json`.
3. **Bug #3 (Stop/Abort SSE):** mantenere il thread `watcher` con `GENIE_DIALOG_ACTION_ABORT` e `ensure_dialog_reset`.

---

## 4. Prossimi Passi Esatti (Da Qui Ripartire)

- [ ] **Chiusura Modulo 3.3 — Verifiche finali sul campo:**
  1. Test `GET /health` e `./scripts/test_api.sh --skip-stop-test` con **USB scollegato e schermo spento** dopo 1–2 minuti (verifica persistenza anti-Doze).
  2. Test end-to-end da **VS Code (`Continue` / `Cline` / `Cursor`)** puntando a `http://<PAD_IP>:8080/v1` (chat multi-turno, tool calling agente, pulsante Stop).
  3. Verifica arresto pulito e ripristino power state sul tablet tramite `./scripts/device/stop_server.sh` e `./scripts/device/status_server.sh`.
- [ ] **Sincronizzazione finale docs (Regola 03):**
  - Verificare ed eventualmente allineare `docs/index.html` e `README.md` prima del merge di `wip/tool-calls`.
- [ ] **Modulo 4 (Opzionale):**
  - Valutazione riuso prefisso KV cache con `GENIE_DIALOG_SENTENCE_REWIND` (solo se compatibile con `NspEngine` / `updateKV`).