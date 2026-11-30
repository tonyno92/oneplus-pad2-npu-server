# tests/prompts/

## Cosa si fa qui
Archivia prompt di dimensioni crescenti usati per validare il comportamento dei bucket KV (`cl512`, `cl1024`, `cl2048`, `cl4096`) e dello sliding-window.

## Cosa contiene
- `prompt_600.txt`, `prompt_965.txt`, `prompt_1100.txt`, `prompt_cross1024.txt`: fixture testuali per test riproducibili su prefill `ar128` e transizioni di bucket.
