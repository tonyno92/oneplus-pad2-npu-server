# Regola 02 — Quirk Verificati di QAIRT 2.50.0.260828 & cpp-httplib

Queste regole derivano da verifiche dirette sui sorgenti `qairt/2.50.0.260828/examples/Genie/Genie/src/` e da bug già risolti:

1. **Nomi API Genie 1.20.0:**
   - Usare `GenieSampler_applyConfig` (`GenieSampler.h:189`), **mai** `GenieDialogSampler_applyConfig`.
   - `GenieDialog_setStopSequence` vuole JSON `{"stop-sequence": [...]}`.
   - `GenieDialog_setMaxNumTokens` imposta il numero massimo di token **generati** (`m_tokenLimit`).
   - `GenieDialog_getValue(..., GENIE_DIALOG_PARAM_CONTEXT_OCCUPANCY, nullptr, &dt, &val)` restituisce l'occupazione KV in `val.uint32Value`.
   - `GenieTokenizer_encode` alloca tramite `Genie_AllocCallback_t`: chiamare sempre `std::free(const_cast<int32_t*>(token_ids))`.
   - `GenieDialog_QueryCallback_t` ritorna `void`; per interrompere usare `GenieDialog_signal(dialog, GENIE_DIALOG_ACTION_ABORT)`.

2. **Bug interno `libGenie.so` sul reset KV (`qnn-htp.cpp:395` / `nsp-model.cpp:7586`):**
   - Poiché `prompt_ar128` produce logits, `engine.cpp:663-671` forza sempre `InferenceScheduler`.
   - `NspEngine::reset()` chiama `updateKV(0)`, che esce come no-op quando `getKVNPast() == getKVNValidKV()`.
   - Non rimuovere `"longcontext": {"version": 1, "type": "sliding-window", "sliding-window": {"version": 1, "window-size": 4096}}` da `configs/genie_config.json`, altrimenti qualsiasi turno successivo a una risposta > 384 token fallirà con `KV$ exceeded budget, but longcontext is not enabled for CacheGroup past_`.

3. **Budget reale KV con `ar128`:**
   - In `kvmanager.hpp:123` / `native-kv.cpp:35`, `cache_budget = ctx_size - variant` → `4096 - 128 = 3968` token. Tenere `safe_limit` lato server sotto `3968` (consigliato `4096 - 160 = 3936`).

4. **Regole critiche su `cpp-httplib` & SSE:**
   - In `res.set_chunked_content_provider`, `svr.Post` ritorna prima dell'esecuzione della lambda: **vietato** catturare per riferimento `[&]` variabili locali dell'handler HTTP (solo `&ctx` che vive in `main()`, tutto il resto per valore).
   - Se `!sink.is_writable()`, **ritornare `false`** (non `true` senza `sink.done()`).
   - Mantenere `utf8_carry` (`trailing_incomplete_utf8_len`) e `json::error_handler_t::replace` nelle `dump()` SSE per evitare eccezioni su emoji/accenti spezzati tra token BPE.
