# -*- coding: utf-8 -*-
"""Codifica multi-etichetta del corpus UnrealVis e tabella di tassonomia in stile survey.

PERCHE' ESISTE (16 ott 2026). La tabella di tassonomia del corpo deve dire, come quelle delle survey,
quali ottimizzazioni compaiono nella letteratura, in quanti lavori e su quali dati. La codifica del
10 ago (screening.py) assegna a ogni lavoro UNA riga e build_corpus.py tiene al piu' 5 lavori per
riga: con quel taglio il conteggio per riga non misura nulla. Qui:
  - il corpus e' TUTTO cio' che passa lo screening (133) piu' i semi di biblio.bib (29 unici dopo
    deduplica per titolo: gobbetti2004layered = #52 e wang2023lvdif = #321 sfuggivano al DOI);
  - 16 ott, seconda passata: #178, #322, #371 (engine su scene di giochi/film) tornano a EC2 in
    screening.py; fuori dai semi choi2024chimera (olografia, EC2) e Kreylos2012 (abstract AGU, uso
    di un engine non verificabile: Kreylos lavora su Vrui);
  - ogni lavoro porta un DOMINIO (M molecolare e particellare, V volume e CT, P point cloud e terreno,
    O il resto: modelli poligonali, CAD, citta', simulazione generica), le RIGHE di tassonomia che
    sostiene (piu' d'una), e due flag: E usa un game engine general-purpose, S survey/STAR/benchmark;
  - la riga primaria e' quella di screening.py; le secondarie vengono dall'abstract. Dove il codice
    viene da conoscenza del lavoro e non dall'abstract, o e' dubbio, c'e' una NOTA: va controllata
    dagli autori prima della sottomissione.

Out: data/corpus/coding_multilabel.json, paper/new/sections/tab_taxonomy.tex (GENERATO)
"""
import json
import os
import io
import sys
from collections import Counter, defaultdict

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding='utf-8', errors='replace')
HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))

# ------------------------------------------------------------------ righe della tassonomia
# (codice, etichetta, specie, costo {G,D,F,M,S}: 2 primario / 1 secondario, stato in UE 5.3)
ROWS = [
    ('LOD', 'Level of detail / HLOD', 'red', dict(G=2, D=1, F=1, M=1), 'avail.'),
    ('NANITE', 'Virtualized geometry (Nanite)', 'red', dict(G=2, D=2, F=1, M=1), 'avail.'),
    ('FRUSTUM', 'Frustum culling', 'red', dict(G=2, D=2), 'avail.'),
    ('OCCL', 'Occlusion culling', 'red', dict(G=2, D=2, F=2), 'avail.'),
    ('INST', 'Instancing', 'red', dict(G=1, D=2, M=1), 'avail.'),
    ('IMPOSTOR', 'Impostors / ray-cast primitives', 'red', dict(G=2, D=2, F=1, M=2, S=1), 'mapp.'),
    ('STREAM', 'Out-of-core streaming', 'red', dict(G=1, D=1, M=2), 'avail.'),
    ('COMPRESS', 'Compression / texture streaming', 'red', dict(M=2, S=1), 'avail.'),
    ('ESS', 'Empty-space skipping', 'red', dict(F=2, M=1, S=2), 'absent'),
    ('SHADE', 'Lighting / GI budget', 'red', dict(F=1, S=2), 'avail.'),
    ('POINTBUDGET', 'Point budget (out-of-core point LOD)', 'trunc', dict(G=2, D=2, F=1, M=1), 'avail.'),
    ('DIST', 'Distance culling', 'trunc', dict(G=2, D=2, F=1), 'avail.'),
    ('IMP_SCREEN', 'Screen-space importance', 'alloc', dict(), 'avail.'),
    ('IMP_DATA', 'Data-driven importance', 'alloc', dict(G=2, D=2, F=2, M=1), 'mapp.'),
]
ROW_IDS = [r[0] for r in ROWS]

