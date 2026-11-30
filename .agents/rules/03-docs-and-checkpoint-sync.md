# Regola 03 — Sincronizzazione Documentazione & Checkpoint

1. `configs/genie_config.json` e `configs/htp_backend_ext_config.json` sono le **uniche fonti canoniche** dei JSON di configurazione; non modificare solo i file sul tablet senza aggiornare `configs/`.
2. Quando risolvi un bug importante, cambi un comportamento delle API o completi uno step della roadmap:
   - Aggiorna `checkpoints_ai_agent/checkpoint_v2.0.md` (o crea la versione successiva).
   - Allinea `docs/plane_v2.md` e `docs/index.html` (seguendo `.agents/skills/sync-project-docs/SKILL.md`).
   - Aggiorna le checklist in `README.md` se cambia lo stato di un modulo.
3. Non committare mai file > 100 MB, SDK (`qairt/`, `ndk/`), shard `.bin` o file temporanei `.log`/`.old*`.
