# scripts/

## Cosa si fa qui
Contiene tutti gli script di automazione lato host (Fedora 44) per setup, verifica ambiente, cross-compilazione, deploy via ADB e test automatici delle API.

## Cosa contiene
- `env.sh`: configurazione centralizzata dei path (`WS`, `QAIRT_SDK`, `NDK_DIR`, `PAD_IP`, ecc.) e helper condivisi.
- `setup_env.sh`: bootstrap iniziale (scarica NDK r30, verifica/estrae QAIRT, scarica i 4 `.bin`, opzionalmente pusha le `.so` su tablet nuovo).
- `check_deploy.sh`: verifica ambiente in sola lettura (dry-run).
- `build.sh`: compila `npu-openai-server` (e opzionalmente `test_genie_link`) in `build/`.
- `deploy.sh`: invia binario, config e script su `/data/local/tmp/npu_llm/` (con `--restart`, `--with-model`, `-y`).
- `build_deploy.sh`: esegue `build.sh` seguito da `deploy.sh`.
- `test_api.sh`: suite automatica di test HTTP (`/health`, `/v1/models`, sync, SSE UTF-8, multi-turno KV, regressione Stop/Abort).
- `device/`: script che girano direttamente sul OnePlus Pad 2.
- `model/`: script Python di compilazione/download cloud (Modulo 1).