# Citazioni rappresentative: prima i lavori gia' in biblio.bib (costo zero in pagine di referenze),
# poi al piu' due voci nuove, in biblio_taxonomy_add.bib. Le referenze hanno un tetto di 2 pagine.
REPRESENTATIVE = {
    'LOD': ['garland2001multiresolution', 'ulrich2002hlod', 'LeMuzic2015'],
    'NANITE': ['EpicNanite2021', 'diazaleman2023nanite'],
    'FRUSTUM': ['schuetz2016potree'],
    'OCCL': ['cohenor2003visibility', 'mattausch2008chc', 'grottel2010coherent'],
    'INST': ['lindow2012atomic', 'LeMuzic2015'],
    'IMPOSTOR': ['sigg2006quadrics', 'Chavent2011', 'grottel2015megamol'],
    'STREAM': ['beyer2015star', 'ulrich2002hlod', 'schuetz2016potree'],
    'COMPRESS': ['beyer2015star'],
    'ESS': ['li2003emptyspace', 'beyer2015star'],
    'SHADE': ['ritschel2012gi', 'EpicLumen2021'],
    'POINTBUDGET': ['rusinkiewicz2000qsplat', 'gobbetti2004layered', 'schuetz2016potree'],
    'DIST': ['funkhouser1993adaptive'],
    'IMP_SCREEN': ['guenter2012foveated'],
    'IMP_DATA': ['viola2004importance'],
}
NEW_KEYS = {'beyer2015star': 50}   # chiave -> n del candidato. Atomsviewer (#236) fuori: abstract non verificabile

