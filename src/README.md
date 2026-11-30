# src/

## Cosa si fa qui
Contiene il codice sorgente C++17 principale del server locale OpenAI-compatible che gira sul OnePlus Pad 2.

## Cosa contiene / Cosa va messo qui
- `npu-openai-server.cpp`: server HTTP/SSE (`cpp-httplib` + `nlohmann/json`) interfacciato direttamente a `libGenie.so` (modello residente, `std::mutex`, sliding-window messaggi, `GenieDialog_setMaxNumTokens`, `GENIE_DIALOG_PARAM_CONTEXT_OCCUPANCY`, sampler dinamico/greedy, UTF-8 carry SSE).
