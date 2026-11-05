# -*- coding: utf-8 -*-
"""Screening del corpus UnrealVis — decisione per candidato, con criterio.

Input : data/corpus/candidates_openalex.json (prodotto da scripts/corpus_search.py)
Output: data/corpus/screened.json, data/corpus/corpus.tsv

CRITERI DI INCLUSIONE (basta uno)
  IC1  contributo o valutazione di una OTTIMIZZAZIONE di rendering: riduce il costo per frame
       (geometria, submission, fill, memoria/IO, shading) a risultato inteso invariato, su dati
       scientifici 3D (molecolari, volumetrici/CT, point cloud/terreno, campi di simulazione);
  IC2  uso di un GAME ENGINE general-purpose per un compito di visualizzazione scientifica, con
       una preoccupazione dichiarata di rendering o di performance;
  IC3  survey / STAR / benchmark sulle performance di rendering per quei dati.

CRITERI DI ESCLUSIONE
  EC1  nessuna preoccupazione di performance di rendering (scienza applicata, clinica, didattica,
       studi percettivi, gestione dati, analisi immagini);
  EC2  non dati scientifici 3D (giochi, film, guida autonoma, olografia, effetti atmosferici,
       BIM/GIS 2D, crowd);
  EC3  APPROCCIO o RAPPRESENTAZIONE senza claim di costo (direct volume rendering, ray casting,
       splatting, marching cubes, modelli di superficie). Coerente con la regola del paper:
       questi vanno nella tabella separata delle rappresentazioni, non nella tassonomia;
  EC4  duplicato, preprint della stessa opera, front matter, lingua non accessibile, auto-citazione.

Il codice di riga (`row`) e' la riga di tab:taxonomy che il lavoro sostiene, oppure ENGINE per i
lavori di tipo IC2 e SURVEY per quelli di tipo IC3.
"""
import json
import os
import io
import sys
from collections import Counter

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding='utf-8', errors='replace')
HERE = os.path.dirname(os.path.abspath(__file__))

# ---------------------------------------------------------------- inclusi: n -> riga di tassonomia
INCLUDE = {
    # --- IC2: game engine per visualizzazione scientifica -----------------------------------
    11: 'ENGINE', 83: 'ENGINE', 119: 'ENGINE', 157: 'ENGINE', 167: 'ENGINE',
    216: 'ENGINE', 231: 'ENGINE', 232: 'ENGINE', 262: 'ENGINE', 263: 'ENGINE',
    336: 'ENGINE', 350: 'ENGINE', 359: 'ENGINE', 366: 'ENGINE', 370: 'ENGINE',
    # --- IC3: survey / STAR / benchmark ------------------------------------------------------
    33: 'SURVEY', 50: 'SURVEY', 112: 'SURVEY', 135: 'SURVEY', 150: 'SURVEY', 182: 'SURVEY',
    200: 'SURVEY', 209: 'SURVEY',
    # --- LOD / HLOD --------------------------------------------------------------------------
    14: 'LOD', 16: 'LOD', 19: 'LOD', 77: 'LOD', 120: 'LOD', 130: 'LOD', 175: 'LOD', 220: 'LOD',
    236: 'LOD', 251: 'LOD', 281: 'LOD', 306: 'LOD', 308: 'LOD', 329: 'LOD', 351: 'LOD', 353: 'LOD',
    # --- Point budget / LOD out-of-core su point cloud ---------------------------------------
    52: 'POINTBUDGET', 59: 'POINTBUDGET', 68: 'POINTBUDGET', 71: 'POINTBUDGET', 78: 'POINTBUDGET',
    98: 'POINTBUDGET', 108: 'POINTBUDGET', 134: 'POINTBUDGET', 147: 'POINTBUDGET',
    160: 'POINTBUDGET', 169: 'POINTBUDGET', 188: 'POINTBUDGET', 203: 'POINTBUDGET',
    211: 'POINTBUDGET', 226: 'POINTBUDGET', 249: 'POINTBUDGET', 256: 'POINTBUDGET',
    269: 'POINTBUDGET', 270: 'POINTBUDGET', 271: 'POINTBUDGET', 277: 'POINTBUDGET',
    288: 'POINTBUDGET', 303: 'POINTBUDGET', 327: 'POINTBUDGET', 347: 'POINTBUDGET',
    348: 'POINTBUDGET',
    # --- Occlusion culling --------------------------------------------------------------------
    56: 'OCCL', 64: 'OCCL', 76: 'OCCL', 94: 'OCCL', 104: 'OCCL', 127: 'OCCL', 139: 'OCCL',
    176: 'OCCL', 185: 'OCCL', 198: 'OCCL', 221: 'OCCL', 229: 'OCCL', 237: 'OCCL', 258: 'OCCL',
    259: 'OCCL', 280: 'OCCL', 282: 'OCCL', 292: 'OCCL', 309: 'OCCL', 311: 'OCCL',
    # --- Frustum culling -----------------------------------------------------------------------
    217: 'FRUSTUM', 279: 'FRUSTUM',
    # --- Impostor / raycast di quadriche, particelle -------------------------------------------
    8: 'IMPOSTOR', 74: 'IMPOSTOR', 82: 'IMPOSTOR', 107: 'IMPOSTOR', 109: 'IMPOSTOR',
    222: 'IMPOSTOR', 225: 'IMPOSTOR', 239: 'IMPOSTOR', 253: 'IMPOSTOR', 267: 'IMPOSTOR',
    273: 'IMPOSTOR', 284: 'IMPOSTOR', 312: 'IMPOSTOR', 318: 'IMPOSTOR', 346: 'IMPOSTOR',
    372: 'IMPOSTOR', 378: 'IMPOSTOR',
    # --- Empty-space skipping / space leaping --------------------------------------------------
    35: 'ESS', 99: 'ESS', 158: 'ESS', 163: 'ESS', 189: 'ESS',
    # --- Streaming / out-of-core (memoria e IO) ------------------------------------------------
    62: 'STREAM', 81: 'STREAM', 85: 'STREAM', 86: 'STREAM', 91: 'STREAM', 154: 'STREAM',
    156: 'STREAM', 201: 'STREAM', 205: 'STREAM', 214: 'STREAM', 230: 'STREAM', 307: 'STREAM',
    320: 'STREAM',
    # --- Texture streaming / compressione ------------------------------------------------------
    177: 'TEXSTREAM', 265: 'TEXSTREAM',
    # --- Allocazione per importanza -------------------------------------------------------------
    374: 'IMPORTANCE',
    # --- Istanziazione GPU ----------------------------------------------------------------------
    40: 'INST', 129: 'INST', 152: 'INST', 165: 'INST', 208: 'INST', 294: 'INST', 321: 'INST',
    # --- Fedelta' contro costo (la domanda del paper) -------------------------------------------
    261: 'FIDELITY',
}