# ------------------------------------------------------------------ codifica dei 136 di screening
# n -> (dominio, [righe], flag 'E'/'S', nota)
C = {
    # --- IC2, engine ---------------------------------------------------------------------------
    11: ('M', ['IMPOSTOR'], 'E', 'HyperBalls in Unity: da conoscenza del lavoro, non dall\'abstract'),
    83: ('M', [], 'E', ''),
    119: ('P', ['POINTBUDGET'], 'E', 'octree a budget di punti in Unity: verificare'),
    157: ('P', [], 'E', ''),
    167: ('O', [], 'E', ''),
    216: ('O', [], 'E', ''),
    231: ('O', [], 'E', ''),
    232: ('M', [], 'E', 'particellare (fumo)'),
    262: ('P', [], 'E', ''),
    263: ('P', ['LOD'], 'E', 'tassellazione hardware del terreno'),
    336: ('O', [], 'E', 'DatoViz e\' Vulkan, non un game engine: codifica del 10 ago mantenuta'),
    350: ('P', ['POINTBUDGET'], 'E', ''),
    359: ('O', [], 'E', ''),
    366: ('O', [], 'E', ''),
    370: ('M', [], 'E', 'particellare (SPH)'),
    # --- empty-space skipping -------------------------------------------------------------------
    35: ('V', ['ESS', 'STREAM'], '', ''),
    99: ('V', ['ESS'], '', ''),
    158: ('V', ['ESS'], '', ''),
    163: ('V', ['ESS'], '', ''),
    189: ('V', ['ESS'], '', ''),
    # --- varie ------------------------------------------------------------------------------------
    261: ('O', [], '', 'FIDELITY: nessuna riga di tecnica'),
    217: ('O', ['FRUSTUM'], '', ''),
    279: ('O', ['FRUSTUM'], '', ''),
    374: ('O', ['IMP_DATA'], '', 'abstract parziale: importanza dal dato, verificare'),
    # --- impostor -------------------------------------------------------------------------------
    8: ('M', ['IMPOSTOR', 'SHADE'], '', 'AO precalcolata = costo di illuminazione'),
    74: ('M', ['IMPOSTOR'], '', ''),
    82: ('M', ['IMPOSTOR'], '', 'metaball da simulazione particellare'),
    107: ('M', ['IMPOSTOR', 'INST'], '', ''),
    109: ('M', ['IMPOSTOR', 'INST'], '', ''),
    222: ('V', ['IMPOSTOR'], '', 'glifi HARDI'),
    225: ('O', ['IMPOSTOR', 'LOD'], '', ''),
    239: ('V', ['IMPOSTOR', 'ESS'], '', 'proxy che accorcia i raggi = salto dello spazio vuoto'),
    253: ('M', ['IMPOSTOR', 'STREAM'], '', ''),
    267: ('M', ['IMPOSTOR'], '', ''),
    273: ('M', ['IMPOSTOR', 'COMPRESS'], '', ''),
    284: ('M', ['IMPOSTOR'], '', 'riga primaria dubbia'),
    312: ('M', ['IMPOSTOR'], '', ''),
    318: ('M', ['IMPOSTOR'], '', 'senza abstract'),
    346: ('M', ['IMPOSTOR'], '', ''),
    372: ('M', ['IMPOSTOR', 'SHADE'], '', 'checkerboard = costo di shading dimezzato'),
    378: ('V', ['IMPOSTOR', 'COMPRESS'], '', ''),
    # --- instancing -----------------------------------------------------------------------------
    40: ('M', ['INST'], '', ''),
    129: ('O', ['INST'], '', 'senza abstract'),
    152: ('V', ['STREAM'], '', 'RICODIFICATO: INST -> STREAM (volume out-of-core)'),
    165: ('O', ['INST'], 'E', 'Unity3D: flag E aggiunto'),
    208: ('V', ['INST'], '', 'senza abstract'),
    294: ('M', ['INST'], '', 'senza abstract'),
    321: ('V', ['INST'], 'E', '= wang2023lvdif, che i semi davano ENGINE'),
    # --- LOD --------------------------------------------------------------------------------------
    14: ('P', ['LOD'], '', ''),
    16: ('O', ['LOD'], '', ''),
    19: ('O', ['LOD'], '', ''),
    77: ('P', ['LOD'], '', ''),
    120: ('V', ['LOD'], '', ''),
    130: ('M', ['LOD'], '', ''),
    175: ('O', ['LOD'], '', ''),
    220: ('P', ['LOD'], '', ''),
    236: ('M', ['LOD', 'FRUSTUM', 'OCCL'], '', 'Atomsviewer: culling da conoscenza del lavoro'),
    251: ('O', ['LOD'], '', ''),
    281: ('O', ['LOD', 'OCCL', 'IMPOSTOR'], '', ''),
    306: ('P', ['LOD', 'STREAM'], '', ''),
    308: ('V', ['LOD'], '', ''),
    329: ('O', ['LOD'], '', ''),
    351: ('V', ['LOD'], '', ''),
    353: ('P', ['LOD'], '', ''),
    # --- occlusion --------------------------------------------------------------------------------
    56: ('O', ['OCCL'], '', ''),
    64: ('O', ['OCCL'], '', ''),
    76: ('O', ['OCCL', 'LOD'], '', ''),
    94: ('O', ['OCCL', 'LOD'], '', ''),
    104: ('O', ['OCCL'], '', ''),
    127: ('O', ['OCCL'], '', ''),
    139: ('O', ['OCCL'], '', ''),
    176: ('O', ['OCCL'], '', ''),
    185: ('O', ['OCCL'], '', ''),
    198: ('P', ['OCCL', 'LOD'], '', ''),
    221: ('V', ['OCCL'], '', ''),
    229: ('M', ['OCCL'], '', ''),
    237: ('O', ['OCCL'], '', ''),
    258: ('O', ['OCCL'], '', ''),
    259: ('O', ['OCCL'], '', ''),
    280: ('O', ['OCCL', 'LOD'], '', ''),
    282: ('P', ['OCCL'], '', ''),
    292: ('O', ['OCCL'], '', ''),
    309: ('O', ['OCCL'], '', ''),
    311: ('O', ['OCCL'], '', ''),
    # --- point budget -----------------------------------------------------------------------------
    52: ('P', ['POINTBUDGET', 'STREAM'], '', '= gobbetti2004layered'),
    59: ('P', ['POINTBUDGET'], '', ''),
    68: ('P', ['POINTBUDGET', 'STREAM'], '', ''),
    71: ('P', ['POINTBUDGET', 'STREAM'], '', ''),
    78: ('P', ['POINTBUDGET', 'STREAM'], '', ''),
    98: ('P', ['POINTBUDGET', 'STREAM'], '', ''),
    108: ('P', ['POINTBUDGET', 'STREAM'], '', ''),
    134: ('P', ['POINTBUDGET', 'STREAM'], '', ''),
    147: ('P', ['POINTBUDGET'], '', ''),
    160: ('P', ['POINTBUDGET'], '', ''),
    169: ('P', ['POINTBUDGET', 'STREAM'], '', ''),
    188: ('P', ['POINTBUDGET', 'STREAM'], '', ''),
    203: ('P', ['POINTBUDGET', 'COMPRESS'], '', ''),
    211: ('P', ['POINTBUDGET'], '', ''),
    226: ('P', ['POINTBUDGET', 'STREAM'], '', ''),
    249: ('P', ['POINTBUDGET'], '', ''),
    256: ('O', ['POINTBUDGET', 'IMPOSTOR', 'LOD'], '', ''),
    269: ('P', ['POINTBUDGET', 'STREAM'], '', ''),
    270: ('P', ['POINTBUDGET', 'STREAM'], '', ''),
    271: ('P', ['POINTBUDGET'], '', ''),
    277: ('P', ['POINTBUDGET', 'FRUSTUM'], '', ''),
    288: ('P', ['POINTBUDGET', 'STREAM'], '', ''),
    303: ('P', ['POINTBUDGET'], '', 'rasterizzazione in compute, non un budget: riga primaria dubbia'),
    327: ('P', ['POINTBUDGET', 'STREAM'], '', ''),
    347: ('P', ['POINTBUDGET', 'STREAM', 'FRUSTUM'], '', ''),
    348: ('P', ['POINTBUDGET', 'FRUSTUM'], '', ''),
    # --- streaming --------------------------------------------------------------------------------
    62: ('V', ['STREAM', 'COMPRESS'], '', ''),
    81: ('O', ['STREAM', 'OCCL'], '', ''),
    85: ('O', ['STREAM', 'LOD', 'OCCL'], '', ''),
    86: ('V', ['STREAM', 'COMPRESS', 'LOD'], '', ''),
    91: ('V', ['STREAM', 'COMPRESS', 'LOD'], '', ''),
    154: ('V', ['STREAM', 'ESS'], '', ''),
    156: ('V', ['STREAM', 'COMPRESS'], '', ''),
    201: ('O', ['STREAM'], '', ''),
    205: ('V', ['STREAM', 'COMPRESS'], '', ''),
    214: ('V', ['STREAM'], '', ''),
    230: ('O', ['STREAM'], '', ''),
    307: ('V', ['STREAM', 'COMPRESS'], '', ''),
    320: ('O', ['STREAM'], '', ''),
    # --- IC3, survey / STAR / benchmark --------------------------------------------------------
    33: ('P', ['LOD'], 'S', ''),
    50: ('V', ['STREAM', 'COMPRESS', 'ESS'], 'S', ''),
    112: ('M', ['IMPOSTOR'], 'S', ''),
    135: ('M', ['LOD'], 'S', 'senza abstract'),
    150: ('O', ['OCCL'], 'S', ''),
    182: ('V', [], 'S', ''),
    200: ('O', ['LOD', 'OCCL', 'STREAM'], 'S', ''),
    209: ('V', ['STREAM'], 'S', ''),
    # --- texture / compressione -------------------------------------------------------------------
    177: ('P', ['COMPRESS', 'STREAM', 'LOD'], '', ''),
    265: ('O', ['COMPRESS', 'STREAM'], '', ''),
}

