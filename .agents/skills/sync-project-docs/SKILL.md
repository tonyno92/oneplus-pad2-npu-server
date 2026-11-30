---
name: sync-project-docs
description: Mantiene coerenti checkpoint, plane_v2.md, sito GitHub Pages (docs/index.html) e README.md dopo modifiche importanti.
---

# Skill: Sincronizzazione Documentazione & Stato

1. **Checkpoint AI (`checkpoints_ai_agent/checkpoint_v2.0.md`):** aggiorna stato moduli, bug risolti, bug aperti e comandi esatti.
2. **Single Source of Truth (`docs/plane_v2.md`):** aggiorna codice/configurazioni/decisioni architetturali senza usare segnaposti o tagli al codice.
3. **Sito GitHub Pages (`docs/index.html` + `docs/assets/css/style.css`):**
   - Mantieni identico lo stile dark esistente.
   - Aggiorna percentuale/timeline in `#roadmap`, JSON in `#runtime`, endpoint/avvisi in `#api`, metriche in `#benchmark` e `<footer>`.
4. **Root `README.md`:** aggiorna la checklist `## Project progress` se un modulo/task cambia stato.