# ---------------------------------------------------------------- esclusi con motivo esplicito
EC4 = [92, 161, 187, 206, 213, 272, 283, 297, 304, 340, 349, 367, 368, 369, 375, 383, 384,
       388, 389, 394]
EC2 = [21, 25, 26, 34, 43, 47, 51, 54, 67, 80, 93, 117, 118, 123, 124, 132, 136, 144, 151, 155,
       159, 162, 168, 170, 179, 180, 192, 193, 207, 210, 215, 224, 238, 242, 244, 246, 254, 260,
       264, 275, 293, 295, 296, 299, 301, 310, 313, 316, 319, 323, 324, 325, 326, 330, 331, 332,
       333, 334, 337, 338, 339, 341, 342, 343, 344, 352, 357, 358, 361, 364, 365, 382, 386, 387,
       390, 391, 392, 393,
       # 16 ott 2026: tre lavori su engine con scene di giochi o film, non dati scientifici 3D.
       # Erano entrati come ENGINE il 10 ago; la rilettura per la tassonomia da survey li riporta a EC2.
       178, 322, 371]
EC3 = [31, 32, 44, 48, 60, 65, 66, 87, 101, 102, 106, 110, 111, 113, 114, 116, 125, 142, 143, 149,
       153, 173, 174, 183, 184, 194, 196, 197, 204, 228, 245, 250, 255, 257, 268, 286, 287, 298,
       314, 335, 354, 355, 356, 372 if False else 373, 378 if False else 376, 377, 379, 380, 381,
       385]
# tutto il resto: EC1


def main():
    d = json.load(open(os.path.join(HERE, 'candidates_openalex.json'), encoding='utf-8'))
    cands = d['candidates']
    # l'indice n del TSV e' l'ordine per citazioni decrescenti
    order = sorted(range(len(cands)), key=lambda i: -(cands[i]['cited_by'] or 0))
    n_of = {}
    for pos, i in enumerate(order, 1):
        n_of[pos] = cands[i]

    out = []
    for n in range(1, len(order) + 1):
        c = dict(n_of[n])
        c['n'] = n
        if n in INCLUDE:
            c['decision'], c['reason'], c['row'] = 'include', 'IC', INCLUDE[n]
        else:
            c['decision'] = 'exclude'
            c['reason'] = 'EC4' if n in EC4 else 'EC2' if n in EC2 else 'EC3' if n in EC3 else 'EC1'
            c['row'] = ''
        c.pop('abstract', None)
        out.append(c)

    inc = [c for c in out if c['decision'] == 'include']
    stats = {'candidates': len(out), 'included': len(inc),
             'excluded': Counter(c['reason'] for c in out if c['decision'] == 'exclude'),
             'per_row': Counter(c['row'] for c in inc)}

    json.dump({'meta': d['meta'], 'stats': {k: (dict(v) if isinstance(v, Counter) else v)
                                            for k, v in stats.items()}, 'records': out},
              open(os.path.join(HERE, 'screened.json'), 'w', encoding='utf-8'),
              ensure_ascii=False, indent=1)

    with open(os.path.join(HERE, 'corpus.tsv'), 'w', encoding='utf-8') as f:
        f.write('n\trow\tyear\tcit\tvenue\ttitle\tdoi\n')
        for c in sorted(inc, key=lambda r: (r['row'], -(r['cited_by'] or 0))):
            f.write('%d\t%s\t%s\t%s\t%s\t%s\t%s\n' % (
                c['n'], c['row'], c['year'], c['cited_by'], c['venue'][:38].replace('\t', ' '),
                c['title'][:110].replace('\t', ' '), c['doi']))

    print('candidati %d | inclusi %d | esclusi %d' % (len(out), len(inc), len(out) - len(inc)))
    print('esclusi per motivo:', dict(stats['excluded']))
    print('inclusi per riga  :', dict(sorted(stats['per_row'].items())))


if __name__ == '__main__':
    main()