# ------------------------------------------------------------------ semi di biblio.bib (29 unici)
SEED = {
    'funkhouser1993adaptive': ('O', ['DIST', 'LOD'], '', ''),
    'marsden2020unreal': ('V', [], 'E', ''),
    'horton2019gears': ('O', [], 'E', ''),
    'Laureanti2020': ('M', [], 'E', ''),
    'Garcia2017': ('M', [], 'E', ''),
    'Loeffler2019': ('M', [], 'E', ''),
    'drouhard2015immersive': ('M', [], 'E', ''),
    'Greenwood2020': ('O', [], 'E', ''),
    'Fedotova2023': ('O', [], 'E', ''),
    'li2003emptyspace': ('V', ['ESS', 'OCCL'], '', ''),
    'ritschel2012gi': ('O', ['SHADE'], 'S', ''),
    'guenter2012foveated': ('O', ['IMP_SCREEN'], '', ''),
    'viola2004importance': ('V', ['IMP_DATA'], '', ''),
    'grottel2015megamol': ('M', ['IMPOSTOR'], '', ''),
    'sigg2006quadrics': ('M', ['IMPOSTOR'], '', ''),
    'LeMuzic2015': ('M', ['INST', 'LOD', 'IMPOSTOR'], 'E', 'cellVIEW e\' in Unity: flag E aggiunto'),
    'garland2001multiresolution': ('O', ['LOD'], '', 'la chiave dice survey 1999, biblio.bib rende QEM (Garland-Heckbert 1997): non una survey'),
    'ulrich2002hlod': ('P', ['LOD', 'STREAM'], '', ''),
    'diazaleman2023nanite': ('O', ['NANITE'], 'E', 'analisi di Nanite in UE5: flag E aggiunto'),
    'cohenor2003visibility': ('O', ['OCCL'], 'S', ''),
    'mattausch2008chc': ('O', ['OCCL'], '', ''),
    'grottel2010coherent': ('M', ['OCCL', 'SHADE'], '', ''),
    'rusinkiewicz2000qsplat': ('P', ['POINTBUDGET'], '', ''),
    'schuetz2016potree': ('P', ['POINTBUDGET', 'STREAM', 'FRUSTUM'], '', ''),
    'kruger2024gameengines': ('O', [], 'S', ''),
    'kutak2023sota': ('M', [], 'S', ''),
    'kozlikova2017sota': ('M', ['IMPOSTOR', 'LOD'], 'S', ''),
    'bruder2020runtime': ('O', [], 'S', ''),
    'rossant2013hardware': ('O', [], 'S', ''),
}
SEED_DUP = {'gobbetti2004layered': 52, 'wang2023lvdif': 321, 'UnityMol2013': 11,
            'Chavent2011': 74, 'lindow2012atomic': 107}


