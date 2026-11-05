# Non nella lista dell'app — e perché

Spostati qui il **30 lug 2026**. Non cancellati: sono strutture valide, semplicemente fuori dallo scope
dichiarato. Per rimetterle in lista basta riportarle nella cartella padre.

Il caricatore (`UDatasetLoaderLib::LoadMolecular`) cerca in `Data/Molecular` **senza ricorsione**, quindi
un file qui non compare né nella lista della UI né in un wildcard.

| File | Record | Perché è fuori |
| --- | --- | --- |
| `pdb3syj.pdb` | 7.968 | Era il caso "ad alta densità" della vecchia Fig. 1 — con 7.968 atomi, non 500k. È **il** claim di scala falsificato, ed è stato tolto dal manoscritto apposta. Lasciarlo cliccabile nel video rimetterebbe davanti a un revisore la struttura che il paper ha rimosso. |
| `pdb1glq.pdb` | 3.516 | Non compare in nessuna sezione del paper né in `Data_Numbers`. Residuo. |
| `pdb1kx2.pdb` | 1.249 | Come sopra. |

**Restano in lista:** `8b0x-pdb-bundle1/2` (caso principale, 140.046 atomi caricati insieme) e `1equ.pdb`
(4.488 atomi — il riferimento a bassa densità di `system.tex`, ed è il task **T1** dello studio con gli
esperti: toglierlo creerebbe la discrepanza opposta).
