# checkpoints_ai_agent/

## Cosa si fa qui
Archivia gli snapshot di contesto ("checkpoint") usati per riprendere il lavoro tra una sessione e l'altra con assistenti/agenti AI senza perdere vincoli, decisioni architetturali o analisi di bug già risolti.

## Convenzione nomi
- `checkpoint_vX.Y.md`

## Cosa contiene / Cosa va messo qui
- `checkpoint_v1.0.md`, `checkpoint_v2.0.md`, ...: file Markdown strutturati con obiettivi, stato avanzamento, decisioni, errori da evitare e prossimo passo immediato.

## Struttura consigliata per ogni checkpoint
1. **Contesto e Obiettivo della sessione**
2. **Modifiche effettuate** (file creati/modificati/rimossi)
3. **Verifiche eseguite** (`make build`, `make verify`, test su device)
4. **Problemi noti / Debito tecnico**
5. **Prossimi step**
