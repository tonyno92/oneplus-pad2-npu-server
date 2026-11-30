# tests/smoke/

## Cosa si fa qui
Verifica rapidamente che NDK r30 e QAIRT SDK (`libGenie.so`) compilino e girino sul tablet prima di toccare il server completo.

## Cosa contiene
- `test_genie_link.cpp`: programma minimale che stampa la versione della Genie C API (`1.20.0`) sul dispositivo. Compilabile con `./scripts/build.sh --smoke`.
