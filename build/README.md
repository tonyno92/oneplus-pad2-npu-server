# build/

## Cosa si fa qui
Contiene i binari ELF ARM64 (`aarch64-linux-android28`) prodotti dalla cross-compilazione su Fedora 44.

## Cosa contiene / Cosa va messo qui
- `npu-openai-server`: demone HTTP OpenAI-compatible compilato da `src/npu-openai-server.cpp` (con `-static-libstdc++`, linkato a `libGenie.so`).
- `test_genie_link`: eseguibile smoke test compilato da `tests/smoke/test_genie_link.cpp` per verificare il caricamento della Genie C API (`1.20.0`) sul OnePlus Pad 2.

## Comandi collegati
- Compilazione standard: `./scripts/build.sh`
- Compilazione + smoke test: `./scripts/build.sh --smoke`
- Pulizia e rebuild: `./scripts/build.sh --clean`
