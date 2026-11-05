# 8B0X, parte 1 di 2 — fuori dalla lista, DENTRO la struttura

`8b0x-pdb-bundle1.pdb` è qui dal **30 lug 2026**. **Non è escluso: è ancora caricato.**

**Perché è in una sottocartella.** La lista della UI si popola dai file di `Data/Molecular`, quindi due
file producevano **due righe per una struttura sola** — e cliccandone una qualsiasi si caricava comunque
tutta la struttura, il che si legge come "la riga sbagliata carica l'altra". Il difetto era nella lista,
non nei dati.

**Perché non si cancella, mai.** 8B0X è distribuito come pdb-bundle perché supera il limite di 99.999
atomi del formato PDB legacy: la divisione è un artefatto del formato, non un'unità scientifica.

| | atomi caricati | catene |
| --- | --- | --- |
| bundle1 (questo file) | 54.603 | 27 |
| bundle2 | 85.443 | 26 |
| **struttura** | **140.046** | **53** |

Tenere solo bundle2 significherebbe **85.443 atomi su 140.046, 26 catene su 53**: mezzo ribosoma — cioè
esattamente il difetto da cui si è partiti (`BP_Ribosome` ne mostrava una su 26) — e invaliderebbe
l'ablation del 29 lug, che è misurata su 140.046.

**Come continua a funzionare.** `LoadMolecular` risolve i wildcard con `FindFilesRecursive`, quindi
`8b0x-pdb-bundle*.pdb` trova questo file anche da qui. Cliccare `8b0x-pdb-bundle2.pdb` nella lista carica
**entrambi**: il log deve dire `140046 atoms from 2/2 file(s)`. Se dice `1/1`, la ricerca ricorsiva si è
rotta e la struttura è dimezzata **senza che nulla sembri fallito** — è il numero da controllare.

> Il rimedio definitivo è che la lista elenchi **strutture** invece di file, popolandosi da un catalogo
> anziché dalla cartella. Questo è il modo di ottenere lo stesso risultato senza toccare la UI.
