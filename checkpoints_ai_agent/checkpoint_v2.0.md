# Checkpoint v2.0 — OnePlus Pad 2 NPU OpenAI Server

## 1. Stato Attuale
- **Moduli 0, 1, 2:** COMPLETATI (`Qwen3-4B-Instruct-2507 W4A16`, 4 shard `.bin`, 3.02 GB, QAIRT `2.50.0.260828`, Genie `1.20.0`, `356.51 tok/s` prefill, `18.27 tok/s` decode, `75.75 ms` TTFT).
- **Modulo 3 (Riorganizzazione & LAN Server):** OPERATIVO in LAN (`192.168.10.166:8080`, `init 3875 ms`, `~328 MB` DMA-BUF su 8 buffer).
  - Struttura repository riorganizzata (`src/`, `configs/`, `scripts/`, `tests/`, `third_party/`, `build/`, `docs/`, `.agents/`).
  - Suite script centralizzata in `scripts/`: `env.sh`, `setup_env.sh`, `build.sh`, `deploy.sh`, `build_deploy.sh`, `check_deploy.sh`, `test_api.sh` + `scripts/device/{start,stop,status}_server.sh`.
  - Bug #1 (`SIGSEGV` SSE + UTF-8 carry) RISOLTO.
  - Bug #2 (`KV$ exceeded budget` dopo turni >384 token, dovuto a `qnn-htp.cpp:395` + `nsp-model.cpp:7586`) RISOLTO con `"longcontext"` (`sliding-window`) in `configs/genie_config.json`.

## 2. Task Aperti (Ordine Consigliato)

1. **Allineamento `safe_limit`:**
   - Portare `safe_limit` in `src/npu-openai-server.cpp` da `ctx.context_size - 64` (`4032`) a `ctx.context_size - 160` (`3936`) per restare sotto `cache_budget = 4096 - 128 = 3968`.
2. **Supporto completo `tool_calls` (Modulo 4 / Agenti IDE):**
   - Gestire `tools` / `tool_choice` nel prompt Qwen3 (verificando `genie_bundle_qwen3/tokenizer_config.json`) e parsare `<tool_call>...</tool_call>` in `message.tool_calls` (sync) e `delta.tool_calls` (SSE).
3. **Validazione finale Modulo 3.3:**
   - Test `/health` a cavo scollegato e schermo spento, test su VS Code (Continue/Cline/Cursor) e verifica ripristino `stop_server.sh`.
