# tests/

## Cosa si fa qui
Raccoglie test di smoke link C++, fixture di prompt per stress test del contesto/KV-cache e casi di test agentici.

## Cosa contiene
- `smoke/`: test minimi di compilazione e collegamento con `libGenie.so`.
- `prompts/`: file di testo con prompt di lunghezza nota (`600`, `965`, `1100`, `cross1024`) per testare i bucket `cl` e lo sliding-window.
- `agentic/`: scenari di test per chiamate tool/agenti.
