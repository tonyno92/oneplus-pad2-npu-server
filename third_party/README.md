# third_party/

## Cosa si fa qui
Contiene le librerie C++ header-only esterne incluse durante la compilazione di `src/npu-openai-server.cpp` (evita dipendenze dinamiche aggiuntive su Android).

## Cosa contiene
- `httplib.h`: `yhirose/cpp-httplib` (server HTTP/1.1 + SSE chunked transfer).
- `json.hpp`: `nlohmann/json` (parsing e serializzazione JSON).

*(Se mancanti, `./scripts/setup_env.sh` li scarica automaticamente.)*
