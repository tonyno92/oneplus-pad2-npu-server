# AGENTS.md — OnePlus Pad 2 NPU-Only OpenAI Server

Sei su **oneplus-pad2-npu-server**, un progetto C++17 / Android NDK / Qualcomm QAIRT che trasforma un **OnePlus Pad 2** (`SM8650`, Snapdragon 8 Gen 3, NPU **Hexagon V75**, `16 GB LPDDR5X`) in un server locale in LAN compatibile con le API OpenAI (`GET /health`, `GET /v1/models`, `POST /v1/chat/completions` sync & SSE).

## Regole Obbligatorie (Leggi Prima di Agire)
1. **NPU-ONLY:** L'inferenza deve girare **esclusivamente** su NPU Hexagon V75 tramite **QAIRT (`QnnHtp` + `libGenie.so`)**. È vietato usare CPU/GPU via Termux, `llama.cpp`, o creare app/APK Android Gradle (`untrusted_app` / SELinux `/dev/fastrpc-cdsp`).
2. **Toolchain & Host:** Lavoriamo nativamente su **Fedora 44** con **Android NDK r30** (`aarch64-linux-android28-clang++ -std=c++17 -O2 -static-libstdc++`) e **QAIRT `2.50.0.260828`** (Genie C API `1.20.0`). Non usare mai `/tmp` (`tmpfs`) per estrazioni o file grandi.
3. **Verifica sempre sui sorgenti dell'SDK:** Prima di usare o modificare API di Genie/QNN, ispeziona gli header e sorgenti locali in `qairt/2.50.0.260828/include/Genie/` e `qairt/2.50.0.260828/examples/Genie/Genie/src/`. Non indovinare firme o chiavi JSON.
4. **Leggi le regole dettagliate in `.agents/rules/`** prima di modificare `src/`, `configs/` o `scripts/`:
   - `.agents/rules/01-npu-only-constraints.md`
   - `.agents/rules/02-qairt-genie-quirks.md`
   - `.agents/rules/03-docs-and-checkpoint-sync.md`

## Mappa del Repository
- `src/npu-openai-server.cpp` — Demone HTTP/SSE C++17 (`cpp-httplib` + `nlohmann/json`) collegato a `libGenie.so`.
- `configs/` — Configurazioni canoniche (`genie_config.json`, `htp_backend_ext_config.json`) e snippet client in `configs/clients/`.
- `scripts/` — Automazione host (`env.sh`, `setup_env.sh`, `check_deploy.sh`, `build.sh`, `deploy.sh`, `build_deploy.sh`, `test_api.sh`), script device (`scripts/device/`), script AI Hub (`scripts/model/`).
- `tests/` — Smoke test (`tests/smoke/test_genie_link.cpp`), prompt fixture (`tests/prompts/`), casi agentici (`tests/agentic/`).
- `third_party/` — Librerie header-only (`httplib.h`, `json.hpp`).
- `build/` — Binari ELF AArch64 compilati (`npu-openai-server`, `test_genie_link`).
- `docs/` — Sito statico GitHub Pages (`index.html`, `assets/`, `plane_v2.md`).
- `checkpoints_ai_agent/` — Snapshot di stato per continuità tra sessioni AI (`checkpoint_v2.0.md` è lo stato corrente).
- `qairt/`, `ndk/`, `genie_bundle_qwen3/` — SDK locali e shard `.bin` (`Qwen3-4B-Instruct-2507 W4A16`).

## Comandi Principali (Non-Interattivi)
- Verifica ambiente (dry-run): `./scripts/check_deploy.sh` (o `make check`)
- Compilazione ARM64: `./scripts/build.sh` (o `make build`)
- Compilazione + Deploy + Riavvio sul tablet: `./scripts/build_deploy.sh -y --restart` (o `make all`)
- Suite test HTTP/SSE/KV/Abort: `./scripts/test_api.sh` (o `make test`)
- Log sul tablet: `adb shell tail -n 80 /data/local/tmp/npu_llm/server.log`

## Skill Procedurali Disponibili
Consulta il relativo `SKILL.md` in `.agents/skills/` quando esegui questi flussi:
- `.agents/skills/build-deploy-npu/SKILL.md`
- `.agents/skills/inspect-qairt-sdk/SKILL.md`
- `.agents/skills/test-openai-api/SKILL.md`
- `.agents/skills/sync-project-docs/SKILL.md`

## Stato Attuale & Priorità Aperte
Leggi `checkpoints_ai_agent/checkpoint_v2.0.md` per il contesto completo. I task attivi prioritari sono:
1. Risolvere **Bug #3**: blocco richieste successive dopo pressione di **Stop** in streaming (`GENIE_DIALOG_ACTION_ABORT` / `npu_mutex`).
2. Aggiornare `safe_limit` in `src/npu-openai-server.cpp` da `ctx.context_size - 64` (`4032`) a `ctx.context_size - 160` (`3936`, allineato al `cache_budget` reale `4096 - 128 = 3968`).
3. Implementare supporto completo **`tools` / `tool_choice` + parsing `<tool_call>...</tool_call>`** in `stream: false` e `stream: true`.
4. Completare validazione LAN a schermo spento e con VS Code (Continue / Cursor / Cline).

## Definizione di "Done"
Un task su codice C++ o configurazioni è completo solo quando:
1. `./scripts/check_deploy.sh` e `./scripts/build.sh` passano senza errori né warning critici.
2. Se il tablet è collegato, `./scripts/build_deploy.sh -y --restart` e `./scripts/test_api.sh` passano.
3. Per milestone significative o fix di bug, `docs/` e `checkpoints_ai_agent/` risultano aggiornati.