def main():
    scr = json.load(open(os.path.join(HERE, 'screened.json'), encoding='utf-8'))['records']
    inc = {r['n']: r for r in scr if r['decision'] == 'include'}
    assert set(inc) == set(C), ('codifica e screening divergono',
                                sorted(set(inc) ^ set(C)))
    fin = {c['key']: c for c in json.load(open(os.path.join(HERE, 'corpus_final.json'),
                                               encoding='utf-8'))['corpus'] if c['key']}
    for k in SEED:
        assert k in fin and fin[k]['origin'] == 'seed', k
    dup_key = {v: k for k, v in SEED_DUP.items()}

    works = []
    for n, (dom, rows, fl, note) in C.items():
        r = inc[n]
        works.append(dict(id='S%03d' % n, n=n, key=dup_key.get(n, ''), origin='search',
                          title=r['title'], venue=r['venue'], year=r['year'], doi=r['doi'],
                          cited_by=r['cited_by'], screen_row=r['row'], domain=dom, rows=rows,
                          engine='E' in fl, survey='S' in fl, note=note))
    for k, (dom, rows, fl, note) in SEED.items():
        f = fin[k]
        works.append(dict(id='B-' + k, n=None, key=k, origin='seed', title=f['title'],
                          venue=f.get('venue', ''), year=f['year'], doi=f.get('doi', ''),
                          cited_by=f.get('cited_by'), screen_row=f['row'], domain=dom, rows=rows,
                          engine='E' in fl, survey='S' in fl, note=note))
    for w in works:
        assert w['domain'] in 'MVPO' and all(x in ROW_IDS for x in w['rows']), w['id']

    # ---- conteggi
    cnt = {r: Counter() for r in ROW_IDS}
    eng = Counter()
    for w in works:
        for x in w['rows']:
            cnt[x][w['domain']] += 1
            if w['engine']:
                eng[x] += 1
    dom_tot = Counter(w['domain'] for w in works)
    E = [w for w in works if w['engine']]
    S = [w for w in works if w['survey']]
    stats = dict(
        candidates=394, included_by_search=len(C), seed_unique=len(SEED), corpus=len(works),
        engine=len(E), engine_no_row=sum(1 for w in E if not w['rows']),
        survey=len(S), no_row=sum(1 for w in works if not w['rows']),
        domain=dict(dom_tot), engine_by_domain=dict(Counter(w['domain'] for w in E)),
        survey_by_domain=dict(Counter(w['domain'] for w in S)),
        per_row={r: dict(total=sum(cnt[r].values()), engine=eng[r], **cnt[r]) for r in ROW_IDS},
        mean_rows_per_work=round(sum(len(w['rows']) for w in works) / len(works), 2),
        to_check=[(w['id'], w['note']) for w in works if w['note']],
    )
    json.dump(dict(stats=stats, works=works), open(os.path.join(HERE, 'coding_multilabel.json'), 'w',
                                                   encoding='utf-8'), ensure_ascii=False, indent=1)

    # ---- tabella del corpo
    def heat(v):
        if not v:
            return '\\textcolor{black!35}{--}'
        k = 8 if v <= 2 else 16 if v <= 5 else 26 if v <= 10 else 38
        return '\\cellcolor{black!%d}%d' % (k, v)

    def mark(v):
        return {2: '$\\bullet$', 1: '$\\circ$'}.get(v, '')

    L = ['%% GENERATO da data/corpus/taxonomy_coding.py -- non modificare a mano.', '',
         '\\begin{table*}[t]', '\\centering', '\\footnotesize', '\\setlength{\\tabcolsep}{3.2pt}',
         '\\begin{tabular}{@{}l ccccc cccc c c l l@{}}', '\\toprule',
         ' & \\multicolumn{5}{c}{\\textbf{Cost attacked}} & \\multicolumn{6}{c}{\\textbf{Works in the corpus}}'
         ' & & \\\\',
         '\\cmidrule(lr){2-6}\\cmidrule(lr){7-12}',
         '\\textbf{Optimization} & Geo. & Draw & Fill & Mem. & Shad. & Mol. & Vol. & Pts. & Oth. & '
         '$\\Sigma$ & Eng. & \\textbf{UE\\,5.3} & \\textbf{Representative works} \\\\']
    group = {'red': 'Reduction: removes work from the frame',
             'trunc': 'Truncation: caps detail unconditionally',
             'alloc': 'Allocation: redistributes a fixed budget'}
    last = None
    for rid, label, sp, cost, ue in ROWS:
        if sp != last:
            L.append('\\midrule')
            L.append('\\multicolumn{14}{@{}l}{\\emph{%s}} \\\\' % group[sp])
            last = sp
        c = cnt[rid]
        lab = '\\textbf{%s}' % label if rid == 'IMP_DATA' else label
        L.append('%s & %s & %s & %s & %s & %s & %s & %s & %s & %s & %s & %s & %s & \\cite{%s}%s \\\\' % (
            lab, mark(cost.get('G')), mark(cost.get('D')), mark(cost.get('F')), mark(cost.get('M')),
            mark(cost.get('S')), heat(c['M']), heat(c['V']), heat(c['P']), heat(c['O']),
            sum(c.values()), eng[rid] or '--', ue,
            ', '.join(REPRESENTATIVE[rid]),
            '; this work (Sec.~\\ref{sec:whisker})' if rid == 'IMP_DATA' else ''))
    L.append('\\midrule')
    L.append('\\multicolumn{6}{@{}l}{Works using a general-purpose engine} & %d & %d & %d & %d & %d & '
             '\\multicolumn{3}{l}{%d report no optimization} \\\\' % (
                 *[stats['engine_by_domain'].get(d, 0) for d in 'MVPO'], len(E), stats['engine_no_row']))
    L.append('\\multicolumn{6}{@{}l}{Surveys, STARs and benchmarks} & %d & %d & %d & %d & %d & & & \\\\' % (
        *[stats['survey_by_domain'].get(d, 0) for d in 'MVPO'], len(S)))
    L.append('\\multicolumn{6}{@{}l}{\\textbf{All works}} & %d & %d & %d & %d & \\textbf{%d} & & & \\\\' % (
        *[dom_tot.get(d, 0) for d in 'MVPO'], len(works)))
    L.append('\\bottomrule')
    L.append('\\end{tabular}')
    L.append('\\vspace{-0.2cm}')
    L.append(('\\caption{Rendering optimizations in the literature and in the engine. Rows are grouped by '
              'species (Section~\\ref{sec:species}); $\\bullet$/$\\circ$ mark the per-frame cost a technique '
              'attacks primarily or secondarily. Counts are works of the %d-work corpus that apply or '
              'evaluate the technique, by data domain: molecular and particle (Mol.), volume and CT (Vol.), '
              'point cloud and terrain (Pts.), and other (Oth.); a work can support several rows. Eng.\\ '
              'counts the works among them built on a general-purpose engine. The UE\\,5.3 column gives the '
              'mapping state (Section~\\ref{sec:mapping}). The per-work coding is in the supplemental '
              'material.}') % len(works))
    L.append('\\label{tab:taxonomy}')
    L.append('\\end{table*}')
    out = os.path.join(ROOT, 'paper', 'new', 'sections', 'tab_taxonomy.tex')
    open(out, 'wb').write(('\n'.join(L) + '\n').encode('utf-8'))

    # ---- stampa di controllo
    print('corpus', len(works), '| ricerca', len(C), '| semi unici', len(SEED))
    print('engine', len(E), '(senza riga', stats['engine_no_row'], ') | survey', len(S),
          '| senza riga', stats['no_row'], '| righe/lavoro', stats['mean_rows_per_work'])
    print('domini', dict(dom_tot), '| engine per dominio', stats['engine_by_domain'])
    for rid in ROW_IDS:
        c = cnt[rid]
        print('  %-12s tot %3d  M %2d V %2d P %2d O %2d  eng %d' % (
            rid, sum(c.values()), c['M'], c['V'], c['P'], c['O'], eng[rid]))
    print('da controllare:', len(stats['to_check']))
    print('scritto', out)


if __name__ == '__main__':
    main()
